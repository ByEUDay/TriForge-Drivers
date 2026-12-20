#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$src/.." && pwd)
cache=$root/.cache/winpe-j813/hardware
version=${KIT_VERSION:-10.0.26100.0}
kit=${WDK_ROOT:-"$cache/wdk-input/c"}
shared=${SDK_SHARED:-"$cache/sdk-input/c/include/$version/shared"}
km="$kit/Include/$version/km"
out=${1:?Specify an output directory}
mkdir -p "$out/obj"
for unit in n1-pci j813n1 wlan/n1-bss wlan/n1-wdi wlan/n1-scan; do
    clang --target=aarch64-pc-windows-msvc -std=c11 -fms-extensions -ffreestanding \
        -Wno-invalid-token-paste -Wno-pragma-pack -Wno-ignored-attributes \
        -D_KERNEL_MODE -D_ARM64_ -DNTDDI_VERSION=0x0a00000c -D_WIN32_WINNT=0x0a00 \
        -Xclang -cfguard -DKMDF_VERSION_MAJOR=1 -DKMDF_VERSION_MINOR=33 \
        -isystem "$shared" -isystem "$km" -isystem "$kit/Include/wdf/kmdf/1.33" -idirafter "$km/crt" \
        -I "$src" -ffunction-sections -Wall -Wextra -Werror -O2 -c "$src/$unit.c" -o "$out/obj/${unit##*/}.obj"
done
"${LLD_LINK:-lld-link}" /machine:arm64 /driver /subsystem:native,10.00 /osversion:10.0 /guard:cf \
    /tsaware:no /nodefaultlib /entry:FxDriverEntry /timestamp:0 "/out:$out/j813n1.sys" \
    "$out/obj/j813n1.obj" "$out/obj/n1-pci.obj" "$out/obj/n1-bss.obj" "$out/obj/n1-wdi.obj" \
    "$out/obj/n1-scan.obj" "/libpath:$kit/Lib/$version/km/ARM64" \
    "/libpath:$kit/Lib/wdf/kmdf/ARM64/1.33" wdfdriverentry.lib wdfldr.lib ntoskrnl.lib \
    hal.lib libcntpr.lib bufferoverflowfastfailk.lib
# Windows driver tools consume CRLF INF input. The catalog must cover these exact bytes.
awk '{sub(/\r$/, ""); printf "%s\r\n", $0}' "$src/j813n1.inf" > "$out/j813n1.inf"
