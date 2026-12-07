#include "trypillia_embedded.h"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
#include "../src/frontend/ast/AST.h"
#include "../src/frontend/ast/ASTOptimizer.h"
#include "../src/frontend/lexer/Lexer.h"
#include "../src/frontend/module/ModuleLoader.h"
#include "../src/frontend/parser/Parser.h"
#include "../src/frontend/semantic/SemanticAnalyzer.h"
#include "../src/utils/ErrorHandling.h"
#include "../src/vm/compiler/BytecodeCompiler.h"
#endif
#include "../src/native/core/Core.h"
#include "../src/native/net/Net.h"
#include "../src/vm/core/VM.h"
#include "../src/vm/memory/GC.h"
#include "../src/vm/serializer/Serializer.h"

namespace
{
struct NativeBinding
{
    trypillia_vm_t *owner = nullptr;
    trypillia_native_fn fn = nullptr;
    void *userData = nullptr;
};
} // namespace

struct trypillia_vm
{
    VM vm;
    std::string lastError;
    std::string returnStringBuf;
    std::vector<uint8_t> returnBytesBuf;
    std::vector<std::unique_ptr<NativeBinding>> bindings;
    trypillia_step_fn stepFn = nullptr;
    void *stepUserData = nullptr;
    trypillia_module_loader_fn moduleLoaderFn = nullptr;
    void *moduleLoaderUserData = nullptr;
};

namespace
{
bool extractByteList(const VMValue &val, std::vector<uint8_t> &out)
{
    if (!val.isList())
        return false;
    auto *list = val.asList();
    out.clear();
    out.reserve(list->elements.size());
    for (const auto &el : list->elements)
    {
        if (!el.isNumber())
            return false;
        double d = el.asNumber();
        if (d < 0.0 || d > 255.0)
            return false;
        uint8_t b = static_cast<uint8_t>(d);
        if (static_cast<double>(b) != d)
            return false;
        out.push_back(b);
    }
    return true;
}

VMValue cValToVMValue(const trypillia_val_t &val)
{
    switch (val.type)
    {
    case TRYPILLIA_VAL_BOOL:
        return VMValue(val.as.boolean != 0);
    case TRYPILLIA_VAL_NUMBER:
        return VMValue(val.as.number);
    case TRYPILLIA_VAL_STRING:
        return val.as.string ? VMValue(std::string(val.as.string)) : VMValue(std::string(""));
    case TRYPILLIA_VAL_BYTES: {
        std::vector<VMValue> elems;
        if (val.as.bytes.data && val.as.bytes.len > 0)
        {
            elems.reserve(val.as.bytes.len);
            for (size_t i = 0; i < val.as.bytes.len; ++i)
            {
                elems.push_back(VMValue(static_cast<double>(val.as.bytes.data[i])));
            }
        }
        return VMValue(new ObjList(elems));
    }
    case TRYPILLIA_VAL_NIL:
    default:
        return VMValue(nullptr);
    }
}

trypillia_val_t vmValueToCVal(trypillia_vm_t *vm, const VMValue &val)
{
    if (val.isBool())
        return trypillia_val_bool(val.asBool() ? 1 : 0);
    if (val.isNumber())
        return trypillia_val_number(val.asNumber());
    if (val.isString())
    {
        vm->returnStringBuf = val.asString()->flatten();
        return trypillia_val_string(vm->returnStringBuf.c_str());
    }
    if (extractByteList(val, vm->returnBytesBuf))
    {
        return trypillia_val_bytes(vm->returnBytesBuf.data(), vm->returnBytesBuf.size());
    }
    return trypillia_val_nil();
}

VMValue nativeTrampoline(int argCount, VMValue *args)
{
    if (!args || !args[-1].isNative())
        return nullptr;

    ObjNative *nativeObj = args[-1].asNative();
    auto *binding = static_cast<NativeBinding *>(nativeObj->userData);
    if (!binding || !binding->fn)
        return nullptr;

    std::vector<std::string> ownedStrings;
    std::vector<std::vector<uint8_t>> ownedBytes;
    if (argCount > 0)
    {
        ownedStrings.reserve(static_cast<size_t>(argCount));
        ownedBytes.reserve(static_cast<size_t>(argCount));
    }
    std::vector<trypillia_val_t> cArgs(static_cast<size_t>(argCount > 0 ? argCount : 0));

    for (int i = 0; i < argCount; ++i)
    {
        const VMValue &arg = args[i];
        if (arg.isBool())
        {
            cArgs[i] = trypillia_val_bool(arg.asBool() ? 1 : 0);
        }
        else if (arg.isNumber())
        {
            cArgs[i] = trypillia_val_number(arg.asNumber());
        }
        else if (arg.isString())
        {
            ownedStrings.push_back(arg.asString()->flatten());
            cArgs[i] = trypillia_val_string(ownedStrings.back().c_str());
        }
        else if (arg.isList())
        {
            std::vector<uint8_t> tmp;
            if (extractByteList(arg, tmp))
            {
                ownedBytes.push_back(std::move(tmp));
                cArgs[i] = trypillia_val_bytes(ownedBytes.back().data(), ownedBytes.back().size());
            }
            else
            {
                cArgs[i] = trypillia_val_nil();
            }
        }
        else
        {
            cArgs[i] = trypillia_val_nil();
        }
    }

    trypillia_val_t ret = binding->fn(binding->owner, argCount, argCount > 0 ? cArgs.data() : nullptr, binding->userData);
    return cValToVMValue(ret);
}

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
bool embeddedModuleBridge(const std::string &path, const std::string &currentFile, std::string &outSource,
                          std::string &outCanonical, std::string &outError, void *userData)
{
    auto *vm = static_cast<trypillia_vm_t *>(userData);
    if (!vm || !vm->moduleLoaderFn)
    {
        return false;
    }

    char *rawSource = nullptr;
    size_t rawSize = 0;
    char *rawCanonical = nullptr;
    char errBuf[256] = "";
    int rc = vm->moduleLoaderFn(path.c_str(), currentFile.empty() ? nullptr : currentFile.c_str(), &rawSource,
                                &rawSize, &rawCanonical, errBuf, sizeof(errBuf), vm->moduleLoaderUserData);
    if (rc != 0 || !rawSource)
    {
        if (rawSource)
            std::free(rawSource);
        if (rawCanonical)
            std::free(rawCanonical);
        outError = errBuf[0] ? std::string(errBuf) : ("Could not load module '" + path + "'");
        return false;
    }

    size_t len = rawSize > 0 ? rawSize : std::strlen(rawSource);
    outSource.assign(rawSource, len);
    std::free(rawSource);
    if (rawCanonical)
    {
        outCanonical = rawCanonical;
        std::free(rawCanonical);
    }
    return true;
}

class ScopedModuleLoader
{
  public:
    explicit ScopedModuleLoader(trypillia_vm_t *vm)
    {
        prevFn_ = ModuleLoader::getEmbeddedLoader(&prevUserData_);
        if (vm && vm->moduleLoaderFn)
        {
            ModuleLoader::setEmbeddedLoader(&embeddedModuleBridge, vm);
        }
        else
        {
            ModuleLoader::setEmbeddedLoader(nullptr, nullptr);
        }
    }
    ~ScopedModuleLoader()
    {
        ModuleLoader::setEmbeddedLoader(prevFn_, prevUserData_);
    }

  private:
    ModuleLoader::EmbeddedLoaderFn prevFn_ = nullptr;
    void *prevUserData_ = nullptr;
};

ObjFunction *compileSourceUnguarded(trypillia_vm_t *vm, const char *source, const char *filename)
{
    currentVM = &vm->vm;
    vm->lastError.clear();
    ErrorHandling::clearErrors();
    ScopedModuleLoader loaderScope(vm);

    std::string src(source);
    Lexer lexer(src);
    Parser parser(lexer);
    ASTNode *ast = parser.parse();
    if (!ast)
    {
        const auto &errs = ErrorHandling::getErrors();
        vm->lastError = errs.empty() ? "Parse error." : errs.front();
        return nullptr;
    }

    ASTOptimizer::optimize(ast);

    SemanticAnalyzer semanticAnalyzer;
    semanticAnalyzer.currentFilename = filename ? filename : "<embedded>";
    for (const auto &kv : vm->vm.globals)
    {
        semanticAnalyzer.extraGlobals.push_back(kv.first);
    }
    SymbolTable *globals = semanticAnalyzer.analyze(ast);

    if (!ErrorHandling::getErrors().empty())
    {
        vm->lastError = ErrorHandling::getErrors().front();
        delete globals;
        delete ast;
        return nullptr;
    }

    Compiler compiler;
    compiler.currentFilename = semanticAnalyzer.currentFilename;
    ObjFunction *function = compiler.compile(ast, globals);

    delete globals;
    delete ast;

    if (!ErrorHandling::getErrors().empty())
    {
        vm->lastError = ErrorHandling::getErrors().front();
        return nullptr;
    }
    if (!function)
    {
        vm->lastError = "Compilation failed.";
        return nullptr;
    }

    return function;
}

ObjFunction *compileSource(trypillia_vm_t *vm, const char *source, const char *filename)
{
    try
    {
        return compileSourceUnguarded(vm, source, filename);
    }
    catch (const std::bad_alloc &)
    {
        vm->lastError = "Out of memory.";
        return nullptr;
    }
}
#endif // !TRYPILLIA_EMBEDDED_NO_COMPILER

// Runs the VM, turning allocator failures into a regular OUT_OF_MEMORY halt.
InterpretResult interpretGuarded(trypillia_vm_t *vm, ObjFunction *function)
{
    try
    {
        return vm->vm.interpret(function);
    }
    catch (const std::bad_alloc &)
    {
        vm->vm.haltReason = VM::HaltReason::OUT_OF_MEMORY;
        return InterpretResult::INTERPRET_RUNTIME_ERROR;
    }
}
} // namespace

namespace
{
bool stepHookTrampoline(VM *, void *handle)
{
    auto *h = static_cast<trypillia_vm *>(handle);
    return h->stepFn != nullptr && h->stepFn(h, h->stepUserData) != 0;
}

// Best available description of why the last run failed: the recorded panic with its traceback,
// or a halt reason (limits, interrupt, out of memory) when no panic was recorded.
std::string runtimeMessage(const trypillia_vm_t *vm)
{
    if (!vm->vm.lastRuntimeError.empty())
        return vm->vm.lastRuntimeError;
    if (vm->vm.haltReason != VM::HaltReason::NONE)
        return vm->vm.haltMessage();
    return "Runtime error.";
}

// Maps the VM halt reason (if any) onto the public status code.
trypillia_status_t runtimeStatus(const trypillia_vm_t *vm)
{
    switch (vm->vm.haltReason)
    {
    case VM::HaltReason::INTERRUPTED:
        return TRYPILLIA_ERR_INTERRUPTED;
    case VM::HaltReason::INSTRUCTION_LIMIT:
        return TRYPILLIA_ERR_INSTRUCTION_LIMIT;
    case VM::HaltReason::OUT_OF_MEMORY:
        return TRYPILLIA_ERR_OUT_OF_MEMORY;
    case VM::HaltReason::NONE:
    default:
        return TRYPILLIA_ERR_RUNTIME;
    }
}
} // namespace

extern "C" {

trypillia_vm_t *trypillia_vm_create(void)
{
    auto *handle = new trypillia_vm();
    currentVM = &handle->vm;
    return handle;
}

void trypillia_vm_destroy(trypillia_vm_t *vm)
{
    delete vm;
}

void trypillia_set_print_callback(trypillia_vm_t *vm, trypillia_print_fn cb, void *user_data)
{
    if (vm)
        StdLib::Core::setPrintCallback(&vm->vm, cb, user_data);
}

void trypillia_set_net_transport(trypillia_vm_t *vm, const trypillia_net_transport_t *transport)
{
    if (vm)
        StdLib::Net::setTransport(&vm->vm, transport);
}

void trypillia_set_sleep_callback(trypillia_vm_t *vm, trypillia_sleep_fn fn, void *user_data)
{
    if (!vm)
        return;
    vm->vm.sleepCallback = fn;
    vm->vm.sleepUserData = user_data;
}

void trypillia_set_step_hook(trypillia_vm_t *vm, trypillia_step_fn fn, uint32_t interval, void *user_data)
{
    if (!vm)
        return;
    vm->stepFn = fn;
    vm->stepUserData = user_data;
    vm->vm.stepInterval = interval > 0 ? interval : 1024;
    vm->vm.stepCounter = 0;
    vm->vm.stepHook = fn ? stepHookTrampoline : nullptr;
    vm->vm.stepHookData = fn ? vm : nullptr;
}

void trypillia_set_module_loader(trypillia_vm_t *vm, trypillia_module_loader_fn fn, void *user_data)
{
    if (!vm)
        return;
    vm->moduleLoaderFn = fn;
    vm->moduleLoaderUserData = user_data;
}

void trypillia_set_instruction_limit(trypillia_vm_t *vm, uint64_t max_instructions)
{
    if (vm)
        vm->vm.instructionLimit = max_instructions;
}

void trypillia_interrupt(trypillia_vm_t *vm)
{
    if (vm)
        vm->vm.interruptRequested.store(true, std::memory_order_relaxed);
}

void trypillia_set_memory_limit(trypillia_vm_t *vm, size_t max_bytes)
{
    if (vm)
        vm->vm.memoryLimit = max_bytes;
}

size_t trypillia_heap_estimate(const trypillia_vm_t *vm)
{
    return vm ? vm->vm.liveBytes + vm->vm.bytesAllocated : 0;
}

trypillia_status_t trypillia_register_native(trypillia_vm_t *vm, const char *name, int arity, trypillia_native_fn fn,
                                             void *user_data)
{
    if (!vm || !name || !name[0] || !fn)
        return TRYPILLIA_ERR_INVALID_ARG;

    currentVM = &vm->vm;
    auto binding = std::make_unique<NativeBinding>();
    binding->owner = vm;
    binding->fn = fn;
    binding->userData = user_data;

    NativeBinding *rawBinding = binding.get();
    vm->bindings.push_back(std::move(binding));

    vm->vm.globals[name] = new ObjNative(name, arity, nativeTrampoline, rawBinding);
    return TRYPILLIA_OK;
}

trypillia_status_t trypillia_eval(trypillia_vm_t *vm, const char *source, const char *filename)
{
    if (!vm || !source)
        return TRYPILLIA_ERR_INVALID_ARG;

#ifdef TRYPILLIA_EMBEDDED_NO_COMPILER
    (void)filename;
    vm->lastError = "Compiler is disabled in this build (TRYPILLIA_EMBEDDED_NO_COMPILER).";
    return TRYPILLIA_ERR_COMPILE;
#else
    ObjFunction *function = compileSource(vm, source, filename);
    if (!function)
        return TRYPILLIA_ERR_COMPILE;

    currentVM = &vm->vm;
    InterpretResult res = interpretGuarded(vm, function);
    if (res == InterpretResult::INTERPRET_COMPILE_ERROR)
    {
        if (vm->lastError.empty())
            vm->lastError = "Compile error.";
        return TRYPILLIA_ERR_COMPILE;
    }
    if (res == InterpretResult::INTERPRET_RUNTIME_ERROR)
    {
        if (vm->lastError.empty())
            vm->lastError = runtimeMessage(vm);
        return runtimeStatus(vm);
    }

    return TRYPILLIA_OK;
#endif
}

trypillia_status_t trypillia_compile_to_bytecode(trypillia_vm_t *vm, const char *source, const char *filename,
                                                 uint8_t **out_data, size_t *out_size)
{
    if (!vm || !source || !out_data || !out_size)
        return TRYPILLIA_ERR_INVALID_ARG;

    *out_data = nullptr;
    *out_size = 0;

#ifdef TRYPILLIA_EMBEDDED_NO_COMPILER
    (void)filename;
    vm->lastError = "Compiler is disabled in this build (TRYPILLIA_EMBEDDED_NO_COMPILER).";
    return TRYPILLIA_ERR_COMPILE;
#else
    ObjFunction *function = compileSource(vm, source, filename);
    if (!function)
        return TRYPILLIA_ERR_COMPILE;

    std::vector<uint8_t> buffer;
    if (!Serializer::serializeToBuffer(function, buffer) || buffer.empty())
    {
        vm->lastError = "Failed to serialize bytecode.";
        return TRYPILLIA_ERR_BYTECODE;
    }

    uint8_t *raw = static_cast<uint8_t *>(std::malloc(buffer.size()));
    if (!raw)
    {
        vm->lastError = "Out of memory allocating bytecode buffer.";
        return TRYPILLIA_ERR_BYTECODE;
    }
    std::memcpy(raw, buffer.data(), buffer.size());
    *out_data = raw;
    *out_size = buffer.size();
    return TRYPILLIA_OK;
#endif
}

void trypillia_free_bytecode(uint8_t *data)
{
    std::free(data);
}

trypillia_status_t trypillia_exec_bytecode(trypillia_vm_t *vm, const uint8_t *data, size_t size)
{
    if (!vm || !data || size == 0)
        return TRYPILLIA_ERR_INVALID_ARG;

    currentVM = &vm->vm;
    vm->lastError.clear();

    ObjFunction *function = Serializer::deserializeFromBuffer(data, size);
    if (!function)
    {
        vm->lastError = "Invalid or corrupt bytecode buffer.";
        return TRYPILLIA_ERR_BYTECODE;
    }

    InterpretResult res = interpretGuarded(vm, function);
    if (res == InterpretResult::INTERPRET_RUNTIME_ERROR)
    {
        vm->lastError = runtimeMessage(vm);
        return runtimeStatus(vm);
    }

    return TRYPILLIA_OK;
}

trypillia_status_t trypillia_call(trypillia_vm_t *vm, const char *name, int argc, const trypillia_val_t *args,
                                  trypillia_val_t *out_result)
{
    if (!vm || !name || !name[0] || argc < 0 || (argc > 0 && !args))
        return TRYPILLIA_ERR_INVALID_ARG;

    if (out_result)
        *out_result = trypillia_val_nil();

    currentVM = &vm->vm;
    vm->lastError.clear();

    auto it = vm->vm.globals.find(name);
    if (it == vm->vm.globals.end())
    {
        vm->lastError = std::string("Global '") + name + "' not found.";
        return TRYPILLIA_ERR_NOT_FOUND;
    }

    VMValue callee = it->second;
    if (callee.isClosure())
    {
        auto *closure = callee.asClosure();
        auto *function = closure->function;
        if (!function || !function->chunk)
        {
            vm->lastError = std::string("Global '") + name + "' is not a bytecode function.";
            return TRYPILLIA_ERR_RUNTIME;
        }
        if (function->arity != -1 && (argc < function->arity || argc > function->maxArity))
        {
            std::string expected = function->arity == function->maxArity
                                       ? std::to_string(function->arity)
                                       : std::to_string(function->arity) + "-" + std::to_string(function->maxArity);
            vm->lastError = "Expected " + expected + " arguments but got " + std::to_string(argc) + ".";
            return TRYPILLIA_ERR_RUNTIME;
        }

        const int initialFrameCount = static_cast<int>(vm->vm.frames.size());
        if (initialFrameCount >= 256)
        {
            vm->lastError = "Stack overflow.";
            return TRYPILLIA_ERR_RUNTIME;
        }
        if (initialFrameCount == 0)
        {
            vm->vm.resetStack();
            vm->vm.openUpvalues = nullptr;
            vm->vm.resetExecutionState();
        }
        VMValue *savedStackTop = vm->vm.stackTop;

        try
        {
            vm->vm.push(callee);
            for (int i = 0; i < argc; ++i)
                vm->vm.push(cValToVMValue(args[i]));
            int paddedArgc = argc;
            while (function->maxArity != -1 && paddedArgc < function->maxArity)
            {
                vm->vm.push(VMValue(nullptr));
                paddedArgc++;
            }

            CallFrame frame;
            frame.closure = closure;
            frame.ip = function->chunk->code.data();
            frame.stackStart = static_cast<int>((vm->vm.stackTop - vm->vm.stack) - paddedArgc - 1);
            vm->vm.frames.push_back(frame);

            InterpretResult res = vm->vm.run(initialFrameCount);
            if (res != InterpretResult::INTERPRET_OK)
            {
                vm->vm.closeUpvalues(savedStackTop);
                vm->vm.frames.resize(static_cast<size_t>(initialFrameCount));
                vm->vm.stackTop = savedStackTop;
                vm->lastError = runtimeMessage(vm);
                return runtimeStatus(vm);
            }

            VMValue ret = vm->vm.pop();
            if (initialFrameCount == 0)
                vm->vm.drainMicrotasks();
            if (out_result)
                *out_result = vmValueToCVal(vm, ret);
            return TRYPILLIA_OK;
        }
        catch (const VMStackOverflowException &)
        {
            vm->vm.closeUpvalues(savedStackTop);
            vm->vm.frames.resize(static_cast<size_t>(initialFrameCount));
            vm->vm.stackTop = savedStackTop;
            vm->lastError = "Panic: Stack overflow.";
            return TRYPILLIA_ERR_RUNTIME;
        }
        catch (const std::bad_alloc &)
        {
            vm->vm.closeUpvalues(savedStackTop);
            vm->vm.frames.resize(static_cast<size_t>(initialFrameCount));
            vm->vm.stackTop = savedStackTop;
            vm->vm.haltReason = VM::HaltReason::OUT_OF_MEMORY;
            vm->lastError = "Out of memory.";
            return TRYPILLIA_ERR_OUT_OF_MEMORY;
        }
    }
    if (callee.isNative())
    {
        auto *native = callee.asNative();
        if (native->arity != -1 && argc != native->arity)
        {
            vm->lastError = "Expected " + std::to_string(native->arity) + " arguments but got " +
                            std::to_string(argc) + ".";
            return TRYPILLIA_ERR_RUNTIME;
        }

        VMValue *savedStackTop = vm->vm.stackTop;
        try
        {
            vm->vm.push(callee);
            for (int i = 0; i < argc; ++i)
                vm->vm.push(cValToVMValue(args[i]));
            VMValue ret = native->function(argc, vm->vm.stackTop - argc);
            vm->vm.stackTop = savedStackTop;
            if (out_result)
                *out_result = vmValueToCVal(vm, ret);
            return TRYPILLIA_OK;
        }
        catch (const VMStackOverflowException &)
        {
            vm->vm.stackTop = savedStackTop;
            vm->lastError = "Panic: Stack overflow.";
            return TRYPILLIA_ERR_RUNTIME;
        }
        catch (const std::bad_alloc &)
        {
            vm->vm.stackTop = savedStackTop;
            vm->vm.haltReason = VM::HaltReason::OUT_OF_MEMORY;
            vm->lastError = "Out of memory.";
            return TRYPILLIA_ERR_OUT_OF_MEMORY;
        }
    }

    vm->lastError = std::string("Global '") + name + "' is not callable.";
    return TRYPILLIA_ERR_RUNTIME;
}

trypillia_status_t trypillia_get_global(trypillia_vm_t *vm, const char *name, trypillia_val_t *out_value)
{
    if (!vm || !name || !name[0] || !out_value)
        return TRYPILLIA_ERR_INVALID_ARG;

    currentVM = &vm->vm;
    vm->lastError.clear();

    auto it = vm->vm.globals.find(name);
    if (it == vm->vm.globals.end())
    {
        *out_value = trypillia_val_nil();
        vm->lastError = std::string("Global '") + name + "' not found.";
        return TRYPILLIA_ERR_NOT_FOUND;
    }

    try
    {
        *out_value = vmValueToCVal(vm, it->second);
    }
    catch (const std::bad_alloc &)
    {
        *out_value = trypillia_val_nil();
        vm->lastError = "Out of memory.";
        return TRYPILLIA_ERR_OUT_OF_MEMORY;
    }
    return TRYPILLIA_OK;
}

trypillia_status_t trypillia_set_global(trypillia_vm_t *vm, const char *name, trypillia_val_t value)
{
    if (!vm || !name || !name[0])
        return TRYPILLIA_ERR_INVALID_ARG;

    currentVM = &vm->vm;
    vm->lastError.clear();
    try
    {
        vm->vm.globals[name] = cValToVMValue(value);
    }
    catch (const std::bad_alloc &)
    {
        vm->lastError = "Out of memory.";
        return TRYPILLIA_ERR_OUT_OF_MEMORY;
    }
    return TRYPILLIA_OK;
}

const char *trypillia_last_error(const trypillia_vm_t *vm)
{
    if (!vm)
        return "";
    return vm->lastError.c_str();
}

void trypillia_gc_collect(trypillia_vm_t *vm)
{
    if (!vm)
        return;
    currentVM = &vm->vm;
    GC::collect(&vm->vm);
}

size_t trypillia_bytes_allocated(const trypillia_vm_t *vm)
{
    if (!vm)
        return 0;
    return vm->vm.bytesAllocated;
}

} // extern "C"
