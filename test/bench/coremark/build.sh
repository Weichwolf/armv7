#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
set -eu
root=$1
out=$2
port=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out"
set -- --target=thumbv7em-none-eabi -mcpu=cortex-m4 -mthumb -O3 -ffreestanding \
  -mfloat-abi=soft -fno-jump-tables -fno-unwind-tables -falign-functions=2 \
  -DHAS_TIME_H=0 -DHAS_FLOAT=0 -DHAS_STDIO=0 -DHAS_C99=0 -DMAIN_HAS_NOARGC=1 \
  '-DCOMPILER_VERSION="Clang " __clang_version__' \
  '-DCOMPILER_FLAGS="-O3 -mcpu=cortex-m4 -mthumb -mfloat-abi=soft -ffreestanding -fno-jump-tables -fno-unwind-tables -falign-functions=2"'
for file in "$root"/core_list_join.c "$root"/core_main.c "$root"/core_matrix.c "$root"/core_state.c "$root"/core_util.c "$port/port.c"; do
  clang "$@" -I"$root" -isystem "$root/barebones" -c "$file" -o "$out/$(basename "$file" .c).o"
done
llvm-mc -triple=thumbv7em-none-eabi -mcpu=cortex-m4 -filetype=obj "$port/start.s" -o "$out/start.o"
ld.lld -T "$port/link.ld" "$out"/core_*.o "$out/port.o" "$out/start.o" -o "$out/coremark.elf"
llvm-objcopy --only-section=.text -O binary "$out/coremark.elf" "$out/text.bin"
llvm-objcopy --only-section=.data -O binary "$out/coremark.elf" "$out/data.bin"
llvm-nm --numeric-sort --print-size --defined-only "$out/coremark.elf" | awk '$3 ~ /^[tT]$/ && $2 != "00000000" { print $1, $2 }' > "$out/functions"
