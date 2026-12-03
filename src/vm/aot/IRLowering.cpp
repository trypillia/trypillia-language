#include "IRLowering.h"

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

bool IRLowering::lower(ObjFunction *function, IRFunction &out, std::string &outError)
{
    if (!function || !function->chunk)
    {
        outError = "null function or chunk";
        return false;
    }
    auto *c = function->chunk;

    out.name = std::string("trypillia_aot_") + sanitizeName((function->enclosingClassName.empty() ? std::string("") : function->enclosingClassName + "_") + function->name);
    if (out.name.empty())
    {
        out.name = "trypillia_aot_main";
    }
    out.arity = function->arity;
    out.maxArity = function->maxArity;

    // ---- 1. Pre-pass: maxLocal + capturedLocals ----
    int maxLocal = 0;
    std::set<int> capturedLocals;
    for (size_t i = 0; i < c->code.size();)
    {
        uint8_t op = c->code[i];
        if (op == static_cast<uint8_t>(OpCode::OP_NOP))
        {
            i += 1;
        }
        else if (op == static_cast<uint8_t>(OpCode::OP_JUMP) || op == static_cast<uint8_t>(OpCode::OP_JUMP_IF_FALSE))
        {
            i += 3;
        }
        else if (op == static_cast<uint8_t>(OpCode::OP_LOOP))
        {
            i += 3;
        }
        else if (op == static_cast<uint8_t>(OpCode::OP_GET_LOCAL) || op == static_cast<uint8_t>(OpCode::OP_SET_LOCAL))
        {
            int slot = c->code[i + 1];
            if (slot > maxLocal)
                maxLocal = slot;
            i += 2;
        }
        else if (op == static_cast<uint8_t>(OpCode::OP_CONSTANT_WIDE))
        {
            i += 3;
        }
        else if (op == static_cast<uint8_t>(OpCode::OP_CONSTANT) || op == static_cast<uint8_t>(OpCode::OP_GET_GLOBAL) ||
                 op == static_cast<uint8_t>(OpCode::OP_DEFINE_GLOBAL) ||
                 op == static_cast<uint8_t>(OpCode::OP_SET_GLOBAL) || op == static_cast<uint8_t>(OpCode::OP_CALL) ||
                 op == static_cast<uint8_t>(OpCode::OP_BUILD_LIST) ||
                 op == static_cast<uint8_t>(OpCode::OP_BUILD_MAP) ||
                 op == static_cast<uint8_t>(OpCode::OP_PROPERTY_GET) ||
                 op == static_cast<uint8_t>(OpCode::OP_PROPERTY_SET) ||
                 op == static_cast<uint8_t>(OpCode::OP_GET_UPVALUE) ||
                 op == static_cast<uint8_t>(OpCode::OP_SET_UPVALUE) || op == static_cast<uint8_t>(OpCode::OP_CLASS) ||
                 op == static_cast<uint8_t>(OpCode::OP_ABSTRACT_CLASS) ||
                 op == static_cast<uint8_t>(OpCode::OP_INHERIT) || op == static_cast<uint8_t>(OpCode::OP_MIXIN) ||
                 op == static_cast<uint8_t>(OpCode::OP_GET_SUPER) || op == static_cast<uint8_t>(OpCode::OP_METHOD) ||
                 op == static_cast<uint8_t>(OpCode::OP_ABSTRACT_METHOD) ||
                 op == static_cast<uint8_t>(OpCode::OP_STATIC_METHOD) ||
                 op == static_cast<uint8_t>(OpCode::OP_INDEX_GET) ||
                 op == static_cast<uint8_t>(OpCode::OP_INDEX_SET) ||
                 op == static_cast<uint8_t>(OpCode::OP_ITER_HAS_NEXT) ||
                 op == static_cast<uint8_t>(OpCode::OP_CLOSE_UPVALUE))
        {
            i += 2;
        }
        else if (op == static_cast<uint8_t>(OpCode::OP_FIELD_MODIFIER))
        {
            i += 3;
        }
        else if (op == static_cast<uint8_t>(OpCode::OP_CLOSURE))
        {
            uint8_t idx = c->code[i + 1];
            VMValue fv = c->constants[idx];
            int upvalueCount = fv.asFunction()->upvalueCount;
            const uint8_t *upvalueBytes = &c->code[i + 2];
            for (int j = 0; j < upvalueCount; j++)
            {
                if (upvalueBytes[j * 2])
                {
                    capturedLocals.insert(upvalueBytes[j * 2 + 1]);
                }
            }
            i += 2 + 2 * upvalueCount;
        }
        else
        {
            i += 1;
        }
    }
    if (maxLocal + 1 > 256)
    {
        outError = "too many locals";
        return false;
    }
    (void)capturedLocals; // Phase 1 AOT does not support closures; warn-only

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

    for (size_t i = 0; i < c->code.size(); ++i)
    {
        // Join-point: if a jump target was recorded, sync sp/type
        // to the recorded values. (Mirrors JITCompiler.cpp.)
        if (expectedSp.count(i))
        {
            sp = expectedSp[i];
            typeStack = expectedStackTypes[i];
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
            uint8_t constantIdx = c->code[++i];
            VMValue constant = c->constants[constantIdx];
            if (sp >= 256)
            {
                outError = "stack overflow at OP_GET_GLOBAL";
                return false;
            }
            const std::string &name = constant.asString()->flatten();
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
            if (val.isObj())
            {
                // Object constants (strings, functions, ...) live on the
                // compiler-process heap. Embedding their raw pointer here
                // would dangle the moment the standalone AOT binary runs
                // in a separate process. Refuse rather than corrupt.
                outError = "unsupported construct for --aot (Phase 1): non-numeric constant "
                           "(string/object literal) is not supported. --aot Phase 1 only "
                           "supports purely numeric top-level scripts; omit --aot for full "
                           "language support.";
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
            if (val.isObj())
            {
                outError = "unsupported construct for --aot (Phase 1): non-numeric constant "
                           "(string/object literal) is not supported. --aot Phase 1 only "
                           "supports purely numeric top-level scripts; omit --aot for full "
                           "language support.";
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
            uint8_t constantIdx = c->code[++i];
            VMValue constant = c->constants[constantIdx];
            const std::string &name = constant.asString()->flatten();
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
            uint8_t constantIdx = c->code[++i];
            VMValue constant = c->constants[constantIdx];
            const std::string &name = constant.asString()->flatten();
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
            outError = "unsupported construct for --aot (Phase 1): closures/upvalues are not supported.";
            return false;
        }
        case static_cast<uint8_t>(OpCode::OP_SET_UPVALUE): {
            outError = "unsupported construct for --aot (Phase 1): closures/upvalues are not supported.";
            return false;
        }
        case static_cast<uint8_t>(OpCode::OP_CLOSE_UPVALUE): {
            outError = "unsupported construct for --aot (Phase 1): closures/upvalues are not supported.";
            return false;
        }
        case static_cast<uint8_t>(OpCode::OP_CLOSURE): {
            uint8_t constIdx = c->code[++i];
            VMValue funcVal = c->constants[constIdx];
            // AOT Phase 1 only compiles the top-level script function to
            // native code; nested/named functions are never serialized
            // into the executable. Embedding the raw (compiler-process)
            // ObjFunction* here would produce a dangling pointer that
            // crashes the very first time the AOT binary runs (see
            // jit_create_closure_helper / jit_call_helper). Refuse to
            // build rather than emit a binary that segfaults.
            outError = "unsupported construct for --aot (Phase 1): function/closure "
                       "creation ('" +
                       (funcVal.asFunction() ? funcVal.asFunction()->name : std::string("<anonymous>")) +
                       "') is not supported. --aot Phase 1 only supports purely numeric "
                       "top-level scripts; omit --aot for full language support.";
            return false;
        }
        case static_cast<uint8_t>(OpCode::OP_BUILD_LIST): {
            outError = "unsupported construct for --aot (Phase 1): list literal is not supported "
                       "(its runtime helper does not match the VM's semantics). --aot Phase 1 "
                       "only supports purely numeric/boolean top-level scripts; omit --aot for "
                       "full language support.";
            return false;
        }
        case static_cast<uint8_t>(OpCode::OP_BUILD_MAP): {
            outError = "unsupported construct for --aot (Phase 1): map literal is not supported "
                       "(its runtime helper does not match the VM's semantics). --aot Phase 1 "
                       "only supports purely numeric/boolean top-level scripts; omit --aot for "
                       "full language support.";
            return false;
        }
        case static_cast<uint8_t>(OpCode::OP_INDEX_GET): {
            outError = "unsupported construct for --aot (Phase 1): index read is not supported "
                       "(its runtime helper does not match the VM's semantics). --aot Phase 1 "
                       "only supports purely numeric/boolean top-level scripts; omit --aot for "
                       "full language support.";
            return false;
        }
        case static_cast<uint8_t>(OpCode::OP_INDEX_SET): {
            outError = "unsupported construct for --aot (Phase 1): index write is not supported "
                       "(its runtime helper does not match the VM's semantics). --aot Phase 1 "
                       "only supports purely numeric/boolean top-level scripts; omit --aot for "
                       "full language support.";
            return false;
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
            expectedSp[target] = sp;
            expectedStackTypes[target] = typeStack;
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
            expectedSp[target] = sp;
            expectedStackTypes[target] = typeStack;
            pendingLabels[target].push_back(targetLabel);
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
            i += 2;
            break;
        }
        case static_cast<uint8_t>(OpCode::OP_RETURN): {
            IRInstr r;
            r.op = IROp::Return;
            r.src1 = sp > 0 ? sp - 1 : -1;
            r.sourceBytecodeOffset = i;
            out.code.push_back(r);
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
            outError = std::string("unsupported opcode in --aot: ") + std::to_string(op);
            return false;
        }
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
