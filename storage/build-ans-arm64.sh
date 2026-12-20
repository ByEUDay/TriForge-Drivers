#!/bin/sh
set -eu

: "${WDK_ROOT:?Point WDK_ROOT at the WDK c directory}"
: "${SDK_SHARED:?Point SDK_SHARED at the Windows SDK shared include directory}"
: "${LLD_LINK:=lld-link}"

src=$(cd "${1:?Specify the patched SiliconNT ans source directory}" && pwd)
out=${2:?Specify the output directory}
version=${KIT_VERSION:-10.0.26100.0}
km="$WDK_ROOT/Include/$version/km"
libs="$WDK_ROOT/Lib/$version/km/ARM64"
mkdir -p "$out"

set --
for source in "$src"/core/*.c "$src"/miniport.c "$src"/env_storport.c \
    "$src"/dsd.c "$src"/scsi.c "$src"/format.c "$src"/log.c; do
    name=${source##*/}
    obj="$out/${name%.c}.obj"
    config=${ANS_TEST_CONFIG:-/dev/null}
    clang --target=aarch64-pc-windows-msvc -std=c11 -fms-extensions -ffreestanding \
        -D_KERNEL_MODE -D_ARM64_ -DNTDDI_VERSION=0x0a00000c -D_WIN32_WINNT=0x0a00 \
        -DANS_BUILD_ID="${ANS_BUILD_ID:-j813-readonly-v1}" -include "$config" \
        -isystem "$SDK_SHARED" -isystem "$km" \
        -idirafter "$km/crt" -Wno-invalid-token-paste -Wno-pragma-pack \
        -Wno-ignored-attributes -Xclang -cfguard -Wall -Wextra -Werror \
        -O2 -c "$source" -o "$obj"
    set -- "$@" "$obj"
done

"$LLD_LINK" /machine:arm64 /driver /subsystem:native,10.00 /osversion:10.0 \
    /guard:cf /tsaware:no /nodefaultlib /entry:GsDriverEntry /timestamp:0 \
    "/out:$out/ans.sys" "$@" "/libpath:$libs" \
    storport.lib ntoskrnl.lib hal.lib libcntpr.lib bufferoverflowfastfailk.lib
cp "$src/ans.inf" "$out/ans.inf"
