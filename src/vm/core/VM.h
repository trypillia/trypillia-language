#ifndef TRYPILLIA_VM_H
#define TRYPILLIA_VM_H

#include <cstdint>
#ifdef TRYPILLIA_EMBEDDED
#include <atomic>
#include "trypillia_embedded.h"
#else
#include <csetjmp>
#include <csignal>
#endif
#include <string>
#include <unordered_map>
#include <vector>

#include "../compiler/Chunk.h"
#include "../jit/JITCompiler.h"

enum class InterpretResult
{
    INTERPRET_OK,
    INTERPRET_COMPILE_ERROR,
    INTERPRET_RUNTIME_ERROR
};

struct CallFrame
{
    ObjClosure *closure;
    uint8_t *ip;
    int stackStart;
};

#ifndef STACK_MAX
#ifdef TRYPILLIA_EMBEDDED
#define STACK_MAX 1024
#else
#define STACK_MAX 8192
#endif
#endif
static constexpr size_t STACK_BYTES = STACK_MAX * sizeof(VMValue);
static constexpr size_t GUARD_SIZE = 4096;

class VM;
#ifdef TRYPILLIA_EMBEDDED
extern VM *currentVM;
#else
extern thread_local VM *currentVM;
#endif

class VM
{
  public:
    std::vector<CallFrame> frames;
    Obj *objects = nullptr;
    size_t bytesAllocated = 0;
#ifdef TRYPILLIA_EMBEDDED
    size_t nextGC = 64 * 1024;
#else
    size_t nextGC = 1024 * 1024;
#endif
    VMValue *stack;
    VMValue *stackTop;
    bool stackIsMMap = false;
    std::unordered_map<std::string, VMValue> globals;
    ObjUpvalue *openUpvalues;

    void resetStack();
    void push(VMValue value);
    VMValue pop();
    VMValue peek(int distance);

    InterpretResult runtimeError(const std::string &message);
    std::string buildTraceback() const;
    InterpretResult run(int targetFrameDepth = 0);

    bool executeCall(uint8_t argCount);
    bool executePropertyGet(const std::string &name);
    bool executeIndexGet();

  public:
    ObjUpvalue *captureUpvalue(VMValue *local);
    void closeUpvalues(VMValue *last);

    void defineNative(const std::string &name, int arity, NativeFn function);
    VMValue callClosure(VMValue closureVal, int argCount, VMValue *args);

    VM();
    ~VM();

    ObjClosure *jitClosure = nullptr;
    JITCompiler jit;
    std::unordered_map<void *, JitFunc> compiledFuncs;
    bool jitDeoptNeeded = false;
    VMValue (*aotCallClosureFn)(VM *vm, ObjClosure *closure, int argCount, VMValue *args) = nullptr;

    bool suppressRuntimeErrors = false;
    bool collectCoverage = false;
    // Set while ~VM releases the heap, so native objects know they are being torn down
    // together with the whole VM rather than collected by the GC.
    bool tearingDown = false;
#ifndef TRYPILLIA_EMBEDDED
    jmp_buf assertJmpBuf;
    bool assertJumpEnabled = false;
    jmp_buf catchJmpBuf;
    bool catchJumpEnabled = false;
#endif

    struct PromiseMicrotask
    {
        ObjPromise *targetPromise;
        VMValue onFulfilled;
        VMValue onRejected;
        VMValue inputValue;
    };
    std::vector<VMValue> microtaskQueue;
    std::vector<PromiseMicrotask> promiseMicrotasks;
    void drainMicrotasks();

    VMValue instantiateClass(VMValue classVal, int argCount, VMValue *args);

    InterpretResult interpret(ObjFunction *function);

    void resetCoverage();

#ifdef TRYPILLIA_EMBEDDED
    // Execution budget (embedded only). The interpreter loop calls checkExecutionBudget() every
    // `stepInterval` instructions so that runaway scripts can be stopped before they trip a
    // hardware watchdog or block the host application.
    enum class HaltReason
    {
        NONE,
        INTERRUPTED,
        INSTRUCTION_LIMIT,
        OUT_OF_MEMORY
    };
    using StepHook = bool (*)(VM *vm, void *userData); // return true to abort execution

    std::atomic<bool> interruptRequested{false};
    HaltReason haltReason = HaltReason::NONE;
    uint64_t instructionLimit = 0; // 0 = unlimited; counted in stepInterval granularity
    uint64_t instructionCount = 0;
    uint32_t stepInterval = 1024;
    uint32_t stepCounter = 0;
    StepHook stepHook = nullptr;
    void *stepHookData = nullptr;

    bool checkExecutionBudget();
    const char *haltMessage() const;
    void resetExecutionState();

    // Heap budget (embedded only). `liveBytes` is the estimated size of the objects that survived
    // the last collection; `bytesAllocated` counts what was allocated since. When their sum exceeds
    // `memoryLimit` a collection is forced, and if that does not help the script is halted.
    size_t memoryLimit = 0; // 0 = unlimited
    size_t liveBytes = 0;
    bool enforceMemoryLimit();

    // Text of the first runtime error of the current run ("Panic: ..." plus traceback). The
    // embedded VM keeps it here instead of writing to stderr so hosts can surface it.
    std::string lastRuntimeError;

    trypillia_net_transport_t netTransport = {};
    bool hasNetTransport = false;

    trypillia_sleep_fn sleepCallback = nullptr;
    void *sleepUserData = nullptr;
#endif

    using PrintCallback = void (*)(const char *text, void *userData);
    PrintCallback printCallback = nullptr;
    void *printUserData = nullptr;
};

#ifdef TRYPILLIA_EMBEDDED
struct VMStackOverflowException
{
};
#endif

#endif // TRYPILLIA_VM_H
