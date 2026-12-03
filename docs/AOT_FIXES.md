# AOT (`build --aot`) stability fixes

Branch `feat/aot-compilation` had no AOT tests and no CI on branches. Reading
the generated machine code and diffing against the interpreter showed that
almost every non-trivial `--aot` binary either crashed or silently computed
the wrong thing. This change fixes all of it and adds the tests that were
missing.

Scope of `--aot` (Phase 1) is unchanged: **numeric / boolean / nil top-level
scripts**. Anything else is now refused at build time with a clear message
instead of producing a binary that misbehaves.

## Defects fixed

| # | Where | Symptom | Cause |
|---|-------|---------|-------|
| 1 | `x64/X64ObjectBackend.cpp` prologue | `SIGSEGV` on every `print` | Two `push`es left `rsp % 16 == 8` at every `call`; the helpers use aligned SSE stores. Now `sub rsp, 8` / `add rsp, 8` around the body. |
| 2 | `IRLowering.cpp` `OP_JUMP`, `OP_JUMP_IF_FALSE`, `OP_LOOP` | `while` ran its body once, `if/else` ran **both** branches | The computed bytecode target was only used for bookkeeping; the label was bound to the *next IR instruction*, so every jump had displacement 0. Forward jumps now bind when the bytecode target is reached, `OP_LOOP` binds to the recorded loop head. |
| 3 | `x64/Encoder.cpp` `cvttsd2siRM` | `SIGBUS` on `& \| ^ << >> ~` | ModRM `reg`/`rm` (and REX.R/B) swapped: `cvttsd2si rsp, xmm0` overwrote the stack pointer. |
| 4 | backend `And/Or/Xor` | crash in `~VM()` after correct output | Used callee-saved `RBX` without saving it. Generated code now only touches `RAX/RCX/RDX/RSI` and `XMM0-5`. |
| 5 | `IRLowering.cpp` `OP_TRUE/FALSE/NIL` | `true` printed as `1`, `nil` as `0` | Booleans/nil were materialised as `1.0`/`0.0`. Slots hold raw NaN-boxed `VMValue` bits, so they are now the VM's own encodings. |

Found while fixing (same class of problem, all covered by tests):

* **Truthiness**: `0` was falsy in AOT but truthy in the VM (only `false`/`nil`
  are falsy). `if`, `!`, `&&`, `||` now follow the VM.
* **Bitwise / shifts** use the VM's `int32_t` semantics (`1 << 32`, `1 << 31`,
  overflow, arithmetic `>>`), not 64-bit ones. Scratch space no longer
  aliases `args[0]`.
* **Comparisons with NaN**: `NaN < 1`, `NaN == NaN` were `true` (unordered
  `ucomisd` flags). Operand order / parity handling now match C++.
* **`-x`** used `0 - x` (`-0` became `+0`); now flips the sign bit.
* **Locals**: `OP_GET_LOCAL` never copied the local onto the stack, so reading
  a block-scoped variable read an uninitialised stack slot.
* **Type errors**: arithmetic/comparison on non-numbers produced NaN garbage.
  They now raise the VM's `Panic: Operands must be numbers.` (exit code 1);
  `+` on strings concatenates like the VM.
* **Globals / calls**: undefined variable, assignment to an undefined variable
  and calling a non-function raise the VM's panics instead of silently
  yielding `nil`.
* **`==` / `!=`** on non-numbers follow the VM (bool/nil/string rules).
* **Lists, maps, indexing, closures, upvalues** are rejected at build time:
  their JIT helpers have JIT semantics (silently return `0`) and the backend
  passed the wrong argument registers for several of them.
* `Encoder::movMI32` emitted a 64-bit store, so writing the two halves of a
  constant clobbered the neighbouring slot; now a true 32-bit store.
* `StoreAddr` stored to `args[0]` instead of `args[dst]`.
* Unbound jump labels were silently left as displacement 0 (`patchLabels`);
  the backend now fails the build instead.
* The executable stack: the hand-written ELF object has no
  `.note.GNU-stack`, so `ld` made the whole binary's stack executable. The
  link step now passes `-Wl,-z,noexecstack`.
* `--aot` is refused with a clear message on anything but x86-64 Linux.

## Build / CI

* `sljit` was fetched from `GIT_TAG master`; it is now pinned to a commit so
  builds are reproducible.
* `-Wl,--whole-archive` is GNU-ld only. `CMakeLists.txt` now picks the right
  spelling per platform (`/WHOLEARCHIVE` for MSVC, `-force_load` for Apple).
  *Not exercised on Windows/macOS in this change.*
* New `.github/workflows/ci.yml`: build, `ctest`, and a short fuzz run on every
  push / pull request (previously CI ran only on release tags).
* `build --help` documents `--aot`.

## Tests

* `aot_tests/*.try` + `aot_tests/run_aot_tests.sh`: every program is run
  through the interpreter and through `build --aot`; stdout, exit code and the
  `Panic:` line must match. `reject_*.try` must be refused by `--aot`.
  Registered with CTest as `trypillia_aot_differential`.
* `aot_tests/fuzz_aot.py`: random typed programs (all operators, locals,
  `if`, bounded loops, a few deliberate type errors), same comparison.
* Run both with `ctest --test-dir build --output-on-failure`.

Against the previous branch head the new suite fails 39 of 44 cases.

## Known limitations (unchanged by design)

* No functions, closures, strings, lists, maps, classes (rejected at build time).
* `.note.GNU-stack` is not emitted into the object itself (the linker flag
  above covers it).
