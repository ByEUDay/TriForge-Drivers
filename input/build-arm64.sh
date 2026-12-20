#!/bin/sh
set -eu
: "${WDK_ROOT:?Point WDK_ROOT at the WDK c directory}"
: "${SDK_SHARED:?Point SDK_SHARED at the Windows SDK shared include directory}"
: "${LLD_LINK:=lld-link}"
out=${1:?Specify the output directory}
version=${KIT_VERSION:-10.0.26100.0}
src=$(cd "$(dirname "$0")" && pwd)
km="$WDK_ROOT/Include/$version/km"
wdf="$WDK_ROOT/Include/wdf/kmdf/1.33"
libs="$WDK_ROOT/Lib/$version/km/ARM64"
mkdir -p "$out"
board_flag=-DTRIFORGE_J813
driver=j813mtp
case "${MTP_BOARD:-j813}" in
    j813) ;;
    j616c) board_flag=-DTRIFORGE_J616C; driver=j616cmtp ;;
    *) exit 2 ;;
esac
for unit in mtp j813-hid j813-vhf j813-dapf j813-dart j813-rtkit j813-touch-init j813-device; do
    clang --target=aarch64-pc-windows-msvc -std=c11 -fms-extensions -ffreestanding \
        -Wno-invalid-token-paste -Wno-pragma-pack -Wno-ignored-attributes \
        "$board_flag" -D_KERNEL_MODE -D_ARM64_ -DNTDDI_VERSION=0x0a00000c -D_WIN32_WINNT=0x0a00 \
        -Xclang -cfguard \
        -DKMDF_VERSION_MAJOR=1 -DKMDF_VERSION_MINOR=33 \
        -isystem "$SDK_SHARED" -isystem "$km" -isystem "$wdf" -idirafter "$km/crt" \
        -Wall -Wextra -Werror -O2 -c "$src/$unit.c" -o "$out/$unit.obj"
done
"$LLD_LINK" /machine:arm64 /driver /subsystem:native,10.00 /osversion:10.0 /guard:cf /tsaware:no \
    /nodefaultlib /entry:FxDriverEntry /timestamp:0 \
    "/out:$out/$driver.sys" "$out/mtp.obj" "$out/j813-hid.obj" "$out/j813-vhf.obj" \
    "$out/j813-dapf.obj" "$out/j813-dart.obj" "$out/j813-rtkit.obj" "$out/j813-touch-init.obj" "$out/j813-device.obj" \
    "/libpath:$libs" "/libpath:$WDK_ROOT/Lib/wdf/kmdf/ARM64/1.33" \
    wdfdriverentry.lib wdfldr.lib vhfkm.lib aux_klib.lib ntoskrnl.lib hal.lib libcntpr.lib bufferoverflowfastfailk.lib
