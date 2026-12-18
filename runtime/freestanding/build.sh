#!/usr/bin/env bash
# Build a bootable Multiboot kernel from a Trypillia program.
#   runtime/freestanding/build.sh <trypillia-binary> <program.try> <out-dir>
# Produces <out-dir>/{app.o,kernel64.elf,kernel.elf}. Requires: nasm, ld, objcopy.
set -euo pipefail
TRY="${1:?usage: $0 <trypillia> <program.try> <out-dir>}"
SRC="${2:?}"
OUT="${3:?}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
mkdir -p "$OUT"
"$TRY" build --freestanding "$SRC" "$OUT/app.o"
nasm -f elf64 "$HERE/boot.asm" -o "$OUT/boot.o"
ld -m elf_x86_64 -z noexecstack -T "$HERE/link.ld" -o "$OUT/kernel64.elf" "$OUT/boot.o" "$OUT/app.o"
# QEMU's -kernel Multiboot loader only accepts ELF32; the code is still 64-bit.
objcopy -O elf32-i386 "$OUT/kernel64.elf" "$OUT/kernel.elf"
echo "kernel: $OUT/kernel.elf"
