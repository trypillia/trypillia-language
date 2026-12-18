# Freestanding (bare-metal) Trypillia

`trypillia build --freestanding prog.try out.o` compiles a program to a relocatable
x86-64 ELF object with **no VM, no libc, no runtime library** and does not link it.
The object exports `trypillia_start`, which reserves the call-frame region on the stack,
runs the top-level script and then calls `fn kmain()` (change with `--entry=NAME`).

```sh
runtime/freestanding/build.sh build/trypillia examples/baremetal/kmain.try out/
qemu-system-x86_64 -kernel out/kernel.elf -serial stdio -display none \
    -device isa-debug-exit,iobase=0xf4,iosize=0x04
```

`build.sh` assembles `boot.asm` (Multiboot v1 → long mode, SSE on, 1 GiB identity map),
links it with the object using `link.ld` and converts the ELF to the ELF32 container
QEMU's `-kernel` loader requires (the code itself stays 64-bit).

## How it relates to the normal AOT path

The AOT backend has its own x86-64/ARM encoders and ELF/COFF/Mach-O writers; sljit is
used only by the JIT. `--freestanding` reuses the AOT IR and backend, but:

* top-level `fn name(...)` declarations are resolved **at compile time** and called
  directly (`IROp::CallNative`), instead of going through the VM's global table;
* calls to intrinsics become raw instructions (`IROp::Intrinsic`);
* anything that needs the runtime is a compile error, not a link error.

Values are still NaN-boxed doubles and compiled code keeps the VM's "slot frame"
convention: `rdi` = vm (null), `rsi` = frame base, `edx` = argc. Call frames overlap
inside the region reserved by `trypillia_start` (`ObjectOptions::frameBytes`, 64 KiB), so
recursion depth is bounded by it; there is no overflow check yet.

## Accepted subset

Numbers, booleans, `nil`, locals, `if`/`while`/`for`/`break`/`continue`, arithmetic,
comparison and bitwise operators, top-level `fn` with exactly its declared arguments,
recursion and the intrinsics below. Hex (`0x3F8`) and binary (`0b101`) integer literals
are lexed as decimal values (exact up to 2^53).

Rejected with a message naming the function: strings, lists, maps, classes, closures,
default arguments, global variables, indirect calls and any runtime builtin (`print`, ...).

## Intrinsics

| Call | Meaning |
| --- | --- |
| `mem_read_u8/u16/u32(addr)` | load, zero-extended |
| `mem_write_u8/u16/u32(addr, v)` | store (value truncated to the width) |
| `port_in8/16/32(port)` | `in` |
| `port_out8/16/32(port, v)` | `out` |
| `cpu_cli()`, `cpu_sti()`, `cpu_hlt()` | `cli`, `sti`, `hlt` |

Each access is emitted as one machine instruction directly on the frame values; nothing
is cached in a register across calls, so they are safe for MMIO. Arguments must be
numbers; anything else jumps to `aot_type_error_helper`.

## Symbols the boot code must provide

`aot_type_error_helper`, `aot_add_slow_helper`, `aot_values_equal_helper`,
`jit_mod_helper` (all in `boot.asm`). The compiler refuses to emit an object that
references anything else.

## Not done yet

* `ptr<T>`/`as` syntax, 64-bit memory access, `struct`/`@packed`, `extern "C"` ABI
  (needs frontend and type-system work; today everything is a double).
* Static typing of results so the `aot_add_slow_helper`/`aot_type_error_helper` checks
  can be elided; a zero-check mode for kernels.
* A custom allocator interface and heap values (stage 2 of the plan).
* aarch64/arm32 freestanding backends.
