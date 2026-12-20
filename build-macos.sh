#!/bin/bash
# Build unsigned ARM64 development outputs outside the source tree.
set -euo pipefail
cd "$(dirname "$0")"
: "${WDK_ROOT:?Path to WDK c directory}" "${SDK_ROOT:?Path to SDK c directory}"
export SDK_SHARED="$SDK_ROOT/Include/10.0.26100.0/shared"
export AURORA_ASAHI_WORKSPACE="$PWD"
mkdir -p build
out=$(cd build && pwd)
sh input/build-arm64.sh "$out/Input"
cp input/j813mtp.inf "$out/Input/"
sh wifi/build-wificx-arm64.sh "$out/WiFi"
sh wifi/build-arm64.sh "$out/N1Control"
OUT_DIR="$out/GPU" zsh gpu/drivers/AppleAgxWddm/build-macos.sh
cp gpu/AppleAgxWddm.inf "$out/GPU/"
OUT_DIR="$out/Audio" zsh audio/drivers/AppleAopAudio/build-macos.sh
cp audio/AppleAopAudio.inf "$out/Audio/"
if [ "${1:-}" = --userspace ]; then
    : "${LLVM_MINGW_BIN:?Directory with aarch64-w64-mingw32-clang and llvm-strip}"
    export CC="$LLVM_MINGW_BIN/aarch64-w64-mingw32-clang"
    export LLVM_STRIP="$LLVM_MINGW_BIN/llvm-strip"
    BUILD_ROOT="$out" TRIFORGE_TRITON_ONLY=1 zsh gpu/umd/build-macos.sh
    cp "$out/aurora-umd/AuroraD3D11Triton.dll" "$out/GPU/"
    export CARGO_TARGET_DIR="$out/rust"
    export CARGO_TARGET_AARCH64_PC_WINDOWS_GNULLVM_LINKER="$CC"
    export CARGO_TARGET_AARCH64_PC_WINDOWS_GNULLVM_RUSTFLAGS="--remap-path-prefix=$HOME=/build -C strip=debuginfo"
    cargo build --manifest-path audio/guard/Cargo.toml --locked --release --target aarch64-pc-windows-gnullvm -p sgv2-supervisor -p sgv2-apo
    cp "$out/rust/aarch64-pc-windows-gnullvm/release/"{speakerguardd.exe,sgv2_apo.dll} "$out/Audio/"
    for name in arm basic gpu889 avstate; do
        "$CC" -O2 gpu/tools/"$name".c -o "$out/GPU/$name.exe" -ladvapi32 -lcfgmgr32 -lwevtapi
    done
    for name in bind32 check verify endpoint persist33; do
        "$CC" -O2 '-DA3_VERSION=L"0.1.351.886"' audio/tools/"$name".c -o "$out/Audio/$name.exe" -lcfgmgr32 -ladvapi32 -lole32 -luuid -luser32
    done
fi
echo 'Unsigned build outputs only. See BUILD.md for dependencies and storage.'
