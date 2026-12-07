#include "Regex.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace StdLib
{
namespace RegexModule
{

namespace
{

constexpr int MAX_GROUPS = 16;
constexpr int MAX_CAPTURES = MAX_GROUPS * 2;
constexpr int MAX_DEPTH = 32;
constexpr int MAX_REPEAT = 256;
constexpr int MAX_INSTS = 2048;

struct CharClass
{
    uint8_t bits[32] = {};

    void set(uint8_t c)
    {
        bits[c >> 3] |= static_cast<uint8_t>(1U << (c & 7));
    }

    void setRange(uint8_t lo, uint8_t hi)
    {
        for (int c = lo; c <= hi; ++c)
        {
            set(static_cast<uint8_t>(c));
        }
    }

    void setDigits()
    {
        setRange('0', '9');
    }

    void setWord()
    {
        setRange('0', '9');
        setRange('A', 'Z');
        setRange('a', 'z');
        set('_');
    }

    void setSpace()
    {
        set(' ');
        set('\t');
        set('\n');
        set('\r');
        set('\f');
        set('\v');
    }

    void merge(const CharClass &other)
    {
        for (int i = 0; i < 32; ++i)
        {
            bits[i] |= other.bits[i];
        }
    }

    void invert()
    {
        for (int i = 0; i < 32; ++i)
        {
            bits[i] = static_cast<uint8_t>(~bits[i]);
        }
    }

    bool test(uint8_t c) const
    {
        return (bits[c >> 3] & (1U << (c & 7))) != 0;
    }
};

enum class NodeKind
{
    EMPTY,
    LITERAL,
    ANY,
    CLASS,
    BOL,
    EOL,
    WORD_BOUND,
    NON_WORD_BOUND,
    CONCAT,
    ALT,
    REPEAT,
    GROUP
};

struct RegexNode
{
    NodeKind kind = NodeKind::EMPTY;
    uint8_t ch = 0;
    CharClass cls;
    int minRep = 0;
    int maxRep = 0; // -1 = unbounded
    bool greedy = true;
    int groupIndex = -1; // -1 = non-capturing
    std::vector<std::unique_ptr<RegexNode>> children;
};

static bool isWordChar(uint8_t c)
{
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static bool isWordAt(const std::string &text, int idx)
{
    if (idx < 0 || idx >= static_cast<int>(text.size()))
        return false;
    return isWordChar(static_cast<uint8_t>(text[static_cast<size_t>(idx)]));
}

class RegexParser
{
  public:
    explicit RegexParser(const std::string &pattern) : src(pattern)
    {
    }

    std::unique_ptr<RegexNode> parse(int &outNumGroups)
    {
        auto root = parseAlt(0);
        if (!ok || pos != src.size())
            return nullptr;
        outNumGroups = nextGroup - 1;
        return root;
    }

  private:
    const std::string &src;
    size_t pos = 0;
    int nextGroup = 1;
    bool ok = true;

    bool atEnd() const
    {
        return pos >= src.size();
    }

    char peek() const
    {
        return atEnd() ? '\0' : src[pos];
    }

    std::unique_ptr<RegexNode> makeEmpty()
    {
        auto n = std::make_unique<RegexNode>();
        n->kind = NodeKind::EMPTY;
        return n;
    }

    bool readClassItem(bool &isMulti, CharClass &multi, uint8_t &single)
    {
        if (atEnd())
        {
            ok = false;
            return false;
        }
        char c = src[pos++];
        if (c != '\\')
        {
            isMulti = false;
            single = static_cast<uint8_t>(c);
            return true;
        }
        if (atEnd())
        {
            ok = false;
            return false;
        }
        char esc = src[pos++];
        isMulti = true;
        multi = CharClass{};
        switch (esc)
        {
        case 'd':
            multi.setDigits();
            return true;
        case 'D':
            multi.setDigits();
            multi.invert();
            return true;
        case 'w':
            multi.setWord();
            return true;
        case 'W':
            multi.setWord();
            multi.invert();
            return true;
        case 's':
            multi.setSpace();
            return true;
        case 'S':
            multi.setSpace();
            multi.invert();
            return true;
        case 'n':
            isMulti = false;
            single = '\n';
            return true;
        case 'r':
            isMulti = false;
            single = '\r';
            return true;
        case 't':
            isMulti = false;
            single = '\t';
            return true;
        case 'f':
            isMulti = false;
            single = '\f';
            return true;
        case 'v':
            isMulti = false;
            single = '\v';
            return true;
        default:
            isMulti = false;
            single = static_cast<uint8_t>(esc);
            return true;
        }
    }

    std::unique_ptr<RegexNode> parseCharClass()
    {
        pos++; // consume '['
        bool negated = false;
        if (!atEnd() && peek() == '^')
        {
            negated = true;
            pos++;
        }

        CharClass cc;
        bool first = true;
        bool closed = false;
        while (!atEnd())
        {
            if (peek() == ']' && !first)
            {
                pos++;
                closed = true;
                break;
            }
            first = false;

            bool isMulti1 = false;
            CharClass m1;
            uint8_t c1 = 0;
            if (!readClassItem(isMulti1, m1, c1))
                return nullptr;

            if (!isMulti1 && !atEnd() && peek() == '-' && pos + 1 < src.size() && src[pos + 1] != ']')
            {
                pos++; // consume '-'
                bool isMulti2 = false;
                CharClass m2;
                uint8_t c2 = 0;
                if (!readClassItem(isMulti2, m2, c2))
                    return nullptr;
                if (isMulti2 || c1 > c2)
                {
                    ok = false;
                    return nullptr;
                }
                cc.setRange(c1, c2);
            }
            else if (isMulti1)
            {
                cc.merge(m1);
            }
            else
            {
                cc.set(c1);
            }
        }

        if (!closed)
        {
            ok = false;
            return nullptr;
        }
        if (negated)
            cc.invert();

        auto node = std::make_unique<RegexNode>();
        node->kind = NodeKind::CLASS;
        node->cls = cc;
        return node;
    }

    std::unique_ptr<RegexNode> parseEscapeAtom()
    {
        pos++; // consume '\'
        if (atEnd())
        {
            ok = false;
            return nullptr;
        }
        char esc = src[pos++];
        auto node = std::make_unique<RegexNode>();
        switch (esc)
        {
        case 'd':
            node->kind = NodeKind::CLASS;
            node->cls.setDigits();
            return node;
        case 'D':
            node->kind = NodeKind::CLASS;
            node->cls.setDigits();
            node->cls.invert();
            return node;
        case 'w':
            node->kind = NodeKind::CLASS;
            node->cls.setWord();
            return node;
        case 'W':
            node->kind = NodeKind::CLASS;
            node->cls.setWord();
            node->cls.invert();
            return node;
        case 's':
            node->kind = NodeKind::CLASS;
            node->cls.setSpace();
            return node;
        case 'S':
            node->kind = NodeKind::CLASS;
            node->cls.setSpace();
            node->cls.invert();
            return node;
        case 'b':
            node->kind = NodeKind::WORD_BOUND;
            return node;
        case 'B':
            node->kind = NodeKind::NON_WORD_BOUND;
            return node;
        case 'n':
            node->kind = NodeKind::LITERAL;
            node->ch = '\n';
            return node;
        case 'r':
            node->kind = NodeKind::LITERAL;
            node->ch = '\r';
            return node;
        case 't':
            node->kind = NodeKind::LITERAL;
            node->ch = '\t';
            return node;
        case 'f':
            node->kind = NodeKind::LITERAL;
            node->ch = '\f';
            return node;
        case 'v':
            node->kind = NodeKind::LITERAL;
            node->ch = '\v';
            return node;
        default:
            node->kind = NodeKind::LITERAL;
            node->ch = static_cast<uint8_t>(esc);
            return node;
        }
    }

    bool parseUnsigned(int &value)
    {
        if (atEnd() || peek() < '0' || peek() > '9')
            return false;
        long long acc = 0;
        while (!atEnd() && peek() >= '0' && peek() <= '9')
        {
            acc = acc * 10 + (src[pos++] - '0');
            if (acc > MAX_REPEAT)
            {
                ok = false;
                return false;
            }
        }
        value = static_cast<int>(acc);
        return true;
    }

    std::unique_ptr<RegexNode> parseAtom(int depth)
    {
        if (depth > MAX_DEPTH || atEnd())
        {
            ok = false;
            return nullptr;
        }

        char c = peek();
        switch (c)
        {
        case '*':
        case '+':
        case '?':
        case ')':
        case '|':
            ok = false;
            return nullptr;
        case '{': {
            ok = false;
            return nullptr;
        }
        case '^': {
            pos++;
            auto n = std::make_unique<RegexNode>();
            n->kind = NodeKind::BOL;
            return n;
        }
        case '$': {
            pos++;
            auto n = std::make_unique<RegexNode>();
            n->kind = NodeKind::EOL;
            return n;
        }
        case '.': {
            pos++;
            auto n = std::make_unique<RegexNode>();
            n->kind = NodeKind::ANY;
            return n;
        }
        case '[':
            return parseCharClass();
        case '\\':
            return parseEscapeAtom();
        case '(': {
            pos++; // consume '('
            int grpIdx = -1;
            if (pos + 1 < src.size() && src[pos] == '?' && src[pos + 1] == ':')
            {
                pos += 2;
            }
            else if (!atEnd() && peek() == '?')
            {
                ok = false;
                return nullptr;
            }
            else
            {
                if (nextGroup >= MAX_GROUPS)
                {
                    ok = false;
                    return nullptr;
                }
                grpIdx = nextGroup++;
            }

            auto inner = parseAlt(depth + 1);
            if (!ok || atEnd() || peek() != ')')
            {
                ok = false;
                return nullptr;
            }
            pos++; // consume ')'

            auto grp = std::make_unique<RegexNode>();
            grp->kind = NodeKind::GROUP;
            grp->groupIndex = grpIdx;
            grp->children.push_back(std::move(inner));
            return grp;
        }
        default: {
            pos++;
            auto n = std::make_unique<RegexNode>();
            n->kind = NodeKind::LITERAL;
            n->ch = static_cast<uint8_t>(c);
            return n;
        }
        }
    }

    std::unique_ptr<RegexNode> parseQuantified(int depth)
    {
        auto atom = parseAtom(depth);
        if (!ok || !atom)
            return nullptr;

        if (!atEnd())
        {
            int minRep = 0;
            int maxRep = 0;
            bool hasQuant = true;

            char q = peek();
            if (q == '*')
            {
                pos++;
                minRep = 0;
                maxRep = -1;
            }
            else if (q == '+')
            {
                pos++;
                minRep = 1;
                maxRep = -1;
            }
            else if (q == '?')
            {
                pos++;
                minRep = 0;
                maxRep = 1;
            }
            else if (q == '{')
            {
                size_t savedPos = pos;
                pos++; // consume '{'
                int m = 0;
                if (!parseUnsigned(m))
                {
                    ok = false;
                    return nullptr;
                }
                if (!atEnd() && peek() == '}')
                {
                    pos++;
                    minRep = m;
                    maxRep = m;
                }
                else if (!atEnd() && peek() == ',')
                {
                    pos++;
                    if (!atEnd() && peek() == '}')
                    {
                        pos++;
                        minRep = m;
                        maxRep = -1;
                    }
                    else
                    {
                        int n = 0;
                        if (!parseUnsigned(n) || atEnd() || peek() != '}' || m > n)
                        {
                            ok = false;
                            return nullptr;
                        }
                        pos++;
                        minRep = m;
                        maxRep = n;
                    }
                }
                else
                {
                    (void)savedPos;
                    ok = false;
                    return nullptr;
                }
            }
            else
            {
                hasQuant = false;
            }

            if (hasQuant)
            {
                bool greedy = true;
                if (!atEnd() && peek() == '?')
                {
                    greedy = false;
                    pos++;
                }
                // Reject chained quantifiers such as `a**` or `a++`
                if (!atEnd() && (peek() == '*' || peek() == '+' || peek() == '?' || peek() == '{'))
                {
                    ok = false;
                    return nullptr;
                }

                auto rep = std::make_unique<RegexNode>();
                rep->kind = NodeKind::REPEAT;
                rep->minRep = minRep;
                rep->maxRep = maxRep;
                rep->greedy = greedy;
                rep->children.push_back(std::move(atom));
                return rep;
            }
        }

        return atom;
    }

    std::unique_ptr<RegexNode> parseConcat(int depth)
    {
        auto seq = std::make_unique<RegexNode>();
        seq->kind = NodeKind::CONCAT;

        while (!atEnd() && peek() != ')' && peek() != '|')
        {
            auto part = parseQuantified(depth);
            if (!ok || !part)
                return nullptr;
            seq->children.push_back(std::move(part));
        }

        if (seq->children.empty())
            return makeEmpty();
        if (seq->children.size() == 1)
            return std::move(seq->children[0]);
        return seq;
    }

    std::unique_ptr<RegexNode> parseAlt(int depth)
    {
        auto first = parseConcat(depth);
        if (!ok || !first)
            return nullptr;

        if (atEnd() || peek() != '|')
            return first;

        auto alt = std::make_unique<RegexNode>();
        alt->kind = NodeKind::ALT;
        alt->children.push_back(std::move(first));
        while (!atEnd() && peek() == '|')
        {
            pos++; // consume '|'
            auto branch = parseConcat(depth);
            if (!ok || !branch)
                return nullptr;
            alt->children.push_back(std::move(branch));
        }
        return alt;
    }
};

enum class InstOp : uint8_t
{
    CHAR,
    ANY,
    ANY_BYTE,
    CLASS,
    BOL,
    EOL,
    WORD_BOUND,
    NON_WORD_BOUND,
    JMP,
    SPLIT,
    SAVE,
    MATCH
};

struct Inst
{
    InstOp op = InstOp::MATCH;
    uint8_t ch = 0;
    int x = 0;
    int y = 0;
    int slot = 0;
    int classIndex = -1;
};

struct Program
{
    std::vector<Inst> insts;
    std::vector<CharClass> classes;
    int numGroups = 0;
    bool ok = true;

    int emit(const Inst &inst)
    {
        if (static_cast<int>(insts.size()) >= MAX_INSTS)
        {
            ok = false;
            return 0;
        }
        insts.push_back(inst);
        return static_cast<int>(insts.size()) - 1;
    }

    void emitNode(const RegexNode *node)
    {
        if (!ok || !node)
            return;

        switch (node->kind)
        {
        case NodeKind::EMPTY:
            break;
        case NodeKind::LITERAL: {
            Inst i;
            i.op = InstOp::CHAR;
            i.ch = node->ch;
            emit(i);
            break;
        }
        case NodeKind::ANY: {
            Inst i;
            i.op = InstOp::ANY;
            emit(i);
            break;
        }
        case NodeKind::CLASS: {
            Inst i;
            i.op = InstOp::CLASS;
            i.classIndex = static_cast<int>(classes.size());
            classes.push_back(node->cls);
            emit(i);
            break;
        }
        case NodeKind::BOL: {
            Inst i;
            i.op = InstOp::BOL;
            emit(i);
            break;
        }
        case NodeKind::EOL: {
            Inst i;
            i.op = InstOp::EOL;
            emit(i);
            break;
        }
        case NodeKind::WORD_BOUND: {
            Inst i;
            i.op = InstOp::WORD_BOUND;
            emit(i);
            break;
        }
        case NodeKind::NON_WORD_BOUND: {
            Inst i;
            i.op = InstOp::NON_WORD_BOUND;
            emit(i);
            break;
        }
        case NodeKind::CONCAT: {
            for (const auto &child : node->children)
                emitNode(child.get());
            break;
        }
        case NodeKind::GROUP: {
            if (node->groupIndex >= 1)
            {
                Inst openSave;
                openSave.op = InstOp::SAVE;
                openSave.slot = node->groupIndex * 2;
                emit(openSave);
            }
            emitNode(node->children[0].get());
            if (node->groupIndex >= 1)
            {
                Inst closeSave;
                closeSave.op = InstOp::SAVE;
                closeSave.slot = node->groupIndex * 2 + 1;
                emit(closeSave);
            }
            break;
        }
        case NodeKind::ALT: {
            std::vector<int> endJmps;
            for (size_t idx = 0; idx < node->children.size(); ++idx)
            {
                if (idx + 1 < node->children.size())
                {
                    int splitPc = emit(Inst{InstOp::SPLIT, 0, 0, 0, 0, -1});
                    int armPc = static_cast<int>(insts.size());
                    emitNode(node->children[idx].get());
                    int jmpPc = emit(Inst{InstOp::JMP, 0, 0, 0, 0, -1});
                    endJmps.push_back(jmpPc);
                    insts[splitPc].x = armPc;
                    insts[splitPc].y = static_cast<int>(insts.size());
                }
                else
                {
                    emitNode(node->children[idx].get());
                }
                if (!ok)
                    return;
            }
            int endPc = static_cast<int>(insts.size());
            for (int jmpPc : endJmps)
                insts[jmpPc].x = endPc;
            break;
        }
        case NodeKind::REPEAT: {
            const RegexNode *body = node->children[0].get();
            if (node->maxRep == -1)
            {
                // Required leading copies for {min,} when min > 0
                for (int r = 0; r + 1 < node->minRep; ++r)
                {
                    emitNode(body);
                    if (!ok)
                        return;
                }
                if (node->minRep > 0)
                {
                    // '+' or trailing {min,} loop: body followed by SPLIT
                    int bodyStart = static_cast<int>(insts.size());
                    emitNode(body);
                    int splitPc = emit(Inst{InstOp::SPLIT, 0, 0, 0, 0, -1});
                    int after = static_cast<int>(insts.size());
                    if (node->greedy)
                    {
                        insts[splitPc].x = bodyStart;
                        insts[splitPc].y = after;
                    }
                    else
                    {
                        insts[splitPc].x = after;
                        insts[splitPc].y = bodyStart;
                    }
                }
                else
                {
                    // '*': SPLIT(body/after) -> body -> JMP(split)
                    int splitPc = emit(Inst{InstOp::SPLIT, 0, 0, 0, 0, -1});
                    int bodyStart = static_cast<int>(insts.size());
                    emitNode(body);
                    Inst jmpBack;
                    jmpBack.op = InstOp::JMP;
                    jmpBack.x = splitPc;
                    emit(jmpBack);
                    int after = static_cast<int>(insts.size());
                    if (node->greedy)
                    {
                        insts[splitPc].x = bodyStart;
                        insts[splitPc].y = after;
                    }
                    else
                    {
                        insts[splitPc].x = after;
                        insts[splitPc].y = bodyStart;
                    }
                }
            }
            else
            {
                for (int r = 0; r < node->minRep; ++r)
                {
                    emitNode(body);
                    if (!ok)
                        return;
                }
                int optionalCount = node->maxRep - node->minRep;
                for (int r = 0; r < optionalCount; ++r)
                {
                    int splitPc = emit(Inst{InstOp::SPLIT, 0, 0, 0, 0, -1});
                    int bodyStart = static_cast<int>(insts.size());
                    emitNode(body);
                    int after = static_cast<int>(insts.size());
                    if (node->greedy)
                    {
                        insts[splitPc].x = bodyStart;
                        insts[splitPc].y = after;
                    }
                    else
                    {
                        insts[splitPc].x = after;
                        insts[splitPc].y = bodyStart;
                    }
                    if (!ok)
                        return;
                }
            }
            break;
        }
        }
    }
};

static bool compileRegex(const std::string &pattern, Program &outProg)
{
    RegexParser parser(pattern);
    int numGroups = 0;
    auto ast = parser.parse(numGroups);
    if (!ast)
        return false;

    outProg = Program{};
    outProg.numGroups = numGroups;

    // Non-greedy unanchored search prefix (skipped when caller consumes match via SAVE 0):
    //   0: SPLIT 3, 1
    //   1: ANY_BYTE
    //   2: JMP 0
    //   3: SAVE 0
    outProg.emit(Inst{InstOp::SPLIT, 0, 3, 1, 0, -1});
    outProg.emit(Inst{InstOp::ANY_BYTE, 0, 0, 0, 0, -1});
    outProg.emit(Inst{InstOp::JMP, 0, 0, 0, 0, -1});
    outProg.emit(Inst{InstOp::SAVE, 0, 0, 0, 0, -1});

    outProg.emitNode(ast.get());
    outProg.emit(Inst{InstOp::SAVE, 0, 0, 0, 1, -1});
    outProg.emit(Inst{InstOp::MATCH, 0, 0, 0, 0, -1});

    return outProg.ok;
}

struct Thread
{
    int pc = 0;
    int caps[MAX_CAPTURES];
};

static void addThread(const Program &prog, const std::string &text, size_t pos, Thread initial,
                      std::vector<Thread> &outThreads, std::vector<int> &visited, int gen,
                      std::vector<Thread> &workStack)
{
    workStack.clear();
    workStack.push_back(initial);

    while (!workStack.empty())
    {
        Thread t = workStack.back();
        workStack.pop_back();

        if (t.pc < 0 || t.pc >= static_cast<int>(prog.insts.size()))
            continue;
        if (visited[t.pc] == gen)
            continue;
        visited[t.pc] = gen;

        const Inst &inst = prog.insts[t.pc];
        switch (inst.op)
        {
        case InstOp::JMP:
            t.pc = inst.x;
            workStack.push_back(t);
            break;
        case InstOp::SPLIT: {
            Thread second = t;
            second.pc = inst.y;
            workStack.push_back(second);
            Thread first = t;
            first.pc = inst.x;
            workStack.push_back(first);
            break;
        }
        case InstOp::SAVE:
            if (inst.slot >= 0 && inst.slot < MAX_CAPTURES)
                t.caps[inst.slot] = static_cast<int>(pos);
            t.pc = t.pc + 1;
            workStack.push_back(t);
            break;
        case InstOp::BOL:
            if (pos == 0)
            {
                t.pc = t.pc + 1;
                workStack.push_back(t);
            }
            break;
        case InstOp::EOL:
            if (pos == text.size())
            {
                t.pc = t.pc + 1;
                workStack.push_back(t);
            }
            break;
        case InstOp::WORD_BOUND:
            if (isWordAt(text, static_cast<int>(pos) - 1) != isWordAt(text, static_cast<int>(pos)))
            {
                t.pc = t.pc + 1;
                workStack.push_back(t);
            }
            break;
        case InstOp::NON_WORD_BOUND:
            if (isWordAt(text, static_cast<int>(pos) - 1) == isWordAt(text, static_cast<int>(pos)))
            {
                t.pc = t.pc + 1;
                workStack.push_back(t);
            }
            break;
        default:
            outThreads.push_back(t);
            break;
        }
    }
}

static bool searchProgram(const Program &prog, const std::string &text, size_t startPos, int (&outCaps)[MAX_CAPTURES])
{
    std::vector<Thread> curr;
    std::vector<Thread> next;
    std::vector<Thread> workStack;
    std::vector<int> visited(prog.insts.size(), 0);
    int gen = 1;

    Thread init;
    init.pc = 0;
    std::memset(init.caps, -1, sizeof(init.caps));

    addThread(prog, text, startPos, init, curr, visited, gen++, workStack);

    bool hasMatch = false;
    std::memset(outCaps, -1, sizeof(outCaps));

    for (size_t pos = startPos; pos <= text.size(); ++pos)
    {
        if (curr.empty())
            break;

        int nextGen = gen++;
        next.clear();

        for (size_t ti = 0; ti < curr.size(); ++ti)
        {
            Thread t = curr[ti];
            const Inst &inst = prog.insts[t.pc];

            if (inst.op == InstOp::MATCH)
            {
                std::memcpy(outCaps, t.caps, sizeof(outCaps));
                hasMatch = true;
                // Stop processing lower-priority threads for this position while
                // preserving higher-priority threads already added to `next`.
                break;
            }

            if (pos == text.size())
                continue;

            uint8_t c = static_cast<uint8_t>(text[pos]);
            bool stepOk = false;
            switch (inst.op)
            {
            case InstOp::CHAR:
                stepOk = (c == inst.ch);
                break;
            case InstOp::ANY:
                stepOk = (c != '\n');
                break;
            case InstOp::ANY_BYTE:
                stepOk = true;
                break;
            case InstOp::CLASS:
                stepOk = prog.classes[inst.classIndex].test(c);
                break;
            default:
                break;
            }

            if (stepOk)
            {
                t.pc = t.pc + 1;
                addThread(prog, text, pos + 1, t, next, visited, nextGen, workStack);
            }
        }

        curr.swap(next);
    }

    return hasMatch;
}

static std::string expandReplacement(const std::string &fmt, const std::string &text, const int (&caps)[MAX_CAPTURES],
                                     int numGroups)
{
    std::string out;
    out.reserve(fmt.size());
    for (size_t i = 0; i < fmt.size(); ++i)
    {
        if (fmt[i] == '$' && i + 1 < fmt.size())
        {
            char next = fmt[i + 1];
            if (next == '$')
            {
                out.push_back('$');
                ++i;
                continue;
            }
            if (next == '&')
            {
                if (caps[0] >= 0 && caps[1] >= caps[0])
                    out.append(text, static_cast<size_t>(caps[0]), static_cast<size_t>(caps[1] - caps[0]));
                ++i;
                continue;
            }
            if (next >= '0' && next <= '9')
            {
                int grp = next - '0';
                if (grp <= numGroups && caps[grp * 2] >= 0 && caps[grp * 2 + 1] >= caps[grp * 2])
                {
                    out.append(text, static_cast<size_t>(caps[grp * 2]),
                               static_cast<size_t>(caps[grp * 2 + 1] - caps[grp * 2]));
                }
                ++i;
                continue;
            }
        }
        out.push_back(fmt[i]);
    }
    return out;
}

} // namespace

static VMValue regexTest(int argCount, VMValue *args)
{
    if (argCount != 2 || !args[0].isString() || !args[1].isString())
    {
        return nullptr;
    }
    std::string pattern = args[0].asString()->flatten();
    std::string text = args[1].asString()->flatten();

    Program prog;
    if (!compileRegex(pattern, prog))
    {
        return nullptr;
    }
    int caps[MAX_CAPTURES];
    return searchProgram(prog, text, 0, caps);
}

static VMValue regexMatch(int argCount, VMValue *args)
{
    if (argCount != 2 || !args[0].isString() || !args[1].isString())
    {
        return nullptr;
    }
    std::string pattern = args[0].asString()->flatten();
    std::string text = args[1].asString()->flatten();

    Program prog;
    if (!compileRegex(pattern, prog))
    {
        return nullptr;
    }

    int caps[MAX_CAPTURES];
    if (!searchProgram(prog, text, 0, caps))
    {
        return nullptr;
    }

    std::vector<VMValue> results;
    for (int g = 0; g <= prog.numGroups; ++g)
    {
        int start = caps[g * 2];
        int end = caps[g * 2 + 1];
        if (start >= 0 && end >= start)
        {
            results.push_back(text.substr(static_cast<size_t>(start), static_cast<size_t>(end - start)));
        }
        else
        {
            results.push_back(std::string(""));
        }
    }
    return new ObjList(results);
}

static VMValue regexReplace(int argCount, VMValue *args)
{
    if (argCount != 3 || !args[0].isString() || !args[1].isString() || !args[2].isString())
    {
        return nullptr;
    }
    std::string pattern = args[0].asString()->flatten();
    std::string text = args[1].asString()->flatten();
    std::string replacement = args[2].asString()->flatten();

    Program prog;
    if (!compileRegex(pattern, prog))
    {
        return nullptr;
    }

    std::string output;
    size_t lastEnd = 0;
    size_t searchPos = 0;
    int caps[MAX_CAPTURES];

    while (searchPos <= text.size() && searchProgram(prog, text, searchPos, caps))
    {
        size_t mStart = static_cast<size_t>(caps[0]);
        size_t mEnd = static_cast<size_t>(caps[1]);

        if (mStart > lastEnd)
            output.append(text, lastEnd, mStart - lastEnd);

        output.append(expandReplacement(replacement, text, caps, prog.numGroups));
        lastEnd = mEnd;

        if (mStart == mEnd)
        {
            if (mEnd < text.size())
            {
                output.push_back(text[mEnd]);
                lastEnd = mEnd + 1;
                searchPos = mEnd + 1;
            }
            else
            {
                break;
            }
        }
        else
        {
            searchPos = mEnd;
        }
    }

    if (lastEnd < text.size())
        output.append(text, lastEnd, text.size() - lastEnd);

    return output;
}

void registerAll(VM *vm)
{
    currentVM = vm;
    auto regexClass = new ObjClass("Regex");

    regexClass->statics["test"] = new ObjNative("test", 2, regexTest);
    regexClass->statics["match"] = new ObjNative("match", 2, regexMatch);
    regexClass->statics["replace"] = new ObjNative("replace", 3, regexReplace);

    vm->globals["Regex"] = regexClass;
}

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope)
{
    Symbol sym;
    sym.name = "Regex";
    sym.type = "class";
    sym.isConst = true;
    scope->define(sym);
}
#endif

} // namespace RegexModule
} // namespace StdLib
