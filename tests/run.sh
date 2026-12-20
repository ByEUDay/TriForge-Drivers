#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
test_c() {
    cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined "$@" -o "$t/check"
    "$t/check"
}
test_c tests/mtp-replay.c input/mtp.c
test_c tests/j813-hid-replay.c input/mtp.c input/j813-hid.c
test_c -Iwifi tests/j813-n1-host-key.c wifi/wlan/n1-host-key.c
test_c -Iwifi/wlan tests/j813-n1-wdi-key.c wifi/wlan/n1-wdi-key.c
test_c -Iaudio/drivers/AppleAopAudio audio/tools/test.c
CC=cc sh audio/drivers/AppleAopAudio/tests/run-host-tests.sh
CC=cc sh gpu/tools/one-tree/offscreen-test/run-host-tests.sh
