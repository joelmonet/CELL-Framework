#!/usr/bin/env python3
# Original Cell Framework implementation; see LICENSE.
"""Probe the macOS APIs used by Cell against Zig or a native Xcode SDK."""
import argparse
import json
from pathlib import Path
import platform
import subprocess
import sys
import tempfile

from cell_macos import MIN_VERSION, TARGETS, zig_path


# Each probe compiles against the provider's declarations and links against its stubs.
# C functions are referenced through volatile pointers so the linker must resolve them.
PROBES = (
    ("darwin-posix", ("TargetConditionals.h", "dlfcn.h", "fcntl.h", "pthread.h",
                      "stdlib.h", "sys/mman.h", "unistd.h"),
     ("arc4random_buf", "dlopen", "dlsym", "mmap", "shm_open", "pthread_self"), (), ""),
    ("darwin-memory", ("mach/mach.h", "sys/sysctl.h"),
     ("mach_host_self", "host_page_size", "host_statistics64", "mach_port_deallocate", "sysctlbyname"), (), ""),
    ("darwin-process", ("mach-o/dyld.h", "uuid/uuid.h"),
     ("_NSGetExecutablePath", "uuid_generate"), (), ""),
    ("objc-runtime", ("objc/runtime.h", "objc/message.h"),
     ("objc_getClass", "class_addMethod", "sel_registerName"), ("-lobjc",), ""),
    ("core-foundation", ("CoreFoundation/CoreFoundation.h",),
     ("CFDataCreate", "CFDictionaryGetValue", "CFRunLoopGetMain"), ("-framework", "CoreFoundation"), ""),
    ("audio-toolbox", ("AudioToolbox/AudioToolbox.h",),
     ("AudioComponentFindNext", "AudioComponentInstanceNew", "AudioUnitRender", "AudioUnitSetParameter"),
     ("-framework", "AudioToolbox"), ""),
    ("core-audio", ("CoreAudio/CoreAudio.h",),
     ("AudioObjectGetPropertyData", "AudioDeviceCreateIOProcID"), ("-framework", "CoreAudio"), ""),
    ("core-midi", ("CoreMIDI/CoreMIDI.h",),
     ("MIDIEventListInit", "MIDIEventListAdd"), ("-framework", "CoreMIDI"), ""),
    ("cocoa-view", ("Cocoa/Cocoa.h", "CoreGraphics/CoreGraphics.h", "QuartzCore/QuartzCore.h"),
     ("CGContextDrawImage",), ("-framework", "AppKit", "-framework", "CoreGraphics",
                              "-framework", "QuartzCore"), "[NSView class], [CALayer class]"),
    ("webview", ("WebKit/WebKit.h",), (), ("-framework", "WebKit", "-framework", "Foundation"),
     "[WKWebView class]"),
    ("auv3", ("AudioToolbox/AudioToolbox.h", "AudioToolbox/AUAudioUnitImplementation.h",
               "AVFoundation/AVFoundation.h"), (),
     ("-framework", "AudioToolbox", "-framework", "AVFoundation", "-framework", "Foundation"),
     "[AUAudioUnit class], [AVAudioFormat class]"),
)


def invoke(command):
    return subprocess.run(command, capture_output=True, text=True, check=False)


def output(command):
    result = invoke(command)
    if result.returncode:
        raise ValueError(result.stderr.strip() or f"Could not run {command[0]}")
    return result.stdout.strip()


def provider(args):
    if args.compiler == "zig":
        target, _, _ = TARGETS[args.arch]
        zig = zig_path(args.zig)
        return [str(zig), "c++", "-target", f"{target}-macos.{MIN_VERSION}"], output([zig, "version"])
    if sys.platform != "darwin":
        raise ValueError("Run the Xcode probes on a Mac with the Apple SDK installed")
    sdk = output(["xcrun", "--sdk", "macosx", "--show-sdk-path"])
    version = output(["xcrun", "--sdk", "macosx", "--show-sdk-version"])
    return ["xcrun", "--sdk", "macosx", "clang++", "-isysroot", sdk, "-arch", args.arch,
            f"-mmacosx-version-min={MIN_VERSION}"], version


def probe(compiler, build, empty, key, headers, symbols, libraries, classes):
    path = build / (key + (".mm" if classes else ".cpp"))
    declarations = "\n".join(f"#include <{header}>" for header in headers)
    references = "\n".join(f"decltype(&::{name}) volatile ref_{name} = &::{name};" for name in symbols)
    # Executables are linked as probes and are never run.
    objc_reference = f"\n    id volatile classes[] = {{ {classes} }};" if classes else ""
    path.write_text(f"{declarations}\n{references}\nint main() {{{objc_reference}\n    return 0;\n}}\n",
                    encoding="utf-8")
    obj = build / f"{key}.o"
    declarations = invoke([*compiler, "-std=c++20", "-c", str(path), "-o", str(obj)])
    link = [*compiler, "-nostdlib++"]
    result = {"headers": list(headers), "symbols": list(symbols), "classes": classes,
              "compile": "failed" if declarations.returncode else "passed", "link": "skipped"}
    if declarations.returncode:
        result["diagnostic"] = declarations.stderr.strip() or f"compiler exited with {declarations.returncode}"
        if libraries:
            library = invoke([*link, str(empty), *libraries, "-o", str(build / key)])
            result["libraries"] = "failed" if library.returncode else "passed"
            if library.returncode:
                result["library_diagnostic"] = library.stderr.strip()
    else:
        objc = ("-lobjc",) if classes else ()
        linked = invoke([*link, str(obj), *libraries, *objc, "-o", str(build / key)])
        result["link"] = "failed" if linked.returncode else "passed"
        if linked.returncode:
            result["diagnostic"] = linked.stderr.strip()
    separate = f"  framework link {result['libraries']}" if "libraries" in result else ""
    print(f"{key:19s} declarations {result['compile']:6s}  link {result['link']}{separate}", flush=True)
    for field in ("diagnostic", "library_diagnostic"):
        if result.get(field):
            lines = result[field].splitlines()
            print("  " + next((line.strip() for line in lines if "error:" in line), lines[0]), flush=True)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", choices=("zig", "xcode"), default="zig")
    parser.add_argument("--zig", type=Path, help="Path to Zig 0.15.2")
    parser.add_argument("--arch", choices=tuple(TARGETS), default=(
        "x86_64" if platform.machine() in {"AMD64", "x86_64"} else "arm64"))
    parser.add_argument("--report", type=Path, help="Write declarations and link results as JSON")
    parser.add_argument("--compare", type=Path, help="Compare to a report from the other compiler")
    args = parser.parse_args()
    try:
        compiler, version = provider(args)
        print(f"{args.compiler} {version} for macOS {MIN_VERSION} {args.arch}", flush=True)
        with tempfile.TemporaryDirectory(prefix="cell-macos-api-") as directory:
            directory = Path(directory)
            empty_source = directory / "empty.cpp"
            empty_source.write_text("int main() { return 0; }\n", encoding="utf-8")
            empty = directory / "empty.o"
            output([*compiler, "-c", str(empty_source), "-o", str(empty)])
            results = {item[0]: probe(compiler, directory, empty, *item) for item in PROBES}
        report = {"schema": "cell.macos-api-audit.v1", "provider": args.compiler,
                  "provider_version": version, "arch": args.arch, "minimum_macos": MIN_VERSION,
                  "probes": results}
        if args.compare:
            other = json.loads(args.compare.read_text(encoding="utf-8"))
            if (other.get("provider") != ("xcode" if args.compiler == "zig" else "zig")
                    or any(other.get(key) != report[key] for key in ("schema", "arch", "minimum_macos"))
                    or not isinstance(other.get("probes"), dict) or other["probes"].keys() != results.keys()):
                raise ValueError("Compare against the other compiler at the same architecture and deployment target")
            zig, xcode = (report, other) if args.compiler == "zig" else (other, report)
            gaps = [name for name in results if xcode["probes"][name]["link"] == "passed"
                    and zig["probes"][name]["link"] != "passed"]
            report["xcode_only_probes"] = gaps
            print("Probes linked by Xcode only: " + (", ".join(gaps) or "none"))
        if args.report:
            args.report.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
