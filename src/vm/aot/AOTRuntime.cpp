// AOTRuntime.cpp — slow-path helpers for AOT-compiled Trypillia code.
//
// The AOT backend inlines the fast paths (number-only arithmetic, number
// comparisons, boolean/nil truthiness). Everything the bytecode VM would do
// differently for non-number operands, or that would raise a runtime error,
// is routed to the helpers below so that an AOT binary behaves exactly like
// `trypillia file.try`: same results, same "Panic:" failures, exit code 1.
//
// This file is compiled into `trypillia_rt` and therefore linked into every
// AOT-produced executable.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

#include "../core/VM.h"
#include "../memory/ObjectRuntime.h"

extern "C" double jit_call_helper(void *vm_ptr, double callee_val, double *args, int argCount);

namespace
{

VMValue fromBits(double d)
{
    VMValue v;
    std::memcpy(static_cast<void *>(&v), &d, sizeof(double));
    return v;
}

double toBits(const VMValue &v)
{
    double d;
    std::memcpy(&d, static_cast<const void *>(&v), sizeof(double));
    return d;
}

[[noreturn]] void panic(const std::string &message)
{
    std::cout.flush();
    std::cerr << "\nPanic: " << message << "\n\n";
    std::cerr << "Traceback (most recent call last):\n  in <aot-compiled script>\n";
    std::cerr.flush();
    std::exit(1);
}

} // namespace

// Raise the VM's "operand type" runtime error. kind: 0 = binary, 1 = unary,
// 2 = binary add (numbers or strings).
extern "C" void aot_type_error_helper(int kind)
{
    switch (kind)
    {
    case 1:
        panic("Operand must be a number.");
    case 2:
        panic("Operands must be numbers or strings.");
    default:
        panic("Operands must be numbers.");
    }
}

// OP_ADD when at least one operand is not a number: string concatenation, or
// a runtime error — identical to VM::run().
extern "C" double aot_add_slow_helper(double a_bits, double b_bits)
{
    VMValue a = fromBits(a_bits);
    VMValue b = fromBits(b_bits);
    if (a.isNumber() && b.isNumber())
        return toBits(VMValue(a.asNumber() + b.asNumber()));
    if (a.isString() || b.isString())
    {
        ObjString *strA = a.isString() ? a.asString() : new ObjString(a.toString());
        ObjString *strB = b.isString() ? b.asString() : new ObjString(b.toString());
        return toBits(VMValue(static_cast<Obj *>(new ObjString(strA, strB))));
    }
    panic("Operands must be numbers or strings.");
}

// OP_EQUAL for operand pairs that are not both numbers (VM semantics:
// strings compare by content, bools by value, nil == nil, anything else is
// unequal). Returns 1 / 0.
extern "C" int aot_values_equal_helper(double a_bits, double b_bits)
{
    VMValue a = fromBits(a_bits);
    VMValue b = fromBits(b_bits);
    if (a.isNumber() && b.isNumber())
        return a.asNumber() == b.asNumber() ? 1 : 0;
    if (a.isString() && b.isString())
        return a.asString()->flatten() == b.asString()->flatten() ? 1 : 0;
    if (a.isBool() && b.isBool())
        return a.asBool() == b.asBool() ? 1 : 0;
    if (a.isNil() && b.isNil())
        return 1;
    return 0;
}

// OP_GET_GLOBAL: unlike jit_get_global_helper this raises the VM's
// "Undefined variable" error instead of silently returning nil.
extern "C" double aot_get_global_helper(void *vm_ptr, const char *name)
{
    VM *vm = static_cast<VM *>(vm_ptr);
    auto it = vm->globals.find(name);
    if (it == vm->globals.end())
        panic(std::string("Undefined variable '") + name + "'.");
    return toBits(it->second);
}

// OP_SET_GLOBAL: assignment to a variable that was never defined is an error.
extern "C" void aot_set_global_helper(void *vm_ptr, const char *name, double val_bits)
{
    VM *vm = static_cast<VM *>(vm_ptr);
    auto it = vm->globals.find(name);
    if (it == vm->globals.end())
        panic(std::string("Undefined variable '") + name + "'.");
    it->second = fromBits(val_bits);
}

// OP_CALL: only native functions can exist in a Phase-1 AOT program (user
// functions/closures/classes are rejected at compile time). Calling anything
// else is the VM's "Can only call functions and classes." error.
extern "C" double aot_call_helper(void *vm_ptr, double callee_bits, double *args, int argCount)
{
    VMValue callee = fromBits(callee_bits);
    if (!callee.isNative())
        panic("Can only call functions and classes.");
    return jit_call_helper(vm_ptr, callee_bits, args, argCount);
}
