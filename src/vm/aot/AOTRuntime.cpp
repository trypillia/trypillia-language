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
#include <unordered_map>

#include "../core/VM.h"
#include "../memory/ObjectRuntime.h"

extern "C" double jit_call_helper(void *vm_ptr, double callee_val, double *args, int argCount);

namespace
{

using AotFn = double (*)(void *vm, double *args, int argCount, double n);
static thread_local int g_aot_call_depth = 1; // 1 = top-level script frame (mirrors VM::frames)

struct AotOpenUpvalue
{
    double *frameBase;
    int slot;
    ObjUpvalue *upvalue;
};

static thread_local std::vector<AotOpenUpvalue> g_aot_open_upvalues;

static ObjUpvalue *aotCaptureUpvalue(double *frameBase, int slot)
{
    for (auto &entry : g_aot_open_upvalues)
    {
        if (entry.frameBase == frameBase && entry.slot == slot)
            return entry.upvalue;
    }
    auto *uv = new ObjUpvalue(reinterpret_cast<VMValue *>(&frameBase[slot]));
    g_aot_open_upvalues.push_back({frameBase, slot, uv});
    return uv;
}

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

// OP_CONSTANT (ObjString): materialize a string literal stored in .rodata into
// a NaN-boxed ObjString*, cached by its immutable .rodata address so literals
// evaluated inside hot loops allocate only once per VM.
extern "C" double aot_make_string_helper(void *vm_ptr, const char *data, int len)
{
    static thread_local void *cachedVm = nullptr;
    static thread_local std::unordered_map<const char *, double> cache;
    if (cachedVm != vm_ptr)
    {
        cache.clear();
        cachedVm = vm_ptr;
    }
    auto it = cache.find(data);
    if (it != cache.end())
        return it->second;

    size_t n = len > 0 ? static_cast<size_t>(len) : 0;
    auto *str = new ObjString(std::string(data ? data : "", n));
    double bits = toBits(VMValue(static_cast<Obj *>(str)));
    cache.emplace(data, bits);
    return bits;
}

// Close every open upvalue belonging to `frameBase` at slot >= `fromSlot`.
extern "C" void aot_close_upvalues_helper(double *frameBase, int fromSlot)
{
    size_t write = 0;
    for (size_t i = 0; i < g_aot_open_upvalues.size(); ++i)
    {
        auto &entry = g_aot_open_upvalues[i];
        if (entry.frameBase == frameBase && entry.slot >= fromSlot)
        {
            entry.upvalue->closed = *entry.upvalue->location;
            entry.upvalue->location = &entry.upvalue->closed;
        }
        else
        {
            if (write != i)
                g_aot_open_upvalues[write] = entry;
            ++write;
        }
    }
    g_aot_open_upvalues.resize(write);
}

// OP_GET_UPVALUE: read current closure's captured upvalue slot.
extern "C" double aot_get_upvalue_helper(void *vm_ptr, int slot)
{
    VM *vm = static_cast<VM *>(vm_ptr);
    if (!vm->jitClosure || slot < 0 || slot >= static_cast<int>(vm->jitClosure->upvalues.size()) ||
        !vm->jitClosure->upvalues[slot])
        panic("Invalid upvalue access.");
    return toBits(*vm->jitClosure->upvalues[slot]->location);
}

// OP_SET_UPVALUE: write current closure's captured upvalue slot.
extern "C" void aot_set_upvalue_helper(void *vm_ptr, int slot, double val_bits)
{
    VM *vm = static_cast<VM *>(vm_ptr);
    if (!vm->jitClosure || slot < 0 || slot >= static_cast<int>(vm->jitClosure->upvalues.size()) ||
        !vm->jitClosure->upvalues[slot])
        panic("Invalid upvalue access.");
    *vm->jitClosure->upvalues[slot]->location = fromBits(val_bits);
}

// OP_CLOSURE: wrap an AOT-compiled native function pointer into an ObjClosure,
// capturing any upvalues described by `upval_desc` (pairs of [isLocal, index]).
// `meta` packs: bits 0..15 = (int16_t)arity, bits 16..31 = (int16_t)maxArity,
// bits 32..63 = (uint32_t)upvalCount.
extern "C" double aot_make_closure_with_upvalues_helper(void *vm_ptr, void *fn_ptr, const char *name, uint64_t meta,
                                                        double *frame_args, const uint8_t *upval_desc)
{
    VM *vm = static_cast<VM *>(vm_ptr);
    int arity = static_cast<int16_t>(meta & 0xFFFFu);
    int maxArity = static_cast<int16_t>((meta >> 16) & 0xFFFFu);
    int upvalCount = static_cast<int>(meta >> 32);

    auto *func = new ObjFunction();
    func->name = name ? name : "";
    func->arity = arity;
    func->maxArity = maxArity;
    func->upvalueCount = upvalCount;
    func->chunk = nullptr;
    func->jitAddr = fn_ptr;

    auto *closure = new ObjClosure(func);
    closure->upvalues.reserve(static_cast<size_t>(upvalCount));
    for (int i = 0; i < upvalCount; ++i)
    {
        uint8_t isLocal = upval_desc[i * 2];
        uint8_t index = upval_desc[i * 2 + 1];
        if (isLocal)
        {
            closure->upvalues.push_back(aotCaptureUpvalue(frame_args, static_cast<int>(index)));
        }
        else
        {
            if (!vm->jitClosure || index >= vm->jitClosure->upvalues.size())
                panic("Invalid enclosing upvalue capture.");
            closure->upvalues.push_back(vm->jitClosure->upvalues[index]);
        }
    }
    return toBits(VMValue(closure));
}

// OP_CLOSURE (upvalueCount == 0): wrap an AOT-compiled native function pointer
// into an ObjClosure so it behaves identically to VM closures (first-class
// values, globals/locals, printing as "<closure name>", identity equality).
extern "C" double aot_make_closure_helper(void *vm_ptr, void *fn_ptr, const char *name, int arity, int maxArity)
{
    uint64_t meta = (static_cast<uint64_t>(static_cast<uint16_t>(static_cast<int16_t>(arity)))) |
                    (static_cast<uint64_t>(static_cast<uint16_t>(static_cast<int16_t>(maxArity))) << 16);
    return aot_make_closure_with_upvalues_helper(vm_ptr, fn_ptr, name, meta, nullptr, nullptr);
}

// OP_BUILD_LIST: construct ObjList from `count` contiguous stack slots.
extern "C" double aot_build_list_helper(double *elems, int count)
{
    std::vector<VMValue> values;
    values.reserve(count > 0 ? static_cast<size_t>(count) : 0);
    for (int i = 0; i < count; ++i)
        values.push_back(fromBits(elems[i]));
    return toBits(VMValue(static_cast<Obj *>(new ObjList(values))));
}

// OP_BUILD_MAP: construct ObjMap from `count` (key, value) pairs on the stack.
// Iterates in reverse to match VM::run()'s pop order when keys repeat.
extern "C" double aot_build_map_helper(double *pairs, int count)
{
    auto *map = new ObjMap();
    for (int i = count - 1; i >= 0; --i)
    {
        VMValue key = fromBits(pairs[i * 2]);
        VMValue val = fromBits(pairs[i * 2 + 1]);
        map->values[key] = val;
    }
    return toBits(VMValue(static_cast<Obj *>(map)));
}

// OP_INDEX_GET: index into list, string (UTF-8 codepoint), or map, matching
// VM::executeIndexGet() semantics and panic messages.
extern "C" double aot_index_get_helper(double obj_bits, double idx_bits)
{
    VMValue obj = fromBits(obj_bits);
    VMValue idx = fromBits(idx_bits);
    if (obj.isList())
    {
        auto *list = obj.asList();
        if (!idx.isNumber())
            panic("List index must be a number.");
        int i = static_cast<int>(idx.asNumber());
        if (i < 0 || i >= static_cast<int>(list->elements.size()))
            panic("Index out of bounds.");
        return toBits(list->elements[static_cast<size_t>(i)]);
    }
    if (obj.isString())
    {
        std::string str = obj.asString()->flatten();
        if (!idx.isNumber())
            panic("String index must be a number.");
        int i = static_cast<int>(idx.asNumber());
        int len = utf8_length(str);
        if (i < 0 || i >= len)
            panic("String index out of bounds.");
        return toBits(VMValue(utf8_char_at(str, i)));
    }
    if (obj.isMap())
    {
        auto *map = obj.asMap();
        auto it = map->values.find(idx);
        if (it != map->values.end())
            return toBits(it->second);
        return toBits(VMValue(nullptr));
    }
    panic("Can only index into lists, maps, or strings.");
}

// OP_INDEX_SET: mutate list or map element, returning the assigned value.
extern "C" double aot_index_set_helper(double obj_bits, double idx_bits, double val_bits)
{
    VMValue obj = fromBits(obj_bits);
    VMValue idx = fromBits(idx_bits);
    VMValue val = fromBits(val_bits);
    if (obj.isList())
    {
        auto *list = obj.asList();
        if (!idx.isNumber())
            panic("List index must be a number.");
        int i = static_cast<int>(idx.asNumber());
        if (i < 0 || i >= static_cast<int>(list->elements.size()))
            panic("Index out of bounds.");
        list->elements[static_cast<size_t>(i)] = val;
        return val_bits;
    }
    if (obj.isMap())
    {
        auto *map = obj.asMap();
        map->values[idx] = val;
        return val_bits;
    }
    panic("Can only set elements in lists or maps.");
}

// OP_ITER_HAS_NEXT: check whether `idx` is still within list or UTF-8 string bounds.
extern "C" double aot_iter_has_next_helper(double iterable_bits, double idx_bits)
{
    VMValue iterable = fromBits(iterable_bits);
    VMValue idx = fromBits(idx_bits);
    if (idx.isNumber())
    {
        int i = static_cast<int>(idx.asNumber());
        if (iterable.isList())
            return toBits(VMValue(i < static_cast<int>(iterable.asList()->elements.size())));
        if (iterable.isString())
            return toBits(VMValue(i < utf8_length(iterable.asString()->flatten())));
    }
    panic("Invalid operand types for iteration.");
}

// OP_CALL: dispatch native functions and AOT-compiled user closures with the
// same arity validation, default-parameter nil padding, and recursion depth
// limit as VM::executeCall().
extern "C" double aot_call_helper(void *vm_ptr, double callee_bits, double *args, int argCount)
{
    VMValue callee = fromBits(callee_bits);
    if (callee.isNative())
    {
        ObjNative *native = callee.asNative();
        if (native->arity != -1 && argCount != native->arity)
        {
            panic("Expected " + std::to_string(native->arity) + " arguments but got " + std::to_string(argCount) +
                  ".");
        }
        return jit_call_helper(vm_ptr, callee_bits, args, argCount);
    }
    if (callee.isClosure())
    {
        ObjClosure *closure = callee.asClosure();
        ObjFunction *func = closure->function;
        if (!func || !func->jitAddr)
            panic("Cannot call uncompiled AOT function.");
        if (func->arity != -1 && (argCount < func->arity || argCount > func->maxArity))
        {
            std::string expected = func->arity == func->maxArity
                                       ? std::to_string(func->arity)
                                       : std::to_string(func->arity) + "-" + std::to_string(func->maxArity);
            panic("Expected " + expected + " arguments but got " + std::to_string(argCount) + ".");
        }
        if (g_aot_call_depth >= 256)
            panic("Stack overflow.");

        int filledArgs = argCount;
        if (func->maxArity != -1 && filledArgs < func->maxArity)
            filledArgs = func->maxArity;
        if (filledArgs + 1 > 256)
            panic("Stack overflow.");

        double frameArgs[256];
        frameArgs[0] = callee_bits;
        for (int i = 0; i < argCount; ++i)
            frameArgs[i + 1] = args[i + 1];
        double nilBits = toBits(VMValue(nullptr));
        for (int i = argCount; i < filledArgs; ++i)
            frameArgs[i + 1] = nilBits;

        auto fn = reinterpret_cast<AotFn>(func->jitAddr);
        VM *vm = static_cast<VM *>(vm_ptr);
        ObjClosure *savedClosure = vm->jitClosure;
        vm->jitClosure = closure;
        ++g_aot_call_depth;
        double ret = fn(vm_ptr, frameArgs, filledArgs, filledArgs > 0 ? frameArgs[1] : 0.0);
        --g_aot_call_depth;
        aot_close_upvalues_helper(frameArgs, 0);
        vm->jitClosure = savedClosure;
        return ret;
    }
    panic("Can only call functions and classes.");
}
