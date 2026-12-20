#!/bin/sh
set -eu
src=$(cd "$(dirname "$0")" && pwd)
cache=$src/../.cache/winpe-j813/hardware
kit=${WDK_ROOT:-"$cache/wdk-input/c"}
kitver=${KIT_VERSION:-10.0.26100.0}
if [ -n "${SDK_SHARED:-}" ]; then
    shared=$SDK_SHARED
elif [ -n "${SDK_ROOT:-}" ]; then
    shared="$SDK_ROOT/Include/$kitver/shared"
else
    shared="$cache/sdk-input/c/include/$kitver/shared"
fi
km="$kit/Include/$kitver/km"
out=${1:?Specify an output directory}
date=12/20/2026
version=0.2.3.11
mkdir -p "$out/obj" "$out/libs"
libdir="c/Lib/$kitver/km/ARM64"
if [ -z "${WDK_CX_LIBS:-}" ]; then
    if [ -f "$kit/Lib/$kitver/km/ARM64/wificx/1.2/wificxstub.lib" ]; then
        cp "$kit/Lib/$kitver/km/ARM64/wificx/1.2/wificxstub.lib" \
           "$kit/Lib/$kitver/km/ARM64/netcx/kmdf/adapter/2.5/netadaptercxstub.lib" \
           "$kit/Lib/$kitver/km/ARM64/ndis.lib" "$out/libs/"
    else
        unzip -j -o "$cache/wdk-arm64.nupkg" "$libdir/wificx/1.2/wificxstub.lib" \
            "$libdir/netcx/kmdf/adapter/2.5/netadaptercxstub.lib" "$libdir/ndis.lib" -d "$out/libs" >/dev/null
    fi
fi
for unit in j813wlan wlan/n1-auth-guest wlan/n1-data-guest wlan/n1-bss wlan/n1-host-key wlan/n1-wdi wlan/n1-wdi-key wlan/n1-scan; do
    clang --target=aarch64-pc-windows-msvc -std=c11 -fms-extensions -ffreestanding \
        -Wno-invalid-token-paste -Wno-pragma-pack -Wno-ignored-attributes \
        -D_KERNEL_MODE -D_ARM64_ -DNTDDI_VERSION=0x0a000010 -D_WIN32_WINNT=0x0a00 \
        -Xclang -cfguard -DKMDF_VERSION_MAJOR=1 -DKMDF_VERSION_MINOR=33 \
        -DNET_VERSION_MAJOR=2 -DNET_VERSION_MINOR=5 -DWIFI_VERSION_MAJOR=1 -DWIFI_VERSION_MINOR=2 \
        -isystem "$shared" -isystem "$shared/netcx/shared/1.0" -isystem "$km" \
        -isystem "$km/wificx/1.2" -isystem "$km/netcx/kmdf/adapter/2.5" \
        -isystem "$kit/Include/wdf/kmdf/1.33" -idirafter "$km/crt" \
        -I "$src" -ffunction-sections -Wall -Wextra -Werror -O2 -c "$src/$unit.c" -o "$out/obj/${unit##*/}.obj"
done
# Both the connect completion and the association result use the WDK TLV
# generator from Glass. This is unconditional: the hand-written fallback is
# only for messages the reference encoder does not cover (open/failed peers).
sh "$src/build-glass-wdi.sh" "$out/obj"
fullkit=${GLASS_WDK:-"$kit"}
"${LLD_LINK:-lld-link}" /machine:arm64 /driver /subsystem:native,10.00 /osversion:10.0 /guard:cf \
    /tsaware:no /nodefaultlib /entry:FxDriverEntry /timestamp:0 "/out:$out/j813wlan.sys" \
    "$out/obj/j813wlan.obj" "$out/obj/n1-auth-guest.obj" "$out/obj/n1-data-guest.obj" "$out/obj/n1-bss.obj" \
    "$out/obj/n1-host-key.obj" "$out/obj/n1-wdi.obj" "$out/obj/n1-wdi-key.obj" \
    "$out/obj/n1-scan.obj" \
    "$out/obj/CentauriWifiWdi.obj" "$out/obj/j813-glass-alloc.obj" \
    "$fullkit/Lib/$kitver/km/ARM64/wlan/2.0/WificxTLVGenParse.lib" /opt:ref \
    "/libpath:$kit/Lib/$kitver/km/ARM64" "/libpath:$kit/Lib/wdf/kmdf/ARM64/1.33" \
    "/libpath:${WDK_CX_LIBS:-$out/libs}" \
    netadaptercxstub.lib wificxstub.lib wdfdriverentry.lib wdfldr.lib ntoskrnl.lib ndis.lib \
    hal.lib libcntpr.lib bufferoverflowfastfailk.lib
awk -v version="$version" -v date="$date" -v rev="${rev:-0}" '
    /^DriverVer=/ {sub(/\r$/, ""); $0="DriverVer=" date "," version}
    rev == 1 && /^%Device%=N1,/ {sub(/\r$/, ""); $0=$0 "&REV_01"}
    {sub(/\r$/, ""); printf "%s\r\n", $0}
' "$src/j813wlan.inf" > "$out/j813wlan.inf"
