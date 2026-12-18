#!/usr/bin/env bash
# Bare-metal (--freestanding) tests.
#   baremetal_tests/run_baremetal_tests.sh <path/to/trypillia>
#
#   reject_*.try   must be REFUSED by `build --freestanding`.
#   *.try          are booted in QEMU (x86-64, Multiboot); the bytes written to the
#                  serial port must equal the matching *.expected file.
# Needs nasm, ld, objcopy and qemu-system-x86_64 for the boot tests; if any is
# missing those tests are skipped (exit 0) while the reject tests still run.
set -u
TRY="${1:?usage: $0 <trypillia>}"
TRY="$(cd "$(dirname "$TRY")" && pwd)/$(basename "$TRY")"
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RT="$DIR/../runtime/freestanding"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

pass=0; fail=0; skip=0
for tool in nasm ld objcopy qemu-system-x86_64; do
    command -v "$tool" >/dev/null 2>&1 || { HAVE_BOOT=0; break; }
    HAVE_BOOT=1
done

for src in "$DIR"/reject_*.try; do
    name="$(basename "$src" .try)"
    if "$TRY" build --freestanding "$src" "$WORK/$name.o" >/dev/null 2>"$WORK/$name.err"; then
        echo "FAIL  $name (was accepted)"; fail=$((fail + 1))
    elif [ -e "$WORK/$name.o" ]; then
        echo "FAIL  $name (refused but left an object file)"; fail=$((fail + 1))
    else
        echo "ok    $name"; pass=$((pass + 1))
    fi
done

for src in "$DIR"/*.try; do
    name="$(basename "$src" .try)"
    case "$name" in reject_*) continue ;; esac
    if [ "${HAVE_BOOT:-0}" -ne 1 ]; then
        echo "skip  $name (nasm/ld/objcopy/qemu not installed)"; skip=$((skip + 1)); continue
    fi
    if ! "$RT/build.sh" "$TRY" "$src" "$WORK/$name" >"$WORK/$name.log" 2>&1; then
        echo "FAIL  $name (build)"; sed 's/^/      /' "$WORK/$name.log"; fail=$((fail + 1)); continue
    fi
    timeout 30 qemu-system-x86_64 -kernel "$WORK/$name/kernel.elf" -serial stdio -display none \
        -no-reboot -monitor none -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
        >"$WORK/$name.out" 2>/dev/null
    rc=$?
    # isa-debug-exit(0) makes QEMU exit with status 1; 124 = timeout; anything else = crash.
    if [ "$rc" -ne 1 ]; then
        echo "FAIL  $name (qemu exit status $rc, expected 1)"; fail=$((fail + 1)); continue
    fi
    if cmp -s "$WORK/$name.out" "$DIR/$name.expected"; then
        echo "ok    $name"; pass=$((pass + 1))
    else
        echo "FAIL  $name (serial output differs)"
        diff <(cat "$DIR/$name.expected") "$WORK/$name.out" | sed 's/^/      /' | head -10
        fail=$((fail + 1))
    fi
done

echo
echo "Bare-metal tests: $pass passed, $fail failed, $skip skipped"
[ "$fail" -eq 0 ]
