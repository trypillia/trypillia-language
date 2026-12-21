#!/usr/bin/env bash
# Differential tests for `trypillia build --aot`.
#
#   aot_tests/run_aot_tests.sh <path/to/trypillia> [path/to/libtrypillia_rt.a]
#
# For every aot_tests/*.try program:
#   * reject_*.try   must be REFUSED by `build --aot` (non-zero exit, no binary).
#   * everything else is run through the interpreter and through an AOT-built
#     binary. stdout, exit code and the "Panic:" line (if any) must be identical.
#
# The interpreter is the oracle. An AOT build that "succeeds" but behaves
# differently is exactly the class of bug this suite exists to catch.
#
# Some programs here are wrong on purpose (a call with the wrong number of arguments, an
# undefined name) to compare the run-time panics. Both tools are given --no-check so the
# analysis does not stop them before that point.

set -u

TRY="${1:?usage: $0 <trypillia> [libtrypillia_rt.a]}"
RT="${2:-}"
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TRY="$(cd "$(dirname "$TRY")" && pwd)/$(basename "$TRY")"
IS_WIN=0
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) IS_WIN=1 ;;
esac
to_native() {
    if [ "$IS_WIN" -eq 1 ]; then
        cygpath -m "$1"
    else
        printf '%s' "$1"
    fi
}
if [ -n "$RT" ]; then
    export TRYPILLIA_RT_PATH="$(to_native "$(cd "$(dirname "$RT")" && pwd)/$(basename "$RT")")"
fi
EMU=()
if [ -n "${TRYPILLIA_EMU:-}" ]; then
    read -r -a EMU <<< "$TRYPILLIA_EMU"
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

pass=0
fail=0
failures=()

note_fail() {
    fail=$((fail + 1))
    failures+=("$1")
    echo "FAIL  $1"
    shift
    for line in "$@"; do echo "      $line"; done
}

for src in "$DIR"/*.try; do
    name="$(basename "$src" .try)"
    if [ "$IS_WIN" -eq 1 ]; then
        bin="$WORK/$name.exe"
    else
        bin="$WORK/$name.bin"
    fi
    src_native="$(to_native "$src")"
    bin_native="$(to_native "$bin")"

    if [[ "$name" == reject_* ]]; then
        if ${EMU[@]+"${EMU[@]}"} "$TRY" build --no-check --aot "$src_native" "$bin_native" >"$WORK/$name.build" 2>&1; then
            note_fail "$name" "expected build --aot to be refused, but it succeeded"
        elif [ -e "$bin" ]; then
            note_fail "$name" "build was refused but left a binary behind"
        else
            pass=$((pass + 1))
            echo "ok    $name (rejected)"
        fi
        continue
    fi

    timeout 30 ${EMU[@]+"${EMU[@]}"} "$TRY" --no-check "$src_native" >"$WORK/$name.exp.out" 2>"$WORK/$name.exp.err"
    exp_rc=$?

    # The interpreter exits 0 even after a parse error (it runs the statements
    # before the error), which would make a broken test program look green.
    if grep -q 'Error while parsing' "$WORK/$name.exp.err"; then
        note_fail "$name" "test program is invalid for the interpreter:" "$(grep -m1 'Error while parsing' "$WORK/$name.exp.err")"
        continue
    fi

    if ! ${EMU[@]+"${EMU[@]}"} "$TRY" build --no-check --aot "$src_native" "$bin_native" >"$WORK/$name.build" 2>&1; then
        note_fail "$name" "build --aot failed:" "$(tail -3 "$WORK/$name.build" | tr '\n' ' ')"
        continue
    fi

    timeout 30 ${EMU[@]+"${EMU[@]}"} "$bin" >"$WORK/$name.got.out" 2>"$WORK/$name.got.err"
    got_rc=$?

    problems=()
    if ! cmp -s "$WORK/$name.exp.out" "$WORK/$name.got.out"; then
        problems+=("stdout differs:")
        problems+=("  expected: $(head -c 300 "$WORK/$name.exp.out" | tr '\n' '|')")
        problems+=("  got:      $(head -c 300 "$WORK/$name.got.out" | tr '\n' '|')")
    fi
    if [ "$exp_rc" != "$got_rc" ]; then
        problems+=("exit code: expected $exp_rc, got $got_rc")
    fi
    exp_panic="$(grep -m1 '^Panic:' "$WORK/$name.exp.err" || true)"
    got_panic="$(grep -m1 '^Panic:' "$WORK/$name.got.err" || true)"
    if [ "$exp_panic" != "$got_panic" ]; then
        problems+=("panic message: expected '$exp_panic', got '$got_panic'")
    fi

    if [ ${#problems[@]} -eq 0 ]; then
        pass=$((pass + 1))
        echo "ok    $name"
    else
        note_fail "$name" "${problems[@]}"
    fi
done

echo
echo "AOT differential tests: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
