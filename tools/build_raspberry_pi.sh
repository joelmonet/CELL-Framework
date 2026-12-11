#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Build the same ARM64 artifacts on Raspberry Pi OS hardware or in its userland.
set -euo pipefail

if [[ $# != 4 ]]; then
    echo 'Usage: build_raspberry_pi.sh BUILD_DIR OUTPUT_DIR VST3_SDK MINIAUDIO_INCLUDE_DIR' >&2
    exit 2
fi
if [[ $(uname -m) != aarch64 || ! -f /etc/rpi-issue ]] || ! grep -qx 'VERSION_ID="12"' /etc/os-release; then
    echo 'Use the 64-bit Raspberry Pi OS Bookworm build environment' >&2
    exit 1
fi

source_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
build=$(realpath -m -- "$1")
output=$(realpath -m -- "$2")
sdk=$(realpath -- "$3")
miniaudio=$(realpath -- "$4")
archive="$output/CellGain-raspios-bookworm-arm64.tar.gz"
if [[ -e "$archive" ]]; then
    echo "Release archive already exists at $archive" >&2
    exit 1
fi

cmake -S "$source_root/framework" -B "$build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DCELL_SDK_EXAMPLES=ON -DCELL_SDK_AUDIO_DEVICE=ON \
    "-DCELL_MINIAUDIO_INCLUDE_DIR=$miniaudio" "-DCELL_GAIN_VST3_SDK=$sdk" \
    -DSMTG_CREATE_PLUGIN_LINK=OFF -DSMTG_CREATE_MODULE_INFO=OFF
cmake --build "$build" --target CellGain_VST3 cell_gain_standalone --parallel "${CELL_PI_JOBS:-3}"

mkdir -p "$output"
stage=$(mktemp -d "$output/.cell-pi.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
root="$stage/CellGain-raspios-bookworm-arm64"
mkdir -p "$root/bin" "$root/tools" "$root/licenses"
bundle="$build/gain-example/VST3/Release/Cell Gain Example.vst3"
module="$bundle/Contents/aarch64-linux/Cell Gain Example.so"
standalone="$build/gain-example/cell_gain_standalone"
for executable in "$module" "$standalone"; do
    LC_ALL=C readelf -h "$executable" | grep -Eq 'Machine:[[:space:]]*AArch64'
    if LC_ALL=C ldd "$executable" | grep -q 'not found'; then
        echo "A runtime dependency is missing for $executable" >&2
        exit 1
    fi
done
cp -a -- "$bundle" "$root/"
install -m 755 "$standalone" "$root/bin/"
install -m 644 "$source_root/tools/qualify_reaper.py" "$source_root/tools/qualify_reaper.lua" \
    "$source_root/tools/qualify_raspberry_pi.py" "$root/tools/"
install -m 644 "$source_root/LICENSE" "$source_root/NOTICE" "$root/licenses/"
install -m 644 "$source_root/licenses/miniaudio.txt" "$root/licenses/"
install -m 644 "$sdk/LICENSE.txt" "$root/licenses/vst3.txt"
cp /etc/rpi-issue "$root/rpi-issue"
printf 'arm64\nbookworm\n%s\n' "$(getconf GNU_LIBC_VERSION)" > "$root/target.txt"
printf '%s' 'com.example.cell.gain/processor' | sha256sum | cut -c1-32 > "$root/vst3-processor-uid.txt"
(
    cd "$root"
    find . -type f ! -name SHA256SUMS -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS
)
tar -C "$stage" -czf "$stage/release.tar.gz" "$(basename "$root")"
ln -- "$stage/release.tar.gz" "$archive"
(cd "$output" && sha256sum "$(basename "$archive")") | tee "$archive.sha256"
