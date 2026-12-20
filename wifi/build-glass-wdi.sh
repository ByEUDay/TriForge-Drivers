#!/bin/sh
# Compile the Glass WiFiCx message encoder against the same ARM64 WDK as the mailbox driver.
set -eu
src=$(cd "$(dirname "$0")" && pwd)
out=${1:?object directory}
kit=${GLASS_WDK:-${WDK_ROOT:-"$src/../.cache/j813-borealis-deps/wdk/c"}}
sdk=${GLASS_SDK:-${SDK_ROOT:-"$src/../.cache/j813-borealis-deps/sdk/c"}}
inc="$kit/Include/${KIT_VERSION:-10.0.26100.0}"
shared="$sdk/Include/${KIT_VERSION:-10.0.26100.0}"
radio="$src/reference/Glass/drivers/AppleCentauriWifi"
for unit in CentauriWifiWdi j813-glass-alloc; do
    file="$radio/$unit.cpp"
    if [ "$unit" = j813-glass-alloc ]; then file="$src/wlan/$unit.cpp"; fi
    "${CLANG_CL:-/opt/homebrew/opt/llvm/bin/clang-cl}" --target=aarch64-pc-windows-msvc /nologo /c /O2 /Gy /Gw /kernel /GS /guard:cf /Zl /std:c++17 /GR- /EHs-c- \
        /D_ARM64_ /DARM64 /D_KERNEL_MODE /DJ813_GLASS_MAILBOX /DNTDDI_VERSION=0x0A000010 /D_WIN32_WINNT=0x0A00 \
        /clang:-Wno-invalid-token-paste /clang:-Wno-pragma-pack /clang:-Wno-ignored-attributes /clang:-Wno-microsoft-enum-forward-reference \
        -imsvc "$inc/km/wlan/2.0" -imsvc "$inc/km/crt" -imsvc "$inc/km" -imsvc "$inc/shared" \
        -imsvc "$shared/shared" -imsvc "$shared/ucrt" "/Fo$out/$unit.obj" -- "$file"
done
