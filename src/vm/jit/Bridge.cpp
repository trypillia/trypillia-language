#include <cmath>
#include <cstring>
#include <vector>

#include "JitFrame.h"
#include "../core/VM.h"
#include "../memory/ObjectRuntime.h"


extern "C" void jit_deopt_helper(void *vm_ptr)
{
    VM *vm = static_cast<VM *>(vm_ptr);
    vm->jitDeoptNeeded = true;
}

// The backend only closes local captures here when the enclosing frame
// immediately returns. Captures inherited from its parent keep their cell.
extern "C" void jit_make_closure_helper(VM *vm, double *slots, int dst, size_t offset)
{
    auto *parent = vm->jitClosure;
    auto *chunk = parent->function->chunk;
    const uint8_t *operand = chunk->code.data() + offset + 1;
    auto *child = chunk->constants[(operand[0] << 8) | operand[1]].asFunction();
    auto *closure = new ObjClosure(child);
    VMValue value(closure);
    std::memcpy(slots + dst, &value, sizeof(value));
    operand += 2;
    for (int i = 0; i < child->upvalueCount; ++i, operand += 2)
    {
        int index = operand[1];
        if (operand[0])
        {
            auto *cell = new ObjUpvalue(nullptr);
            std::memcpy(static_cast<void *>(&cell->closed), slots + index, sizeof(VMValue));
            cell->location = &cell->closed;
            closure->upvalues.push_back(cell);
        }
        else
        {
            closure->upvalues.push_back(parent->upvalues[index]);
        }
    }
}

extern "C" double jit_mod_helper(double a, double b)
{
    return std::fmod(a, b);
}

extern "C" double jit_call_helper(void *vm_ptr, double callee_val, double *args, int argCount)
{
    VM *vm = static_cast<VM *>(vm_ptr);
    VMValue result = nullptr;
    ObjClosure *savedJitClosure = vm->jitClosure;

    uint64_t calleeRaw;
    memcpy((void *)&calleeRaw, &callee_val, sizeof(uint64_t));
    bool isObj = (calleeRaw & (QNAN | SIGN_BIT)) == (QNAN | SIGN_BIT);
    if (isObj)
    {
        Obj *obj = (Obj *)(uintptr_t)(calleeRaw & ~(SIGN_BIT | QNAN));
        if (obj->type == ObjType::OBJ_NATIVE)
        {
            std::vector<VMValue> vmArgs(argCount);
            for (int i = 0; i < argCount; i++)
            {
                memcpy((void *)&vmArgs[i], &args[i + 1], sizeof(double));
            }
            ObjNative *native = (ObjNative *)obj;
            result = native->function(argCount, vmArgs.data());
        }
        else if (obj->type == ObjType::OBJ_CLOSURE)
        {
            ObjClosure *closure = (ObjClosure *)obj;
            ObjFunction *function = closure->function;

            auto it = vm->compiledFuncs.find(function);
            bool ranJit = false;
            if (it != vm->compiledFuncs.end() && it->second != nullptr)
            {
                JitFunc nativeJitFunc = it->second;
                JitFrame frame(function->jitFrameSlots, argCount);
                double *freshArgs = frame.data();
                std::memcpy((void *)freshArgs, args, (argCount + 1) * sizeof(double));
                vm->jitClosure = closure;
                vm->jitDeoptNeeded = false;
                double jitRes = nativeJitFunc(vm, freshArgs, argCount, argCount > 0 ? freshArgs[1] : 0.0);
                vm->jitClosure = savedJitClosure;
                if (!vm->jitDeoptNeeded)
                {
                    result = jitRes;
                    ranJit = true;
                }
                else
                {
                    vm->jitDeoptNeeded = false;
                }
            }
            if (!ranJit)
            {
                std::vector<VMValue> vmArgs(argCount);
                for (int i = 0; i < argCount; i++)
                {
                    memcpy((void *)&vmArgs[i], &args[i + 1], sizeof(double));
                }
                VMValue callee;
                memcpy((void *)&callee, &callee_val, sizeof(double));
                vm->jitClosure = nullptr;
                result = vm->callClosure(callee, argCount, vmArgs.data());
                vm->jitClosure = savedJitClosure;
            }
        }
        else if (obj->type == ObjType::OBJ_BOUND_METHOD)
        {
            ObjBoundMethod *bound = (ObjBoundMethod *)obj;
            VMValue method = bound->method;
            VMValue receiver = bound->receiver;
            if (method.isClosure())
            {
                std::vector<VMValue> vmArgs(argCount + 1);
                vmArgs[0] = receiver;
                for (int i = 0; i < argCount; i++)
                {
                    memcpy((void *)&vmArgs[i + 1], &args[i + 1], sizeof(double));
                }
                vm->jitClosure = nullptr;
                result = vm->callClosure(method, argCount + 1, vmArgs.data());
                vm->jitClosure = savedJitClosure;
            }
            else if (method.isNative())
            {
                ObjNative *native = method.asNative();
                std::vector<VMValue> vmArgs(argCount + 1);
                vmArgs[0] = receiver;
                for (int i = 0; i < argCount; i++)
                {
                    memcpy((void *)&vmArgs[i + 1], &args[i + 1], sizeof(double));
                }
                result = native->function(argCount + 1, vmArgs.data());
            }
        }
        else if (obj->type == ObjType::OBJ_CLASS)
        {
            VMValue classVal;
            memcpy((void *)&classVal, &callee_val, sizeof(double));
            std::vector<VMValue> vmArgs(argCount);
            for (int i = 0; i < argCount; i++)
            {
                memcpy((void *)&vmArgs[i], &args[i + 1], sizeof(double));
            }
            vm->jitClosure = nullptr;
            result = vm->instantiateClass(classVal, argCount, vmArgs.data());
            vm->jitClosure = savedJitClosure;
        }
    }

    double ret;
    memcpy((void *)&ret, &result, sizeof(double));
    return ret;
}

extern "C" void jit_set_global_helper(void *vm_ptr, const char *name, double val_d)
{
    VM *vm = static_cast<VM *>(vm_ptr);
    VMValue val;
    memcpy((void *)&val, &val_d, sizeof(double));
    vm->globals[name] = val;
}
