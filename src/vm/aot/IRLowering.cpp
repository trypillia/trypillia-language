#include "IRLowering.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../compiler/OpCode.h"

namespace trypillia::aot
{

// =============================================================
// Phase-1 AOT IR Lowering
//
// Faithfully reproduces the analysis & instruction-emission pass
// inside JITCompiler::compileMathFunction (src/vm/jit/JITCompiler.cpp),
// but emits a typed IR instead of calling sljit directly. The
// computed call graph, type stack, and base-case fast path are
// byte-for-byte equivalent to the JIT's behavior — this is by
// design, so AOT and JIT can be cross-validated by differential
// testing in the future.
//
// One structural difference from the JIT: this pass uses *labels*
// for control flow rather than the JIT's two-pass byte-offset
// resolution. The IR's bindLabel/labelTargetInstr let the X64
// backend do its own offset computation in a second pass.
// =============================================================

enum class InferredType
{
    UNKNOWN,
    NUMBER,
    BOOL,
    STRING,
    NIL,
    OBJECT,
    CLOSURE
};

// Scan the bytecode once to find maxLocal and to detect a
// fib-like base case (first instruction is `if (n < 2)`).
static bool detectBaseCase(ObjFunction *function, double &outThreshold)
{
    auto *c = function->chunk;
    if (c->code.size() < 5)
        return false;
    if (c->code[0] != static_cast<uint8_t>(OpCode::OP_GET_LOCAL))
        return false;
    if (c->code[1] != 0)
        return false;
    if (c->code[2] != static_cast<uint8_t>(OpCode::OP_CONSTANT))
        return false;
    uint8_t idx = c->code[3];
    if (!c->constants[idx].isNumber())
        return false;
    if (c->code[4] != static_cast<uint8_t>(OpCode::OP_LESS))
        return false;
    outThreshold = c->constants[idx].asNumber();
    return true;
}

// Static information for each IRInstr that follows. We collect
// this in pre-pass over Chunk so the linearization pass can
// look up "what's the type of the value at this stack depth at
// this program point".
struct StackInfo
{
    std::vector<InferredType> stack;
};

static std::string sanitizeName(const std::string &n)
{
    std::string r;
    for (char c : n)
    {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')
            r += c;
        else
            r += '_';
    }
    if (!r.empty() && (r[0] >= '0' && r[0] <= '9'))
        r = "_" + r;
    if (r.empty())
        r = "fn";
    return r;
}

static size_t instructionSize(const Chunk *c, size_t i)
{
    uint8_t op = c->code[i];
    switch (static_cast<OpCode>(op))
    {
    case OpCode::OP_FIELD_MODIFIER:
        return 4;
    case OpCode::OP_CONSTANT_WIDE:
    case OpCode::OP_JUMP:
    case OpCode::OP_JUMP_IF_FALSE:
    case OpCode::OP_LOOP:
    case OpCode::OP_GET_GLOBAL:
    case OpCode::OP_DEFINE_GLOBAL:
    case OpCode::OP_SET_GLOBAL:
    case OpCode::OP_CLASS:
    case OpCode::OP_ABSTRACT_CLASS:
    case OpCode::OP_GET_SUPER:
    case OpCode::OP_PROPERTY_GET:
    case OpCode::OP_PROPERTY_SET:
    case OpCode::OP_METHOD:
    case OpCode::OP_ABSTRACT_METHOD:
    case OpCode::OP_STATIC_METHOD:
        return 3;
    case OpCode::OP_CONSTANT:
    case OpCode::OP_GET_LOCAL:
    case OpCode::OP_SET_LOCAL:
    case OpCode::OP_GET_UPVALUE:
    case OpCode::OP_SET_UPVALUE:
    case OpCode::OP_CALL:
    case OpCode::OP_BUILD_LIST:
    case OpCode::OP_BUILD_MAP:
        return 2;
    case OpCode::OP_CLOSURE: {
        if (i + 2 >= c->code.size())
            return 1;
        uint16_t idx = (static_cast<uint16_t>(c->code[i + 1]) << 8) | c->code[i + 2];
        if (idx >= c->constants.size() || !c->constants[idx].isFunction() || !c->constants[idx].asFunction())
            return 3;
        return 3 + 2 * static_cast<size_t>(c->constants[idx].asFunction()->upvalueCount);
    }
    default:
        return 1;
    }
}

bool IRLowering::collectReachableFunctions(ObjFunction *root, std::vector<ObjFunction *> &outFuncs,
                                           std::unordered_map<ObjFunction *, std::string> &outSymbols,
                                           std::string &outError)
{
    if (!root || !root->chunk)
    {
        outError = "null root function or chunk";
        return false;
    }

    auto makeSymbol = [](ObjFunction *fn, int id) {
        std::string base = (fn->enclosingClassName.empty() ? std::string("") : fn->enclosingClassName + "_") + fn->name;
        if (id == 0)
        {
            std::string sym = std::string("trypillia_aot_") + sanitizeName(base);
            return sym.empty() ? std::string("trypillia_aot_main") : sym;
        }
        return std::string("trypillia_aot_fn_") + std::to_string(id) + "_" + sanitizeName(base);
    };

    outFuncs.clear();
    outSymbols.clear();
    int nextId = 0;
    outSymbols[root] = makeSymbol(root, nextId++);
    outFuncs.push_back(root);

    for (size_t idx = 0; idx < outFuncs.size(); ++idx)
    {
        ObjFunction *fn = outFuncs[idx];
        const Chunk *c = fn->chunk;
        if (!c)
        {
            outError = "null chunk in function '" + fn->name + "'";
            return false;
        }
        for (size_t i = 0; i < c->code.size();)
        {
            uint8_t op = c->code[i];
            if (op == static_cast<uint8_t>(OpCode::OP_CLOSURE))
            {
                if (i + 2 >= c->code.size())
                {
                    outError = "truncated OP_CLOSURE bytecode";
                    return false;
                }
                uint16_t constIdx = (static_cast<uint16_t>(c->code[i + 1]) << 8) | c->code[i + 2];
                if (constIdx >= c->constants.size() || !c->constants[constIdx].isFunction() ||
                    !c->constants[constIdx].asFunction())
                {
                    outError = "invalid function constant at OP_CLOSURE";
                    return false;
                }
                ObjFunction *child = c->constants[constIdx].asFunction();
                if (!outSymbols.count(child))
                {
                    outSymbols[child] = makeSymbol(child, nextId++);
                    outFuncs.push_back(child);
                }
            }
            i += instructionSize(c, i);
        }
    }
    return true;
}

bool IRLowering::buildFreestandingInfo(ObjFunction *root,
                                        const std::unordered_map<ObjFunction *, std::string> &funcSymbols,
                                        FreestandingInfo &out, std::string &outError)
{
    out.fnByGlobal.clear();
    const Chunk *c = root->chunk;
    for (size_t i = 0; i < c->code.size();)
    {
        size_t sz = instructionSize(c, i);
        if (c->code[i] == static_cast<uint8_t>(OpCode::OP_CLOSURE) && i + sz < c->code.size() &&
            c->code[i + sz] == static_cast<uint8_t>(OpCode::OP_DEFINE_GLOBAL))
        {
            uint16_t fidx = (static_cast<uint16_t>(c->code[i + 1]) << 8) | c->code[i + 2];
            ObjFunction *child = c->constants[fidx].asFunction();
            size_t d = i + sz;
            uint16_t nidx = (static_cast<uint16_t>(c->code[d + 1]) << 8) | c->code[d + 2];
            std::string name = c->constants[nidx].asString()->flatten();
            if (child->upvalueCount != 0)
            {
                outError = "function '" + name + "' captures variables; closures are not supported in --freestanding";
                return false;
            }
            auto symIt = funcSymbols.find(child);
            if (symIt == funcSymbols.end())
            {
                outError = "internal error: no symbol for function '" + name + "'";
                return false;
            }
            if (findIntrinsic(name.c_str()))
            {
                outError = "function '" + name + "' clashes with a built-in freestanding intrinsic";
                return false;
            }
            FreestandingInfo::Fn fn;
            fn.symbol = symIt->second;
            fn.arity = child->arity;
            fn.maxArity = child->maxArity;
            out.fnByGlobal[name] = fn;
        }
        i += sz;
    }
    return true;
}

bool IRLowering::lower(ObjFunction *function, IRFunction &out, std::string &outError,
                       const std::unordered_map<ObjFunction *, std::string> *funcSymbols,
                       const std::string &overrideSymbol, const FreestandingInfo *fs)
{
    if (!function || !function->chunk)
    {
        outError = "null function or chunk";
        return false;
    }
    auto *c = function->chunk;

    if (!overrideSymbol.empty())
    {
        out.name = overrideSymbol;
    }
    else
    {
        out.name = std::string("trypillia_aot_") +
                   sanitizeName((function->enclosingClassName.empty() ? std::string("") : function->enclosingClassName + "_") +
                                function->name);
        if (out.name.empty())
        {
            out.name = "trypillia_aot_main";
        }
    }
    out.arity = function->arity;
    out.maxArity = function->maxArity;

    // ---- 1. Pre-pass: maxLocal + capturedLocals ----
    int maxLocal = 0;
    std::set<int> capturedLocals;
    for (size_t i = 0; i < c->code.size();)
    {
        uint8_t op = c->code[i];
        if (op == static_cast<uint8_t>(OpCode::OP_GET_LOCAL) || op == static_cast<uint8_t>(OpCode::OP_SET_LOCAL))
        {
            int slot = c->code[i + 1];
            if (slot > maxLocal)
                maxLocal = slot;
        }
        else if (op == static_cast<uint8_t>(OpCode::OP_CLOSURE))
        {
            uint16_t idx = (static_cast<uint16_t>(c->code[i + 1]) << 8) | c->code[i + 2];
            VMValue fv = c->constants[idx];
            int upvalueCount = fv.asFunction()->upvalueCount;
            const uint8_t *upvalueBytes = &c->code[i + 3];
            for (int j = 0; j < upvalueCount; j++)
            {
                if (upvalueBytes[j * 2])
                {
                    capturedLocals.insert(upvalueBytes[j * 2 + 1]);
                }
            }
        }
        i += instructionSize(c, i);
    }
    if (maxLocal + 1 > 256)
    {
        outError = "too many locals";
        return false;
    }
    out.frameSlots = std::max(maxLocal, function->maxArity) + 1;
    if (!capturedLocals.empty())
        out.frameSlots = std::max(out.frameSlots, *capturedLocals.rbegin() + 1);

    out.maxLocal = maxLocal;

    // ---- 2. Detect fib-like base case ----
    double baseCaseThreshold = 0;
    // Phase 1 compiles only the top-level script (user functions are rejected),
    // so the recursive base-case fast path can never legitimately apply; keeping
    // it enabled could turn an ordinary one-argument native call into garbage.
    (void)detectBaseCase;
    bool hasBaseCase = false;

    // ---- 3. Type tracking & linearization ----
    // Same logic as JITCompiler::compileMathFunction's main loop.
    std::vector<InferredType> typeStack(256, InferredType::UNKNOWN);
    std::vector<InferredType> localTypes(256, InferredType::UNKNOWN);
    for (int i = 0; i <= function->maxArity; i++)
        localTypes[i] = InferredType::NUMBER;

    // --freestanding: compile-time knowledge about what a stack slot holds when it is
    // used as the callee of an OP_CALL (a known top-level fn, an intrinsic, or a
    // function declaration that is about to be bound to its global name).
    struct CalleeInfo
    {
        enum Kind
        {
            None,
            Native,
            Intr,
            FnDecl
        } kind = None;
        std::string symbol;
        const IntrinsicInfo *intr = nullptr;
        int arity = 0;
        int maxArity = 0;
        std::string name;
    };
    std::vector<CalleeInfo> callee(256);
    auto fsFail = [&](const std::string &msg) {
        outError = "--freestanding: " + msg + " (in function '" + function->name + "')";
        return false;
    };

    int sp = function->maxArity >= 0 ? function->maxArity + 1 : 1;
    // Map bytecode index -> "expected sp at this program point"
    // (used at join points of jumps).
    std::map<size_t, int> expectedSp;
    std::map<size_t, std::vector<InferredType>> expectedStackTypes;
    // bytecode offset -> index of the first IR instruction emitted for it
    std::map<size_t, size_t> bcToIr;
    // forward jumps: bytecode target offset -> labels to bind on arrival
    std::map<size_t, std::vector<int>> pendingLabels;

    // Helper to push an instruction and record its source offset.
    auto emit = [&](IROp op, int dst, int src1, int src2, size_t bcoff) {
        IRInstr ins;
        ins.op = op;
        ins.dst = dst;
        ins.src1 = src1;
        ins.src2 = src2;
        ins.sourceBytecodeOffset = bcoff;
        out.code.push_back(ins);
        return static_cast<int>(out.code.size()) - 1;
    };

    bool reachable = true;

    for (size_t i = 0; i < c->code.size(); ++i)
    {
        // Join-point: if a reachable jump targets this offset, control flow
        // resumes here with the stack depth recorded at the jump site.
        if (expectedSp.count(i))
        {
            sp = expectedSp[i];
            typeStack = expectedStackTypes[i];
            reachable = true;
            for (auto &ci : callee)
                ci = CalleeInfo{};
        }

        // Skip dead bytecode emitted after an unconditional return/jump/loop
        // (for example the compiler's else-skip jump right after `if (c) return x;`),
        // so unreachable instructions cannot pollute expectedSp or underflow sp.
        if (!reachable)
        {
            i += instructionSize(c, i) - 1;
            continue;
        }

        // Remember where this bytecode offset lands in the IR stream so a
        // later backward jump (OP_LOOP) can bind to it, and bind every
        // forward jump that was waiting for this offset.
        bcToIr[i] = out.code.size();
        {
            auto pending = pendingLabels.find(i);
            if (pending != pendingLabels.end())
            {
                for (int lid : pending->second)
                    out.bindLabel(lid, out.code.size());
                pendingLabels.erase(pending);
            }
        }

        const size_t irBefore = out.code.size();
        uint8_t op = c->code[i];
        switch (op)
        {
        case static_cast<uint8_t>(OpCode::OP_NOP):
            break;

        case static_cast<uint8_t>(OpCode::OP_POP):
            if (sp == 0)
            {
                outError = "stack underflow at OP_POP";
                return false;
            }
            sp--;
            break;

        case static_cast<uint8_t>(OpCode::OP_GET_LOCAL): {
            uint8_t slot = c->code[++i];
            if (sp >= 256)
            {
                outError = "stack overflow at OP_GET_LOCAL";
                return false;
            }
            // Push a copy of the local (slot) onto the virtual stack (sp).
            if (slot != sp)
                emit(IROp::Move, sp, slot, -1, i);
            typeStack[sp] = localTypes[slot];
            sp++;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_SET_LOCAL): {
            uint8_t slot = c->code[++i];
            if (sp == 0)
            {
                outError = "stack underflow at OP_SET_LOCAL";
                return false;
            }
            emit(IROp::StoreLocal, slot, sp - 1, -1, i);
            localTypes[slot] = typeStack[sp - 1];
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_GET_GLOBAL): {
            uint16_t constantIdx = (static_cast<uint16_t>(c->code[i + 1]) << 8) | c->code[i + 2];
            i += 2;
            VMValue constant = c->constants[constantIdx];
            if (sp >= 256)
            {
                outError = "stack overflow at OP_GET_GLOBAL";
                return false;
            }
            const std::string &name = constant.asString()->flatten();
            if (fs)
            {
                CalleeInfo ci;
                if (const IntrinsicInfo *ii = findIntrinsic(name.c_str()))
                {
                    ci.kind = CalleeInfo::Intr;
                    ci.intr = ii;
                }
                else if (auto fit = fs->fnByGlobal.find(name); fit != fs->fnByGlobal.end())
                {
                    ci.kind = CalleeInfo::Native;
                    ci.symbol = fit->second.symbol;
                    ci.arity = fit->second.arity;
                    ci.maxArity = fit->second.maxArity;
                    ci.name = name;
                }
                else
                {
                    return fsFail("'" + name + "' is not available (only top-level fn declarations and "
                                               "intrinsics can be referenced; globals and runtime builtins "
                                               "need the Trypillia runtime)");
                }
                callee[sp] = ci;
                typeStack[sp] = InferredType::UNKNOWN;
                sp++;
                break;
            }
            int strIdx = out.addStringConstant(name);
            IRInstr ins;
            ins.op = IROp::CallRuntime;
            ins.dst = sp;
            ins.symbol = "aot_get_global_helper";
            ins.strArg = name;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            typeStack[sp] = InferredType::UNKNOWN;
            sp++;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_CONSTANT): {
            uint8_t idx = c->code[++i];
            VMValue val = c->constants[idx];
            if (sp >= 256)
            {
                outError = "stack overflow at OP_CONSTANT";
                return false;
            }
            if (val.isString())
            {
                IRInstr ins;
                ins.op = IROp::ConstStr;
                ins.dst = sp;
                ins.strArg = val.asString()->flatten();
                ins.sourceBytecodeOffset = i;
                out.code.push_back(ins);
                typeStack[sp] = InferredType::STRING;
                sp++;
                break;
            }
            if (val.isObj())
            {
                // Non-string object constants (e.g. raw ObjFunction pointers) live on
                // the compiler-process heap and cannot be embedded directly.
                outError = "unsupported object constant at OP_CONSTANT";
                return false;
            }
            double raw = 0.0;
            std::memcpy(&raw, &val, sizeof(double));
            IRInstr ins;
            ins.op = IROp::ConstNum;
            ins.dst = sp;
            ins.immD = raw;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            if (val.isNumber())
                typeStack[sp] = InferredType::NUMBER;
            else if (val.isBool())
                typeStack[sp] = InferredType::BOOL;
            else if (val.isNil())
                typeStack[sp] = InferredType::NIL;
            else if (val.isString())
                typeStack[sp] = InferredType::UNKNOWN;
            else
                typeStack[sp] = InferredType::UNKNOWN;
            sp++;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_CONSTANT_WIDE): {
            uint16_t idx = static_cast<uint16_t>((c->code[i + 1] << 8) | c->code[i + 2]);
            i += 2;
            VMValue val = c->constants[idx];
            if (sp >= 256)
            {
                outError = "stack overflow at OP_CONSTANT_WIDE";
                return false;
            }
            if (val.isString())
            {
                IRInstr ins;
                ins.op = IROp::ConstStr;
                ins.dst = sp;
                ins.strArg = val.asString()->flatten();
                ins.sourceBytecodeOffset = i;
                out.code.push_back(ins);
                typeStack[sp] = InferredType::STRING;
                sp++;
                break;
            }
            if (val.isObj())
            {
                outError = "unsupported object constant at OP_CONSTANT_WIDE";
                return false;
            }
            double raw;
            std::memcpy(&raw, &val, sizeof(double));
            IRInstr ins;
            ins.op = IROp::ConstNum;
            ins.dst = sp;
            ins.immD = raw;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            if (val.isNumber())
                typeStack[sp] = InferredType::NUMBER;
            else if (val.isBool())
                typeStack[sp] = InferredType::BOOL;
            else if (val.isNil())
                typeStack[sp] = InferredType::NIL;
            else
                typeStack[sp] = InferredType::UNKNOWN;
            sp++;
            break;
        }

        case static_cast<uint8_t>(OpCode::OP_ADD): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_ADD";
                return false;
            }
            emit(IROp::Add, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::NUMBER;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_SUBTRACT): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_SUBTRACT";
                return false;
            }
            emit(IROp::Sub, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::NUMBER;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_MULTIPLY): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_MULTIPLY";
                return false;
            }
            emit(IROp::Mul, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::NUMBER;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_DIVIDE): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_DIVIDE";
                return false;
            }
            emit(IROp::Div, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::NUMBER;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_MOD): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_MOD";
                return false;
            }
            emit(IROp::Mod, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::NUMBER;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_NEGATE): {
            if (sp < 1)
            {
                outError = "stack underflow at OP_NEGATE";
                return false;
            }
            emit(IROp::Neg, sp - 1, sp - 1, -1, i);
            typeStack[sp - 1] = InferredType::NUMBER;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_NOT): {
            if (sp < 1)
            {
                outError = "stack underflow at OP_NOT";
                return false;
            }
            emit(IROp::Not, sp - 1, sp - 1, -1, i);
            typeStack[sp - 1] = InferredType::BOOL;
            break;
        }

        case static_cast<uint8_t>(OpCode::OP_BIT_AND): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_BIT_AND";
                return false;
            }
            emit(IROp::And, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::NUMBER;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_BIT_OR): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_BIT_OR";
                return false;
            }
            emit(IROp::Or, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::NUMBER;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_BIT_XOR): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_BIT_XOR";
                return false;
            }
            emit(IROp::Xor, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::NUMBER;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_BIT_NOT): {
            if (sp < 1)
            {
                outError = "stack underflow at OP_BIT_NOT";
                return false;
            }
            emit(IROp::BitNot, sp - 1, sp - 1, -1, i);
            typeStack[sp - 1] = InferredType::NUMBER;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_BIT_SHIFT_LEFT): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_BIT_SHIFT_LEFT";
                return false;
            }
            emit(IROp::Shl, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::NUMBER;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_BIT_SHIFT_RIGHT): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_BIT_SHIFT_RIGHT";
                return false;
            }
            emit(IROp::Shr, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::NUMBER;
            sp--;
            break;
        }

        case static_cast<uint8_t>(OpCode::OP_EQUAL): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_EQUAL";
                return false;
            }
            emit(IROp::CmpEq, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::BOOL;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_NOT_EQUAL): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_NOT_EQUAL";
                return false;
            }
            emit(IROp::CmpNe, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::BOOL;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_GREATER): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_GREATER";
                return false;
            }
            emit(IROp::CmpGt, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::BOOL;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_GREATER_EQUAL): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_GREATER_EQUAL";
                return false;
            }
            emit(IROp::CmpGe, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::BOOL;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_LESS): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_LESS";
                return false;
            }
            emit(IROp::CmpLt, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::BOOL;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_LESS_EQUAL): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_LESS_EQUAL";
                return false;
            }
            emit(IROp::CmpLe, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::BOOL;
            sp--;
            break;
        }

        case static_cast<uint8_t>(OpCode::OP_NIL):
        case static_cast<uint8_t>(OpCode::OP_TRUE):
        case static_cast<uint8_t>(OpCode::OP_FALSE):
        case static_cast<uint8_t>(OpCode::OP_DUP): {
            // OP_NIL emits a 0.0 (the JIT's flushTos sp emitLoadConst 0.0);
            // OP_TRUE emits 1.0; OP_FALSE emits 0.0; OP_DUP copies.
            if (sp >= 256)
            {
                outError = "stack overflow at OP_NIL/TRUE/FALSE/DUP";
                return false;
            }
            // Slots hold raw NaN-boxed VMValue bits, so booleans and nil
            // must be the VM's own encodings (not 1.0 / 0.0): they are
            // handed to runtime helpers (print, globals) as-is.
            uint64_t boxed = QNAN | TAG_NIL;
            if (op == static_cast<uint8_t>(OpCode::OP_TRUE))
                boxed = QNAN | TAG_TRUE;
            else if (op == static_cast<uint8_t>(OpCode::OP_FALSE))
                boxed = QNAN | TAG_FALSE;
            double v;
            std::memcpy(&v, &boxed, sizeof(double));
            if (op == static_cast<uint8_t>(OpCode::OP_DUP))
            {
                // src = sp-1, dst = sp
                IRInstr ins;
                ins.op = IROp::Move;
                ins.dst = sp;
                ins.src1 = sp - 1;
                ins.sourceBytecodeOffset = i;
                out.code.push_back(ins);
                typeStack[sp] = typeStack[sp - 1];
                sp++;
                break;
            }
            IRInstr ins;
            ins.op = IROp::ConstNum;
            ins.dst = sp;
            ins.immD = v;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            typeStack[sp] = (op == static_cast<uint8_t>(OpCode::OP_TRUE) || op == static_cast<uint8_t>(OpCode::OP_FALSE)) ? InferredType::BOOL : InferredType::NIL;
            sp++;
            break;
        }

        case static_cast<uint8_t>(OpCode::OP_DEFINE_GLOBAL): {
            uint16_t constantIdx = (static_cast<uint16_t>(c->code[i + 1]) << 8) | c->code[i + 2];
            i += 2;
            VMValue constant = c->constants[constantIdx];
            const std::string &name = constant.asString()->flatten();
            if (fs)
            {
                if (sp == 0 || callee[sp - 1].kind != CalleeInfo::FnDecl)
                    return fsFail("global variable '" + name + "' is not supported; declare it inside a function");
                callee[sp - 1] = CalleeInfo{};
                sp--;
                break;
            }
            int strIdx = out.addStringConstant(name);
            (void)strIdx;
            IRInstr ins;
            ins.op = IROp::CallRuntimeVoid;
            ins.symbol = "jit_set_global_helper";
            ins.strArg = name;
            ins.src1 = sp - 1;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_SET_GLOBAL): {
            uint16_t constantIdx = (static_cast<uint16_t>(c->code[i + 1]) << 8) | c->code[i + 2];
            i += 2;
            VMValue constant = c->constants[constantIdx];
            const std::string &name = constant.asString()->flatten();
            if (fs)
                return fsFail("assignment to global '" + name + "' is not supported");
            int strIdx = out.addStringConstant(name);
            (void)strIdx;
            IRInstr ins;
            ins.op = IROp::CallRuntimeVoid;
            ins.symbol = "aot_set_global_helper";
            ins.strArg = name;
            ins.src1 = sp - 1;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            break;
        }

        case static_cast<uint8_t>(OpCode::OP_GET_UPVALUE): {
            uint8_t slot = c->code[++i];
            if (sp >= 256)
            {
                outError = "stack overflow at OP_GET_UPVALUE";
                return false;
            }
            IRInstr ins;
            ins.op = IROp::GetUpvalue;
            ins.dst = sp;
            ins.slot = slot;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            typeStack[sp] = InferredType::UNKNOWN;
            sp++;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_SET_UPVALUE): {
            uint8_t slot = c->code[++i];
            if (sp == 0)
            {
                outError = "stack underflow at OP_SET_UPVALUE";
                return false;
            }
            IRInstr ins;
            ins.op = IROp::SetUpvalue;
            ins.slot = slot;
            ins.src1 = sp - 1;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_CLOSE_UPVALUE): {
            if (sp == 0)
            {
                outError = "stack underflow at OP_CLOSE_UPVALUE";
                return false;
            }
            IRInstr ins;
            ins.op = IROp::CloseUpvalue;
            ins.slot = sp - 1;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_CLOSURE): {
            uint16_t constIdx = (static_cast<uint16_t>(c->code[i + 1]) << 8) | c->code[i + 2];
            i += 2;
            if (constIdx >= c->constants.size() || !c->constants[constIdx].isFunction() ||
                !c->constants[constIdx].asFunction())
            {
                outError = "invalid function constant at OP_CLOSURE";
                return false;
            }
            ObjFunction *child = c->constants[constIdx].asFunction();
            std::string nativeSymbol;
            if (funcSymbols)
            {
                auto symIt = funcSymbols->find(child);
                if (symIt == funcSymbols->end())
                {
                    outError = "internal error: missing AOT symbol for function '" + child->name + "'";
                    return false;
                }
                nativeSymbol = symIt->second;
            }
            size_t opcodeOffset = i - 2;
            if (sp >= 256)
            {
                outError = "stack overflow at OP_CLOSURE";
                return false;
            }
            if (fs)
            {
                if (child->upvalueCount != 0 || i + 1 >= c->code.size() ||
                    c->code[i + 1] != static_cast<uint8_t>(OpCode::OP_DEFINE_GLOBAL))
                    return fsFail("closures and first-class functions are not supported; only top-level fn "
                                  "declarations (found '" + child->name + "')");
                CalleeInfo ci;
                ci.kind = CalleeInfo::FnDecl;
                callee[sp] = ci;
                typeStack[sp] = InferredType::CLOSURE;
                sp++;
                break;
            }
            std::string upvalDesc;
            upvalDesc.reserve(static_cast<size_t>(child->upvalueCount) * 2);
            for (int u = 0; u < child->upvalueCount; ++u)
            {
                if (i + 2 >= c->code.size())
                {
                    outError = "truncated upvalue descriptors at OP_CLOSURE";
                    return false;
                }
                upvalDesc.push_back(static_cast<char>(c->code[++i])); // isLocal
                upvalDesc.push_back(static_cast<char>(c->code[++i])); // index
            }
            IRInstr ins;
            ins.op = IROp::MakeClosure;
            ins.dst = sp;
            ins.symbol = nativeSymbol;
            ins.strArg = child->name;
            ins.immI = child->arity;
            ins.argc = child->maxArity;
            ins.slot = static_cast<int>(child->accessModifier);
            ins.upvalDesc = std::move(upvalDesc);
            ins.sourceBytecodeOffset = opcodeOffset;
            out.code.push_back(ins);
            typeStack[sp] = InferredType::CLOSURE;
            sp++;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_BUILD_LIST): {
            uint8_t count = c->code[++i];
            if (sp < count)
            {
                outError = "stack underflow at OP_BUILD_LIST";
                return false;
            }
            int first = sp - count;
            if (first >= 256)
            {
                outError = "stack overflow at OP_BUILD_LIST";
                return false;
            }
            IRInstr ins;
            ins.op = IROp::BuildList;
            ins.dst = first;
            ins.src1 = first;
            ins.argc = count;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            sp = first + 1;
            typeStack[first] = InferredType::OBJECT;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_BUILD_MAP): {
            uint8_t count = c->code[++i];
            if (sp < static_cast<int>(count) * 2)
            {
                outError = "stack underflow at OP_BUILD_MAP";
                return false;
            }
            int first = sp - static_cast<int>(count) * 2;
            if (first >= 256)
            {
                outError = "stack overflow at OP_BUILD_MAP";
                return false;
            }
            IRInstr ins;
            ins.op = IROp::BuildMap;
            ins.dst = first;
            ins.src1 = first;
            ins.argc = count;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            sp = first + 1;
            typeStack[first] = InferredType::OBJECT;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_INDEX_GET): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_INDEX_GET";
                return false;
            }
            emit(IROp::IndexGet, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::UNKNOWN;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_INDEX_SET): {
            if (sp < 3)
            {
                outError = "stack underflow at OP_INDEX_SET";
                return false;
            }
            IRInstr ins;
            ins.op = IROp::IndexSet;
            ins.dst = sp - 3;
            ins.src1 = sp - 3;
            ins.src2 = sp - 2;
            ins.src3 = sp - 1;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            typeStack[sp - 3] = typeStack[sp - 1];
            sp -= 2;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_ITER_HAS_NEXT): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_ITER_HAS_NEXT";
                return false;
            }
            emit(IROp::IterHasNext, sp - 2, sp - 2, sp - 1, i);
            typeStack[sp - 2] = InferredType::BOOL;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_CLASS):
        case static_cast<uint8_t>(OpCode::OP_ABSTRACT_CLASS): {
            uint16_t nameIdx = (static_cast<uint16_t>(c->code[i + 1]) << 8) | c->code[i + 2];
            i += 2;
            if (sp >= 256)
            {
                outError = "stack overflow at OP_CLASS";
                return false;
            }
            const std::string &name = c->constants[nameIdx].asString()->flatten();
            IRInstr ins;
            ins.op = IROp::CreateClass;
            ins.dst = sp;
            ins.strArg = name;
            ins.immI = (op == static_cast<uint8_t>(OpCode::OP_ABSTRACT_CLASS)) ? 1 : 0;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            typeStack[sp] = InferredType::OBJECT;
            sp++;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_INHERIT): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_INHERIT";
                return false;
            }
            emit(IROp::Inherit, -1, sp - 2, sp - 1, i);
            sp -= 2;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_MIXIN): {
            if (sp < 2)
            {
                outError = "stack underflow at OP_MIXIN";
                return false;
            }
            emit(IROp::Mixin, -1, sp - 2, sp - 1, i);
            sp -= 2;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_FIELD_MODIFIER): {
            uint16_t nameIdx = (static_cast<uint16_t>(c->code[i + 1]) << 8) | c->code[i + 2];
            i += 2;
            uint8_t mod = c->code[++i];
            if (sp < 1)
            {
                outError = "stack underflow at OP_FIELD_MODIFIER";
                return false;
            }
            const std::string &name = c->constants[nameIdx].asString()->flatten();
            IRInstr ins;
            ins.op = IROp::FieldModifier;
            ins.src1 = sp - 1;
            ins.strArg = name;
            ins.immI = mod;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_METHOD):
        case static_cast<uint8_t>(OpCode::OP_ABSTRACT_METHOD):
        case static_cast<uint8_t>(OpCode::OP_STATIC_METHOD): {
            uint16_t nameIdx = (static_cast<uint16_t>(c->code[i + 1]) << 8) | c->code[i + 2];
            i += 2;
            if (sp < 2)
            {
                outError = "stack underflow at OP_METHOD";
                return false;
            }
            const std::string &name = c->constants[nameIdx].asString()->flatten();
            IRInstr ins;
            ins.op = IROp::BindMethod;
            ins.src1 = sp - 2;
            ins.src2 = sp - 1;
            ins.strArg = name;
            ins.immI = (op == static_cast<uint8_t>(OpCode::OP_ABSTRACT_METHOD))
                           ? 1
                           : ((op == static_cast<uint8_t>(OpCode::OP_STATIC_METHOD)) ? 2 : 0);
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_PROPERTY_GET): {
            uint16_t nameIdx = (static_cast<uint16_t>(c->code[i + 1]) << 8) | c->code[i + 2];
            i += 2;
            if (sp < 1)
            {
                outError = "stack underflow at OP_PROPERTY_GET";
                return false;
            }
            const std::string &name = c->constants[nameIdx].asString()->flatten();
            IRInstr ins;
            ins.op = IROp::PropertyGet;
            ins.dst = sp - 1;
            ins.src1 = sp - 1;
            ins.strArg = name;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            typeStack[sp - 1] = InferredType::UNKNOWN;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_PROPERTY_SET): {
            uint16_t nameIdx = (static_cast<uint16_t>(c->code[i + 1]) << 8) | c->code[i + 2];
            i += 2;
            if (sp < 2)
            {
                outError = "stack underflow at OP_PROPERTY_SET";
                return false;
            }
            const std::string &name = c->constants[nameIdx].asString()->flatten();
            IRInstr ins;
            ins.op = IROp::PropertySet;
            ins.dst = sp - 2;
            ins.src1 = sp - 2;
            ins.src2 = sp - 1;
            ins.strArg = name;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            typeStack[sp - 2] = typeStack[sp - 1];
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_GET_SUPER): {
            uint16_t nameIdx = (static_cast<uint16_t>(c->code[i + 1]) << 8) | c->code[i + 2];
            i += 2;
            if (sp < 2)
            {
                outError = "stack underflow at OP_GET_SUPER";
                return false;
            }
            const std::string &name = c->constants[nameIdx].asString()->flatten();
            IRInstr ins;
            ins.op = IROp::GetSuper;
            ins.dst = sp - 2;
            ins.src1 = sp - 2;
            ins.src2 = sp - 1;
            ins.strArg = name;
            ins.sourceBytecodeOffset = i;
            out.code.push_back(ins);
            typeStack[sp - 2] = InferredType::OBJECT;
            sp--;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_JUMP_IF_FALSE): {
            uint16_t offset = (c->code[i + 1] << 8) | c->code[i + 2];
            size_t target = i + 3 + offset;
            if (target > c->code.size())
            {
                outError = "jump target out of range at OP_JUMP_IF_FALSE";
                return false;
            }
            int targetLabel = out.createLabel();
            IRInstr jf;
            jf.op = IROp::JumpIfFalse;
            jf.src1 = sp - 1; // value to test (not popped, like the VM)
            jf.src2 = targetLabel;
            jf.sourceBytecodeOffset = i;
            out.code.push_back(jf);
            // Record the join-point state and bind the label when the
            // linearization reaches the *bytecode* target.
            if (!expectedSp.count(target))
            {
                expectedSp[target] = sp;
                expectedStackTypes[target] = typeStack;
            }
            pendingLabels[target].push_back(targetLabel);
            i += 2;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_JUMP): {
            uint16_t offset = (c->code[i + 1] << 8) | c->code[i + 2];
            size_t target = i + 3 + offset;
            if (target > c->code.size())
            {
                outError = "jump target out of range at OP_JUMP";
                return false;
            }
            int targetLabel = out.createLabel();
            IRInstr j;
            j.op = IROp::Jump;
            j.src1 = targetLabel; // label id travels in src1
            j.sourceBytecodeOffset = i;
            out.code.push_back(j);
            if (!expectedSp.count(target))
            {
                expectedSp[target] = sp;
                expectedStackTypes[target] = typeStack;
            }
            pendingLabels[target].push_back(targetLabel);
            reachable = false;
            i += 2;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_LOOP): {
            uint16_t offset = (c->code[i + 1] << 8) | c->code[i + 2];
            if (static_cast<size_t>(offset) > i + 3)
            {
                outError = "loop target out of range at OP_LOOP";
                return false;
            }
            size_t target = i + 3 - offset;
            auto known = bcToIr.find(target);
            if (known == bcToIr.end())
            {
                outError = "loop target is not an instruction boundary at OP_LOOP";
                return false;
            }
            int targetLabel = out.createLabel();
            IRInstr j;
            j.op = IROp::Jump;
            j.src1 = targetLabel;
            j.sourceBytecodeOffset = i;
            out.code.push_back(j);
            out.bindLabel(targetLabel, known->second);
            reachable = false;
            i += 2;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_RETURN): {
            IRInstr r;
            r.op = IROp::Return;
            r.src1 = sp > 0 ? sp - 1 : -1;
            r.sourceBytecodeOffset = i;
            out.code.push_back(r);
            if (sp > 0)
                sp--;
            reachable = false;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_CALL): {
            uint8_t argCount = c->code[++i];
            int calleeSp = sp - argCount - 1;
            if (calleeSp < 0)
            {
                outError = "stack underflow at OP_CALL";
                return false;
            }
            if (fs)
            {
                const CalleeInfo ci = callee[calleeSp];
                if (ci.kind == CalleeInfo::Intr)
                {
                    if (argCount != ci.intr->arity)
                        return fsFail(std::string("intrinsic '") + ci.intr->name + "' expects " +
                                      std::to_string(ci.intr->arity) + " argument(s)");
                    IRInstr ins;
                    ins.op = IROp::Intrinsic;
                    ins.immI = static_cast<int>(ci.intr->id);
                    ins.src1 = calleeSp + 1;
                    ins.argc = argCount;
                    ins.dst = ci.intr->returnsValue ? calleeSp : -1;
                    ins.sourceBytecodeOffset = i;
                    out.code.push_back(ins);
                    if (!ci.intr->returnsValue)
                    {
                        IRInstr nil;
                        nil.op = IROp::ConstNum;
                        nil.dst = calleeSp;
                        uint64_t nb = QNAN | TAG_NIL;
                        std::memcpy(&nil.immD, &nb, sizeof(double));
                        nil.sourceBytecodeOffset = i;
                        out.code.push_back(nil);
                    }
                    typeStack[calleeSp] = ci.intr->returnsValue ? InferredType::NUMBER : InferredType::NIL;
                }
                else if (ci.kind == CalleeInfo::Native)
                {
                    if (argCount != ci.arity || ci.arity != ci.maxArity)
                        return fsFail("call to '" + ci.name + "' must pass exactly " + std::to_string(ci.arity) +
                                      " argument(s); default arguments are not supported");
                    IRInstr call;
                    call.op = IROp::CallNative;
                    call.dst = calleeSp;
                    call.argc = argCount;
                    call.symbol = ci.symbol;
                    call.sourceBytecodeOffset = i;
                    out.code.push_back(call);
                    typeStack[calleeSp] = InferredType::UNKNOWN;
                }
                else
                {
                    return fsFail("indirect calls are not supported; call a top-level fn or an intrinsic by name");
                }
                callee[calleeSp] = CalleeInfo{};
                sp = calleeSp + 1;
                break;
            }
            if (hasBaseCase && argCount == 1)
            {
                int endLabel = out.createLabel();
                IRInstr rb;
                rb.op = IROp::RecursiveBaseCase;
                rb.dst = calleeSp;
                rb.src1 = calleeSp + 1;
                rb.immD = baseCaseThreshold;
                rb.endLabel = endLabel;
                rb.sourceBytecodeOffset = i;
                out.code.push_back(rb);
                IRInstr call;
                call.op = IROp::CallDirect;
                call.dst = calleeSp;
                call.argc = argCount;
                call.symbol = out.name;
                call.sourceBytecodeOffset = i;
                out.code.push_back(call);
                IRInstr j;
                j.op = IROp::Jump;
                j.src1 = endLabel;
                j.sourceBytecodeOffset = i;
                out.code.push_back(j);
                out.bindLabel(endLabel, out.code.size());
            }
            else
            {
                IRInstr call;
                call.op = IROp::CallRuntime;
                call.dst = calleeSp;
                call.symbol = "aot_call_helper";
                call.src1 = calleeSp;
                call.argc = argCount;
                call.sourceBytecodeOffset = i;
                out.code.push_back(call);
            }
            sp = calleeSp + 1;
            typeStack[calleeSp] = InferredType::UNKNOWN;
            break;
        }
        default:
            outError = std::string("unsupported opcode during IR lowering: ") + std::to_string(op);
            return false;
        }
        if (fs)
        {
            // A slot's compile-time callee info dies when anything overwrites the slot,
            // or when the slot drops off the operand stack.
            for (size_t k = irBefore; k < out.code.size(); ++k)
            {
                int d = out.code[k].dst;
                if (d >= 0 && d < 256 && out.code[k].op != IROp::CallNative)
                    callee[d] = CalleeInfo{};
            }
            for (int k = sp; k < 256; ++k)
                callee[k] = CalleeInfo{};
        }
        out.frameSlots = std::max(out.frameSlots, sp);
    }

    // Forward jumps whose target is the end of the bytecode.
    for (auto &kv : pendingLabels)
    {
        if (kv.first != c->code.size())
        {
            outError = "jump target is not an instruction boundary";
            return false;
        }
        for (int lid : kv.second)
            out.bindLabel(lid, out.code.size());
    }

    return true;
}

} // namespace trypillia::aot
