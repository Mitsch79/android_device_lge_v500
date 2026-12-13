#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
src=$(cd "$(dirname "$0")" && pwd)
out=$(realpath -m "${1:?Pass a test output directory}")
mkdir -p "$out"
cd "$out"
flags=(-Wall -Wextra -Werror -O2)
cc "${flags[@]}" "$src/indices.c" -lpng -o indices
./indices "$src/android-logo.png" v500_artwork.h
flags+=(-DV500_LOGO_TEST -I. "$src/v500-logo.c")
cc "${flags[@]}" -no-pie -fsanitize=address,undefined -fno-sanitize-recover=all -o native-test
"${V500_LOGO_CC:-clang}" --target=arm-linux-gnueabihf --gcc-toolchain=/usr \
    -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=hard -static -fuse-ld=lld \
    "${flags[@]}" -o v500-logo
./native-test > native-fb.bin
qemu-arm ./v500-logo > arm-fb.bin
cmp arm-fb.bin native-fb.bin
echo 'c2e6eaa274fe4b9bddbcca757cea0140a67b4779f156b27cd595283aad6b0617  arm-fb.bin' | sha256sum -c -
