#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build local, static Darwin OpenSSL and curl dependencies with Zig."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys

from cell_macos import MIN_VERSION, TARGETS, check_macos_archive, run, zig_path


def build(args):
    zig = zig_path(args.zig)
    roots = Path(__file__).resolve().parents[1] / "framework/cmake/toolchains"
    abi = roots / "macos-net"
    work, install = args.work_dir.resolve(), args.prefix.resolve()
    openssl, curl = args.openssl_source.resolve(), args.curl_source.resolve()
    if work == install or any(directory.is_relative_to(source)
                              for directory in (work, install) for source in (openssl, curl)):
        raise ValueError("Use separate work and install directories outside the dependency sources")

    target = TARGETS[args.arch][0]
    openssl_build = work / "openssl-build"
    openssl_build.mkdir(parents=True, exist_ok=True)
    commands = os.environ.copy()
    commands.update(CC=f'"{zig}" cc -target {target}-macos.{MIN_VERSION}',
                    AR=f'"{zig}" ar', RANLIB=f'"{zig}" ranlib')
    commands.setdefault("SOURCE_DATE_EPOCH", "0")
    for command in [
        ["perl", openssl / "Configure", f"darwin64-{args.arch}-cc",
         f"-I{abi}", f"--prefix={install}", "--openssldir=/etc/ssl",
         "--libdir=lib", "no-shared", "no-module", "no-tests", "no-apps"],
        ["make", "-j", args.jobs, "ENGINESDIR=/usr/lib/engines-3",
         "MODULESDIR=/usr/lib/ossl-modules", "build_libs"],
        ["make", "install_dev"],
    ]:
        subprocess.run([str(value) for value in command], cwd=openssl_build, env=commands, check=True)

    # curl 8.24.0 finds each framework as a file, then reconstructs an
    # Xcode-style linker flag. Reuse the resolved files for out-of-sysroot stubs.
    curl_build_source = work / "curl-source"
    shutil.copytree(curl, curl_build_source, ignore=shutil.ignore_patterns(".git"), dirs_exist_ok=True)
    recipe = curl_build_source / "CMakeLists.txt"
    cmake_text = recipe.read_text(encoding="utf-8")
    frameworks = {"SystemConfiguration": abi / "SystemConfiguration.tbd",
                  "CoreFoundation": roots / "vst3-macos/CoreFoundation.tbd",
                  "CoreServices": abi / "CoreServices.tbd"}
    framework_options = []
    for name, path in frameworks.items():
        variable = f"{name.upper()}_FRAMEWORK"
        original = f'list(APPEND CURL_LIBS "-framework {name}")'
        if cmake_text.count(original) != 1:
            raise ValueError(f"Expected curl 8.24.0's {name} framework recipe")
        cmake_text = cmake_text.replace(original, f'list(APPEND CURL_LIBS "${{{variable}}}")')
        framework_options.append(f"-D{variable}={path}")
    recipe.write_text(cmake_text, encoding="utf-8")

    curl_build = work / "curl-build"
    run(["cmake", "-S", curl_build_source, "-B", curl_build, "-G", "Ninja",
         "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_TOOLCHAIN_FILE={roots / 'macos-zig.cmake'}",
         f"-DCELL_ZIG_EXECUTABLE={zig}", f"-DCELL_MACOS_ARCH={args.arch}",
         f"-DCMAKE_INSTALL_PREFIX={install}", "-DCMAKE_INSTALL_LIBDIR=lib",
         f'-DCMAKE_C_FLAGS=-I"{abi}"', "-DCMAKE_POSITION_INDEPENDENT_CODE=ON",
         "-DCMAKE_FIND_PACKAGE_PREFER_CONFIG=ON", f"-DCMAKE_PREFIX_PATH={install}",
         "-DCMAKE_DISABLE_FIND_PACKAGE_PkgConfig=TRUE",
         "-DBUILD_SHARED_LIBS=OFF", "-DBUILD_STATIC_LIBS=ON", "-DBUILD_CURL_EXE=OFF", "-DBUILD_TESTING=OFF",
         "-DCURL_USE_OPENSSL=ON", f"-DOPENSSL_ROOT_DIR={install}", "-DOPENSSL_USE_STATIC_LIBS=ON",
         "-DCURL_USE_PKGCONFIG=OFF", "-DCURL_USE_LIBPSL=OFF", "-DCURL_USE_LIBSSH2=OFF",
         "-DCURL_ZLIB=OFF", "-DCURL_BROTLI=OFF", "-DCURL_ZSTD=OFF",
         "-DUSE_NGHTTP2=OFF", "-DUSE_LIBIDN2=OFF", "-DHTTP_ONLY=ON",
         "-DCURL_CA_BUNDLE=/etc/ssl/cert.pem", "-DCURL_CA_PATH=none", *framework_options],
        f"{args.arch} curl configure")
    run(["cmake", "--build", curl_build, "--parallel", args.jobs], f"{args.arch} curl build")
    run(["cmake", "--install", curl_build], f"{args.arch} curl install")
    for name in ("libssl.a", "libcrypto.a", "libcurl.a"):
        check_macos_archive(install / "lib" / name, args.arch)
    print(f"Verified {args.arch} Darwin HTTPS libraries at {install}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", required=True, choices=TARGETS)
    parser.add_argument("--zig", type=Path)
    parser.add_argument("--openssl-source", required=True, type=Path)
    parser.add_argument("--curl-source", required=True, type=Path)
    parser.add_argument("--work-dir", required=True, type=Path)
    parser.add_argument("--prefix", required=True, type=Path)
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    try:
        args = parser.parse_args()
        if args.jobs < 1:
            raise ValueError("--jobs must be positive")
        build(args)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"build_macos_https: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
