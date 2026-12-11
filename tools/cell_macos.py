# Original Cell Framework implementation; see LICENSE.
"""Build and package headless macOS CLAP plug-ins using Zig."""
from contextlib import nullcontext
import hashlib
import json
import os
from pathlib import Path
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


def bundle_payload(bundle, plugin_id, arch):
    if not bundle.is_dir() or bundle.suffix != ".clap":
        raise ValueError(f"Expected a macOS CLAP bundle: {bundle}")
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


def package(bundles, plugin_id, output, zig, version, source):
    if not bundles:
        raise ValueError("Expected at least one CLAP bundle")
    reference = None
    slices = {}
    for arch, bundle in bundles.items():
        name, executable, files, slices[arch] = bundle_payload(bundle, plugin_id, arch)
        if reference is not None and (name, executable, files) != reference:
            raise ValueError("The slice bundles disagree on their identity, executable name or resources")
        reference = (name, executable, files)
    image = universal_macho(slices) if len(slices) > 1 else next(iter(slices.values()))
    module = f"{name}/{executable}"
    report = {
        "schema": "cell.macos-build.v1", "format": "clap", "editor": "headless",
        "plugin_id": plugin_id, "minimum_macos": MIN_VERSION, "zig": version,
        "module": module, "module_sha256": digest(image),
        "slice_sha256": {arch: digest(payload) for arch, payload in slices.items()},
    }
    entries = {f"{name}/{path}": data for path, data in files.items()}
    entries[module] = image
    entries["cell-macos-build.json"] = (json.dumps(report, sort_keys=True, indent=2) + "\n").encode("utf-8")
    notices = runtimes(zig)
    notices.update({"cell": source / "LICENSE", "cell-NOTICE": source / "NOTICE",
                    "clap": source / "third_party/clap/LICENSE"})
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


def build(args, artifact_path, default_source):
    project = args.project.resolve()
    source = args.cell_source.resolve() if args.cell_source else default_source
    toolchain = source / "framework/cmake/toolchains/macos-zig.cmake"
    if not toolchain.is_file():
        raise ValueError("Supply --cell-source with a matching Cell SDK source checkout or extracted source package")
    manifest = json.loads((project / "cell-project.json").read_text(encoding="utf-8"))
    if manifest.get("schema") != "cell.project.v1" or "clap" not in manifest.get("formats", []):
        raise ValueError("Use a generated Cell desktop project that enables CLAP")
    name, plugin_id = manifest.get("name", ""), manifest.get("plugin_id", "")
    if not isinstance(name, str) or not re.fullmatch(r"[A-Za-z][A-Za-z0-9_]{0,63}", name):
        raise ValueError("The generated project has an invalid name")
    if not isinstance(plugin_id, str) or plugin_id != (project / "plugin-id.txt").read_text().strip():
        raise ValueError("The generated project manifest and stable plug-in ID disagree")

    arches = tuple(TARGETS) if args.arch == "universal" else (args.arch,)
    zig, version = doctor(args.zig, arches)
    output = args.output.resolve() if args.output else project / f"{name}-macos-{args.arch}.zip"
    if output.suffix.lower() != ".zip":
        raise ValueError("Use a .zip destination for --output")
    print("Building headless CLAP for macOS. Project defaults and parameter bindings stay unchanged.", flush=True)
    workspace = (nullcontext(args.build_dir.resolve()) if args.build_dir
                 else tempfile.TemporaryDirectory(prefix="cell-macos-"))
    with workspace as directory:
        directory = Path(directory)
        if directory in {project, source, source / "framework"}:
            raise ValueError("Use an out-of-source macOS build directory")
        bundles = {}
        for arch in arches:
            root = directory / arch
            sdk, install, build_dir = root / "sdk", root / "install", root / "project"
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
                 "-DCELL_PROJECT_CLAP=ON", "-DCELL_PROJECT_UI=OFF", "-DCELL_PROJECT_DESIGNER=OFF",
                 "-DCELL_PROJECT_VST3=OFF", "-DCELL_PROJECT_LV2=OFF",
                 "-DCELL_PROJECT_AU=OFF", "-DCELL_PROJECT_AUV3=OFF"], f"{arch} project configure")
            run(["cmake", "--build", build_dir, "--target", f"{name}_CLAP", *jobs], f"{arch} CLAP build")
            bundles[arch] = artifact_path(build_dir, "Release", "clap")
        package(bundles, plugin_id, output, zig, version, source)
    return 0
