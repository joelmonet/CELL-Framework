# Original Cell Framework implementation; see LICENSE.
"""Build and package headless macOS plug-ins using Zig."""
from contextlib import nullcontext
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import plistlib
import re
import shutil
import struct
import subprocess
import tempfile
import zipfile


TARGETS = {"x86_64": ("x86_64", 0x01000007, 3), "arm64": ("aarch64", 0x0100000C, 0)}
MIN_VERSION = "15.0"
RUNTIME_COMPONENTS = ("libcxx", "libcxxabi", "libunwind")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def run(command, stage, capture=False):
    result = subprocess.run([str(arg) for arg in command], check=False,
                            stdout=subprocess.PIPE if capture else None,
                            stderr=subprocess.STDOUT if capture else None, text=True)
    if result.returncode:
        detail = f"\n{result.stdout.rstrip()}" if capture and result.stdout else ""
        raise ValueError(f"{stage} failed (exit {result.returncode}).{detail}")
    return result.stdout


def zig_path(value):
    zig = shutil.which(os.fspath(value) if value else "zig")
    if not zig:
        raise ValueError("Install Zig 0.15.2 or supply --zig PATH")
    environments = ("SDKROOT", "ZIG_LIBC", "MACOSX_DEPLOYMENT_TARGET",
                    "CPATH", "CPLUS_INCLUDE_PATH", "C_INCLUDE_PATH", "LIBRARY_PATH", "CXXFLAGS",
                    "CPPFLAGS", "LDFLAGS")
    overrides = [name for name in environments if os.environ.get(name)]
    if overrides:
        raise ValueError("Clear these toolchain overrides for the headless macOS build: " + ", ".join(overrides))
    return Path(zig).resolve()


def runtimes(zig):
    details = run([zig, "env"], "Zig environment detection", capture=True)
    # Zig 0.15 emits ZON. Accept JSON from distributions that emit it instead.
    match = re.search(r'^\s*(?:\.lib_dir\s*=|"lib_dir"\s*:)\s*(".*"),?\s*$', details, re.MULTILINE)
    if not match:
        raise ValueError("Could not find Zig's runtime directory in zig env")
    directory = Path(json.loads(match[1]))
    files = {name: directory / name / "LICENSE.TXT" for name in RUNTIME_COMPONENTS}
    zig_notice = directory.parent / "LICENSE"
    if zig_notice.is_file():
        files["zig"] = zig_notice
    for path in files.values():
        if not path.is_file():
            raise ValueError(f"Missing Zig C++ runtime notice: {path}")
    return files


def verify_package_sha(package, expected):
    if not re.fullmatch(r"[a-fA-F0-9]{64}", expected):
        raise ValueError("Supply the 64-digit SHA-256 of the macOS package")
    with package.open("rb") as source:
        checksum = hashlib.sha256()
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            checksum.update(chunk)
    actual = checksum.hexdigest()
    if actual != expected.lower():
        raise ValueError("Package SHA-256 differs from the expected digest")
    return actual


def extract_package(package, expected_sha, staging):
    verify_package_sha(package, expected_sha)
    with zipfile.ZipFile(package) as archive:
        names = archive.namelist()
        if len(set(names)) != len(names) or any(
                PurePosixPath(name).is_absolute() or ".." in PurePosixPath(name).parts or "\\" in name
                for name in names):
            raise ValueError("Unsafe member path in the macOS package")
        receipt = json.loads(archive.read("cell-macos-build.json"))
        if receipt.get("schema") != "cell.macos-build.v1":
            raise ValueError("Expected a Cell macOS build receipt")
        archive.extractall(staging)
    return receipt


def packaged_module(staging, receipt):
    module_path = PurePosixPath(receipt["module"])
    if (module_path.is_absolute() or len(module_path.parts) != 4 or ".." in module_path.parts
            or module_path.parts[1:3] != ("Contents", "MacOS") or "\\" in str(module_path)):
        raise ValueError("Build receipt does not identify a packaged plug-in executable")
    bundle = staging / module_path.parts[0]
    format_name = receipt.get("format")
    if format_name not in {"clap", "vst3"} or bundle.suffix != f".{format_name}":
        raise ValueError("Bundle extension differs from the build receipt")
    module = staging / module_path
    info = bundle / "Contents/Info.plist"
    if (not module.is_file() or not info.is_file() or module.resolve() != module or info.resolve() != info):
        raise ValueError("Expected the packaged module and Info.plist without symlinks")
    with info.open("rb") as stream:
        fields = plistlib.load(stream)
    if (fields.get("CFBundleExecutable") != module.name or fields.get("CFBundleIdentifier") != receipt["plugin_id"]
            or digest(module.read_bytes()) != receipt["module_sha256"]):
        raise ValueError("Packaged plug-in name, identity or executable differs from the build receipt")
    return bundle, module


def thin_header(payload, arch, file_types):
    _, expected_cpu, expected_subtype = TARGETS[arch]
    if len(payload) < 32:
        raise ValueError(f"Truncated {arch} Mach-O file")
    magic, cpu, subtype, file_type = struct.unpack_from("<IIII", payload)
    if (magic, cpu, subtype) != (0xFEEDFACF, expected_cpu, expected_subtype) or file_type not in file_types:
        raise ValueError(f"Expected a macOS Mach-O {arch} slice, got CPU {cpu:#x}:{subtype:#x}, type {file_type}")
    return cpu, subtype


def universal_macho(slices):
    """Write Darwin fat_arch records with 16 KiB alignment and intact Mach-O slices."""
    if slices.keys() != TARGETS.keys():
        raise ValueError("A universal plug-in requires both Intel and Apple Silicon slices")
    exponent = 14
    alignment = 1 << exponent
    output = bytearray(struct.pack(">II", 0xCAFEBABE, len(TARGETS)))
    output.extend(bytes(20 * len(TARGETS)))
    for index, arch in enumerate(TARGETS):
        payload = slices[arch]
        cpu, subtype = thin_header(payload, arch, {6, 8})
        offset = (len(output) + alignment - 1) & -alignment
        if offset + len(payload) > 0xFFFFFFFF:
            raise ValueError("Plug-in exceeds the 32-bit Mach-O universal file limit")
        struct.pack_into(">IIIII", output, 8 + index * 20, cpu, subtype, offset, len(payload), exponent)
        output.extend(bytes(offset - len(output)))
        output.extend(payload)
    return output


def doctor(zig, arches):
    zig = zig_path(zig)
    for dependency in ("cmake", "ninja"):
        if not shutil.which(dependency):
            raise ValueError(f"Install {dependency} and make it available on PATH")
    version = run([zig, "version"], "Zig version check", capture=True).strip()
    runtimes(zig)
    with tempfile.TemporaryDirectory(prefix="cell-macos-doctor-") as directory:
        directory = Path(directory)
        source = directory / "probe.cpp"
        source.write_text(
            "#include <charconv>\n#include <TargetConditionals.h>\n#include <unistd.h>\n"
            "#if !TARGET_OS_OSX\n#error not a macOS target\n#endif\n"
            "int main(int argc, char** argv) { double value; const char* text = argv[argc - 1];\n"
            "return getpid() > 0 && std::from_chars(text, text + 1, value).ptr > text ? 0 : 1; }\n",
            encoding="ascii",
        )
        for arch in arches:
            target, _, _ = TARGETS[arch]
            output = directory / arch
            run([zig, "c++", "-target", f"{target}-macos.{MIN_VERSION}", "-std=c++20",
                 source, "-o", output], f"{arch} Darwin header and C++ link probe", capture=True)
            thin_header(output.read_bytes(), arch, {2})
            print(f"Zig {version}: macOS {arch} C++20 compile and link passed", flush=True)
    return zig, version


def bundle_payload(bundle, plugin_id, arch, format_name):
    if not bundle.is_dir() or bundle.suffix != f".{format_name}":
        raise ValueError(f"Expected a macOS {format_name.upper()} bundle: {bundle}")
    files = {}
    for path in bundle.rglob("*"):
        if path.is_symlink():
            raise ValueError(f"Cannot package bundle symlink: {path}")
        if path.is_file():
            files[path.relative_to(bundle).as_posix()] = path.read_bytes()
    if "Contents/Info.plist" not in files:
        raise ValueError(f"Missing Info.plist: {bundle}")
    info = plistlib.loads(files["Contents/Info.plist"])
    executable = info.get("CFBundleExecutable")
    if (info.get("CFBundleIdentifier") != plugin_id or not isinstance(executable, str)
            or not executable or executable in {".", ".."} or "/" in executable or "\\" in executable):
        raise ValueError(f"Unexpected name or identity in {bundle / 'Contents/Info.plist'}")
    executable = f"Contents/MacOS/{executable}"
    if executable not in files:
        raise ValueError(f"Missing bundle executable: {bundle / executable}")
    payload = files.pop(executable)
    thin_header(payload, arch, {6, 8})
    return bundle.name, executable, files, payload


def package(bundles, plugin_id, output, zig, version, source, format_name="clap", vst3_sdk=None, processor_uid=None):
    if not bundles:
        raise ValueError("Expected at least one plug-in bundle")
    reference = None
    slices = {}
    for arch, bundle in bundles.items():
        name, executable, files, slices[arch] = bundle_payload(bundle, plugin_id, arch, format_name)
        if reference is not None and (name, executable, files) != reference:
            raise ValueError("The slice bundles disagree on their identity, executable name or resources")
        reference = (name, executable, files)
    image = universal_macho(slices) if len(slices) > 1 else next(iter(slices.values()))
    module = f"{name}/{executable}"
    report = {
        "schema": "cell.macos-build.v1", "format": format_name, "editor": "headless",
        "plugin_id": plugin_id, "minimum_macos": MIN_VERSION, "zig": version,
        "module": module, "module_sha256": digest(image),
        "slice_sha256": {arch: digest(payload) for arch, payload in slices.items()},
    }
    if processor_uid:
        report["processor_uid"] = processor_uid
    entries = {f"{name}/{path}": data for path, data in files.items()}
    entries[module] = image
    entries["cell-macos-build.json"] = (json.dumps(report, sort_keys=True, indent=2) + "\n").encode("utf-8")
    notices = runtimes(zig)
    notices.update({"cell": source / "LICENSE", "cell-NOTICE": source / "NOTICE"})
    if format_name == "clap":
        notices["clap"] = source / "third_party/clap/LICENSE"
    else:
        notices["vst3"] = vst3_sdk / "LICENSE.txt"
        sdk_notice = notices["vst3"].read_bytes()
        for component in ("base", "pluginterfaces", "public.sdk"):
            notice = vst3_sdk / component / "LICENSE.txt"
            if notice.is_file() and notice.read_bytes() != sdk_notice:
                notices[f"vst3-{component}"] = notice
    for component, license_path in notices.items():
        entries[f"licenses/{component}.txt"] = license_path.read_bytes()
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=output.parent, suffix=".zip", delete=False) as stream:
        staging = Path(stream.name)
    try:
        # Fixed member metadata and stored bytes keep archives independent of build hosts and zlib.
        with zipfile.ZipFile(staging, "w") as archive:
            for path, payload in sorted(entries.items()):
                item = zipfile.ZipInfo(path)
                item.create_system = 3  # Unix permissions, including on Windows build hosts.
                item.external_attr = (0o100755 if path == module else 0o100644) << 16
                archive.writestr(item, payload)
        staging.replace(output)
    finally:
        staging.unlink(missing_ok=True)
    print(f"{output}  SHA-256 {digest(output.read_bytes())}", flush=True)
    return report


def stage_source(source, work):
    """Expand a Cell SDK source ZIP once per archive digest and build directory."""
    if source.is_dir():
        return source, work
    if source.suffix.lower() != ".zip" or not source.is_file():
        raise ValueError("Supply --cell-source with a matching Cell source directory or ZIP, "
                         "or install the SDK with CELL_SDK_MACOS_SOURCE_ARCHIVE")
    limit = 128 * 1024 * 1024
    with source.open("rb") as stream:
        payload = stream.read(limit + 1)
    if len(payload) > limit:
        raise ValueError("The Cell source ZIP exceeds the 128 MiB size limit")
    work = work / ("source-" + digest(payload))
    root = work / "Cell-Framework"
    if root.is_dir():
        return root, work

    manifest_name = "Cell-Framework/SOURCE-MANIFEST.json"
    work.mkdir(parents=True, exist_ok=True)
    try:
        with zipfile.ZipFile(io.BytesIO(payload)) as archive, tempfile.TemporaryDirectory(dir=work) as staging:
            names = set(archive.namelist())
            if (manifest_name not in names or len(names) != len(archive.infolist())
                    or sum(item.file_size for item in archive.infolist()) > limit):
                raise ValueError("Invalid Cell source ZIP file inventory or unpacked size")
            manifest_bytes = archive.read(manifest_name)
            manifest = json.loads(manifest_bytes)
            if not isinstance(manifest, dict) or manifest.get("schema") != "cell.framework-source.v1":
                raise ValueError("Expected a cell.framework-source.v1 manifest")
            files = manifest.get("files")
            if not isinstance(files, list) or len(files) != len(names) - 1:
                raise ValueError("The Cell source manifest does not match its ZIP inventory")
            expected = {manifest_name.casefold()}
            staged_root = Path(staging) / "Cell-Framework"
            for record in files:
                name = record.get("path") if isinstance(record, dict) else None
                if not isinstance(name, str):
                    raise ValueError("Invalid Cell source file record")
                path = PurePosixPath(name)
                member = f"Cell-Framework/{name}"
                if (not path.parts or path.is_absolute() or name != path.as_posix() or ".." in path.parts
                        or "\\" in name or ":" in name or member.casefold() in expected or member not in names):
                    raise ValueError(f"Unsafe or missing Cell source ZIP member: {name}")
                expected.add(member.casefold())
                data = archive.read(member)
                if len(data) != record.get("bytes") or digest(data) != record.get("sha256"):
                    raise ValueError(f"Source ZIP contents differ from the manifest: {name}")
                target = staged_root / path
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(data)
            (staged_root / "SOURCE-MANIFEST.json").write_bytes(manifest_bytes)
            staged_root.rename(root)
    except (zipfile.BadZipFile, RuntimeError, UnicodeDecodeError) as error:
        raise ValueError(f"Could not read the Cell source ZIP: {error}") from error
    return root, work


def require_editor(editor):
    if editor in ("native", "designer"):
        raise ValueError(f"The local Zig macOS builder cannot package a {editor} editor. "
                         "Use a native macOS SDK build, or explicitly request --editor headless.")
    if editor != "headless":
        raise ValueError(f"Unknown macOS editor mode: {editor}")


def project_editor(project, manifest):
    editor = manifest.get("editor")
    if editor not in (None, "default"):
        return editor
    # Detect a CMake editor choice in default and older generated projects.
    config = (project / "CMakeLists.txt").read_text(encoding="utf-8")
    if re.search(r'^option\(CELL_PROJECT_UI "[^"]*" ON\)$', config, re.MULTILINE):
        return "native"
    if manifest.get("template") != "banked" and re.search(
            r'^option\(CELL_PROJECT_DESIGNER "[^"]*" ON\)$', config, re.MULTILINE):
        return "designer"
    return "headless"


def build(args, artifact_path, default_source):
    project = args.project.resolve()
    source = args.cell_source.resolve() if args.cell_source else default_source
    manifest = json.loads((project / "cell-project.json").read_text(encoding="utf-8"))
    format_name = args.format
    format_label = format_name.upper()
    if manifest.get("schema") != "cell.project.v1" or format_name not in manifest.get("formats", []):
        raise ValueError(f"Use a generated Cell desktop project that enables {format_label}")
    require_editor(args.editor or project_editor(project, manifest))
    vst3_sdk = args.vst3_sdk.resolve() if args.vst3_sdk else None
    if format_name == "vst3":
        required = ("CMakeLists.txt", "LICENSE.txt", "base/source/fstring.cpp",
                    "pluginterfaces/base/funknown.cpp", "public.sdk/source/main/macmain.cpp")
        if not vst3_sdk or not all((vst3_sdk / item).is_file() for item in required):
            raise ValueError("Supply --vst3-sdk with the official MIT-licensed SDK checkout and its submodules (tested with 3.8.1)")
    elif vst3_sdk:
        raise ValueError("--vst3-sdk requires --format vst3")
    name, plugin_id = manifest.get("name", ""), manifest.get("plugin_id", "")
    if not isinstance(name, str) or not re.fullmatch(r"[A-Za-z][A-Za-z0-9_]{0,63}", name):
        raise ValueError("The generated project has an invalid name")
    if not isinstance(plugin_id, str) or plugin_id != (project / "plugin-id.txt").read_text().strip():
        raise ValueError("The generated project manifest and stable plug-in ID disagree")

    arches = tuple(TARGETS) if args.arch == "universal" else (args.arch,)
    suffix = "-vst3" if format_name == "vst3" else ""
    output = args.output.resolve() if args.output else project / f"{name}-macos-{args.arch}{suffix}.zip"
    if output.suffix.lower() != ".zip":
        raise ValueError("Use a .zip destination for --output")
    workspace = (nullcontext(args.build_dir.resolve()) if args.build_dir
                 else tempfile.TemporaryDirectory(prefix="cell-macos-"))
    with workspace as directory:
        directory = Path(directory)
        if directory in {project, source, source / "framework"}:
            raise ValueError("Use an out-of-source macOS build directory")
        source, directory = stage_source(source, directory)
        toolchain = source / "framework/cmake/toolchains/macos-zig.cmake"
        if not toolchain.is_file() or not (source / "framework/CMakeLists.txt").is_file():
            raise ValueError("The Cell source must contain the SDK build files and macOS Zig toolchain")
        zig, version = doctor(args.zig, arches)
        print(f"Building headless {format_label} for macOS", flush=True)
        bundles = {}
        processor_uid = None
        for arch in arches:
            root = directory / arch
            sdk, install, build_dir = root / "sdk", root / "install", root / ("project" if format_name == "clap" else "project-vst3")
            flags = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_TESTING=OFF",
                     f"-DCMAKE_TOOLCHAIN_FILE={toolchain}", f"-DCELL_ZIG_EXECUTABLE={zig}",
                     f"-DCELL_MACOS_ARCH={arch}", f"-DCELL_MACOS_MIN_VERSION={MIN_VERSION}"]
            jobs = ["--parallel", args.jobs]
            run(["cmake", "-S", source / "framework", "-B", sdk, *flags,
                 "-DCMAKE_INSTALL_LIBDIR=lib", f"-DCMAKE_INSTALL_PREFIX={install}"], f"{arch} SDK configure")
            run(["cmake", "--build", sdk, *jobs], f"{arch} SDK build")
            run(["cmake", "--install", sdk], f"{arch} SDK install")
            run(["cmake", "-S", project, "-B", build_dir, *flags,
                 f"-DCell_DIR={install / 'lib/cmake/Cell'}",
                 f"-DCELL_PROJECT_CLAP={'ON' if format_name == 'clap' else 'OFF'}",
                 f"-DCELL_PROJECT_VST3={'ON' if format_name == 'vst3' else 'OFF'}",
                 *([f"-DCELL_PROJECT_VST3_SDK={vst3_sdk}"] if vst3_sdk else []),
                 "-DCELL_PROJECT_UI=OFF", "-DCELL_PROJECT_DESIGNER=OFF", "-DCELL_PROJECT_LV2=OFF",
                 "-DCELL_PROJECT_AU=OFF", "-DCELL_PROJECT_AUV3=OFF"], f"{arch} project configure")
            run(["cmake", "--build", build_dir, "--target", f"{name}_{format_label}", *jobs], f"{arch} {format_label} build")
            bundles[arch] = artifact_path(build_dir, "Release", format_name)
            if format_name == "vst3":
                uid = (build_dir / "cell-artifacts/Release/vst3-processor-uid.txt").read_text().strip()
                if not re.fullmatch(r"[a-fA-F0-9]{32}", uid) or (processor_uid and processor_uid != uid):
                    raise ValueError("Could not confirm the same VST3 processor UID in each slice")
                processor_uid = uid
        package(bundles, plugin_id, output, zig, version, source, format_name, vst3_sdk, processor_uid)
    return 0
