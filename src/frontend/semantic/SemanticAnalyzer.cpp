#include "SemanticAnalyzer.h"

#include <algorithm>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "../../native/StdLib.h"
#include "../../utils/ErrorHandling.h"
#include "../lexer/Lexer.h"
#include "../module/ModuleLoader.h"
#include "../parser/Parser.h"
#include "../symbol/SymbolTable.h"

class SemanticVisitor : public ASTVisitor
{
  public:
    std::string currentFilename = "";
    std::unordered_set<std::string> *loadedModules = nullptr;

  private:
    enum class UseKind
    {
        Read,   // x
        Assign, // x = ..., x += ...
        Modify  // ++x, x++
    };

    // A reference to a name that was not declared yet when it was visited inside
    // a function body. Globals are looked up at call time, so such a reference is
    // valid as long as the name is a global by the end of the program.
    struct DeferredUse
    {
        std::string name;     // name as resolved in the namespace at the point of use
        std::string fallback; // global-namespace spelling, tried if `name` is not found
        std::string lexeme;   // name as written, for diagnostics
        UseKind kind;
        std::string file;
        int line;
        int column;
        int argc; // arguments of the call this name is the callee of, -1 if it is not one
    };

    SymbolTable *currentScope;
    SymbolTable *rootScope;
    int functionDepth = 0;
    bool nextFunctionIsMethod = false;
    // Functions declared directly in each open scope, to spot a name declared twice in one place.
    std::map<const SymbolTable *, std::set<std::string>> declaredFunctions;

    // What is known of a class, trait or interface: the instance methods its table holds once the VM
    // has run the declaration (true = abstract). `known` is false when something it is built from
    // could not be looked up, and then nothing is concluded from it.
    struct ClassInfo
    {
        bool isAbstract = false;
        bool known = true;
        std::map<std::string, bool> methods;
    };
    std::map<std::string, ClassInfo> classInfos;
    std::set<std::string> redeclaredClasses;

    // Every field, method and assigned property name in the program, and the `this.name` reads
    // to check against them once the whole program has been seen.
    struct ThisRead
    {
        std::string name;
        std::string file;
        int line;
        int column;
    };
    std::set<std::string> propertyNames;
    std::vector<ThisRead> thisReads;

    // Set while the methods of a class are visited.
    const ClassInfo *currentParentInfo = nullptr;
    std::string currentParentName;
    bool currentClassHasParent = false;
    bool currentClassKnown = true;
    bool inClassBody = false;
    std::vector<DeferredUse> deferredUses;
    std::string currentNamespace = "";
    std::map<std::string, std::string> useAliases;

    std::string resolveName(const std::string &name)
    {
        if (useAliases.find(name) != useAliases.end())
        {
            return useAliases[name];
        }
        if (!currentNamespace.empty() && name.find('.') == std::string::npos)
        {
            // Check if it exists in current namespace
            std::string fullPath = currentNamespace + "." + name;
            if (currentScope->resolve(fullPath))
                return fullPath;

            // Fallback to global if it doesn't exist in namespace but exists in root
            if (currentScope->resolve(name))
                return name;

            return fullPath; // Default to namespace for error reporting
        }
        return name;
    }

    void error(const std::string &message, int line, int column, const std::string &file)
    {
        Diagnostic diagnostic;
        diagnostic.severity = Severity::Error;
        diagnostic.message = message;
        diagnostic.file = file;
        diagnostic.line = line;
        diagnostic.column = column;
        ErrorHandling::report(diagnostic);
    }

    void error(const std::string &message, int line, int column)
    {
        error(message, line, column, currentFilename);
    }

    void warn(const std::string &code, const std::string &message, int line, int column)
    {
        warn(code, message, line, column, currentFilename);
    }

    void warn(const std::string &code, const std::string &message, int line, int column, const std::string &file)
    {
        Diagnostic diagnostic;
        diagnostic.severity = Severity::Warning;
        diagnostic.code = code;
        diagnostic.message = message;
        diagnostic.file = file;
        diagnostic.line = line;
        diagnostic.column = column;
        ErrorHandling::report(diagnostic);
    }

    // True if control can never continue past `stmt`.
    static bool alwaysExits(const StmtNode *stmt)
    {
        if (!stmt)
            return false;
        if (dynamic_cast<const ReturnStmt *>(stmt) || dynamic_cast<const BreakStmt *>(stmt) ||
            dynamic_cast<const ContinueStmt *>(stmt))
            return true;
        if (auto *block = dynamic_cast<const BlockStmt *>(stmt))
        {
            for (const StmtNode *inner : block->statements)
                if (alwaysExits(inner))
                    return true;
            return false;
        }
        if (auto *ifStmt = dynamic_cast<const IfStmt *>(stmt))
            return ifStmt->elseBranch && alwaysExits(ifStmt->thenBranch) && alwaysExits(ifStmt->elseBranch);
        return false;
    }

    // Warns about the first statement of a list that follows one that always exits.
    template <typename T> void checkReachable(const std::vector<T *> &statements)
    {
        bool exited = false;
        for (const T *node : statements)
        {
            if (!node)
                continue;
            if (exited)
            {
                if (node->line > 0)
                    warn("W0003", "Unreachable code", node->line, node->column);
                return;
            }
            if (alwaysExits(dynamic_cast<const StmtNode *>(node)))
                exited = true;
        }
    }

    void checkDuplicateParameters(const std::vector<Parameter> &params)
    {
        std::set<std::string> seen;
        for (const auto &param : params)
        {
            if (!seen.insert(param.name).second)
                warn("W0004", "Duplicate parameter '" + param.name + "'", param.line, param.column);
        }
    }

    // `if (a = 1)` is nearly always a typo for `==`. The parser keeps no node for parentheses, so
    // the assignment counts as written directly in the condition only if its target sits right
    // behind the condition's own '('; `if ((a = f()))` is the usual way to say "on purpose".
    void checkAssignmentInCondition(const ExprNode *condition, const Token &leftParen)
    {
        auto *assignment = dynamic_cast<const AssignExpr *>(condition);
        if (!assignment || assignment->name.line != leftParen.line ||
            assignment->name.column != leftParen.column + 1)
            return;
        warn("W0008", "Assignment used as a condition; did you mean '=='?", assignment->assign.line,
             assignment->assign.column);
    }

    const ClassInfo *findClass(const std::string &name)
    {
        auto it = classInfos.find(resolveName(name));
        return it == classInfos.end() ? nullptr : &it->second;
    }

    ClassInfo &registerClass(const std::string &key, ClassInfo info)
    {
        if (classInfos.count(key))
            redeclaredClasses.insert(key);
        return classInfos[key] = std::move(info);
    }

    // The instance methods a class ends up with after its statement has run: the parent's, then those
    // of every `implements` entry (which replace them), then its own; a class without a parent that
    // has no `init` of its own gets an empty one from the compiler.
    ClassInfo buildClassInfo(const ClassNode *node)
    {
        ClassInfo info;
        info.isAbstract = node->isAbstract;
        if (!node->parentName.empty())
        {
            const ClassInfo *parent = findClass(node->parentName);
            if (parent && parent->known)
                info.methods = parent->methods;
            else
                info.known = false;
        }
        for (const auto &name : node->interfaceNames)
        {
            const ClassInfo *mixin = findClass(name);
            if (mixin && mixin->known)
            {
                for (const auto &method : mixin->methods)
                    info.methods[method.first] = method.second;
            }
            else
            {
                info.known = false;
            }
        }
        bool hasInit = false;
        for (const FunctionNode *method : node->methods)
        {
            if (method->isStatic)
                continue;
            info.methods[method->name] = method->isAbstract;
            if (method->name == "init")
                hasInit = true;
        }
        if (!hasInit && node->parentName.empty())
            info.methods["init"] = false;
        return info;
    }

    // A trait or interface contributes its own methods; a parent interface listed after `<` is not
    // merged in by the VM.
    void registerMixin(const std::string &key, const std::vector<FunctionNode *> &methods)
    {
        ClassInfo info;
        for (const FunctionNode *method : methods)
        {
            info.methods[method->name] = method->isAbstract;
            propertyNames.insert(method->name);
        }
        registerClass(key, info);
    }

    // `Name(...)` on a class that cannot be instantiated fails when it runs.
    void checkInstantiation(const Symbol *symbol, const std::string &lexeme, int argc, const std::string &file,
                            int line, int column)
    {
        if (!symbol || argc < 0 || symbol->type != "class" || redeclaredClasses.count(symbol->name))
            return;
        auto it = classInfos.find(symbol->name);
        if (it == classInfos.end() || !it->second.known)
            return;
        const ClassInfo &info = it->second;
        if (info.isAbstract)
        {
            error("Cannot instantiate abstract class '" + lexeme + "'", line, column, file);
            return;
        }
        for (const auto &method : info.methods)
        {
            if (method.second)
            {
                error("Cannot instantiate class '" + lexeme + "' because abstract method '" + method.first +
                          "' is not implemented",
                      line, column, file);
                return;
            }
        }
    }

    void pushScope()
    {
        currentScope = new SymbolTable(currentScope);
    }

    // Leaves the current scope, warning about the variables and parameters in it that were
    // declared but never referenced. A name starting with '_' opts out.
    void popScope()
    {
        std::vector<const Symbol *> unused;
        for (const auto &entry : currentScope->getSymbols())
        {
            const Symbol &symbol = entry.second;
            if (symbol.checkUnused && !symbol.used)
                unused.push_back(&symbol);
        }
        std::sort(unused.begin(), unused.end(), [](const Symbol *a, const Symbol *b) {
            return a->line != b->line ? a->line < b->line : a->column < b->column;
        });
        for (const Symbol *symbol : unused)
        {
            bool isParameter = symbol->type == "parameter";
            warn(isParameter ? "W0002" : "W0001",
                 std::string(isParameter ? "Unused parameter '" : "Unused variable '") + symbol->name +
                     "' (prefix it with '_' to silence this warning)",
                 symbol->line, symbol->column);
        }

        declaredFunctions.erase(currentScope);
        SymbolTable *old = currentScope;
        currentScope = currentScope->getParent();
        delete old;
    }

    void reportUse(const Symbol *symbol, const std::string &lexeme, UseKind kind, const std::string &file, int line,
                   int column)
    {
        if (!symbol)
        {
            error("Undefined variable '" + lexeme + "'", line, column, file);
        }
        else if (symbol->isConst && kind == UseKind::Assign)
        {
            error("Cannot assign to const variable '" + lexeme + "'", line, column, file);
        }
        else if (symbol->isConst && kind == UseKind::Modify)
        {
            error("Cannot modify const variable '" + lexeme + "'", line, column, file);
        }
    }

    // A call that passes a number of arguments the function cannot take fails when it runs.
    void checkArity(const Symbol *symbol, const std::string &lexeme, int argc, const std::string &file, int line,
                    int column)
    {
        if (!symbol || argc < 0 || symbol->type != "function" || symbol->minArgs < 0)
            return;
        if (argc >= symbol->minArgs && argc <= symbol->maxArgs)
            return;
        auto count = [](int n) { return std::to_string(n) + (n == 1 ? " argument" : " arguments"); };
        std::string expected = symbol->minArgs == symbol->maxArgs
                                   ? count(symbol->minArgs)
                                   : std::to_string(symbol->minArgs) + "-" + count(symbol->maxArgs);
        error("Function '" + lexeme + "' expects " + expected + " but got " + std::to_string(argc), line, column,
              file);
    }

    void checkUse(const Token &token, UseKind kind, int argc = -1)
    {
        const std::string &lexeme = token.lexeme;
        std::string name = resolveName(lexeme);
        Symbol *symbol = currentScope->resolve(name);
        if (symbol)
            symbol->used = true;
        if (!symbol && functionDepth > 0)
        {
            bool namespaced =
                !useAliases.count(lexeme) && !currentNamespace.empty() && lexeme.find('.') == std::string::npos;
            deferredUses.push_back(
                {name, namespaced ? lexeme : name, lexeme, kind, currentFilename, token.line, token.column, argc});
            return;
        }
        reportUse(symbol, lexeme, kind, currentFilename, token.line, token.column);
        checkArity(symbol, lexeme, argc, currentFilename, token.line, token.column);
        checkInstantiation(symbol, lexeme, argc, currentFilename, token.line, token.column);
    }

  public:
    SemanticVisitor(SymbolTable *scope) : currentScope(scope), rootScope(scope)
    {
        StdLib::registerSymbols(currentScope);
    }

    // Resolves the references deferred by checkUse() now that every global of
    // the program (including loaded modules) has been declared.
    void finish()
    {
        for (const auto &use : deferredUses)
        {
            Symbol *symbol = rootScope->resolve(use.name);
            if (!symbol && use.fallback != use.name)
                symbol = rootScope->resolve(use.fallback);
            reportUse(symbol, use.lexeme, use.kind, use.file, use.line, use.column);
            checkArity(symbol, use.lexeme, use.argc, use.file, use.line, use.column);
            checkInstantiation(symbol, use.lexeme, use.argc, use.file, use.line, use.column);
        }
        deferredUses.clear();

        for (const auto &read : thisReads)
        {
            // `then` is provided by the VM on promise instances.
            if (!propertyNames.count(read.name) && read.name != "then")
                warn("W0011", "Property '" + read.name + "' is never declared or assigned anywhere in the program",
                     read.line, read.column, read.file);
        }
        thisReads.clear();
    }

    ~SemanticVisitor()
    {
        // Parent scopes are deleted by the owner of the root SymbolTable
    }

    void visit(ProgramNode *node) override
    {
        checkReachable(node->declarations);
        for (auto &decl : node->declarations)
        {
            decl->accept(this);
        }
    }

    void visit(BinaryExpr *node) override
    {
        node->left->accept(this);
        node->right->accept(this);
    }

    void visit(LiteralExpr *node) override
    {
    }

    void visit(VariableExpr *node) override
    {
        checkUse(node->name, UseKind::Read);
    }

    void visit(AssignExpr *node) override
    {
        node->value->accept(this);
        checkUse(node->name, UseKind::Assign);
    }

    void visit(CompoundAssignExpr *node) override
    {
        node->value->accept(this);
        checkUse(node->name, UseKind::Assign);
    }

    void visit(ParenExprNode *node) override
    {
        node->expr->accept(this);
    }

    void visit(UnaryExpr *node) override
    {
        if (node->op.type == TokenType::PLUS_PLUS || node->op.type == TokenType::MINUS_MINUS)
        {
            VariableExpr *var = dynamic_cast<VariableExpr *>(node->right);
            if (!var)
            {
                error("Invalid prefix expression target", node->op.line, node->op.column);
                return;
            }
            checkUse(var->name, UseKind::Modify);
            return;
        }
        node->right->accept(this);
    }

    void visit(PostfixExpr *node) override
    {
        checkUse(node->name, UseKind::Modify);
    }

    void visit(TernaryExpr *node) override
    {
        node->condition->accept(this);
        node->thenBranch->accept(this);
        node->elseBranch->accept(this);
    }

    void visit(ListExpr *node) override
    {
        for (auto *el : node->elements)
        {
            el->accept(this);
        }
    }

    void visit(IndexGetExpr *node) override
    {
        node->object->accept(this);
        node->index->accept(this);
    }

    void visit(IndexSetExpr *node) override
    {
        node->object->accept(this);
        node->index->accept(this);
        node->value->accept(this);
    }

    void visit(ThisExpr *node) override
    {
        Symbol *symbol = currentScope->resolve("this");
        if (!symbol)
        {
            error("'this' can only be used inside a method", node->keyword.line, node->keyword.column);
        }
    }

    void visit(SuperExpr *node) override
    {
        Symbol *symbol = currentScope->resolve("this");
        if (!symbol)
        {
            error("'super' can only be used inside a method", node->keyword.line, node->keyword.column);
            return;
        }
        if (inClassBody && !currentClassHasParent)
        {
            error("'super' cannot be used in a class that has no parent", node->keyword.line, node->keyword.column);
            return;
        }
        if (currentParentInfo && currentParentInfo->known && !currentParentInfo->methods.count(node->method.lexeme))
        {
            error("Superclass '" + currentParentName + "' has no method '" + node->method.lexeme + "'",
                  node->method.line, node->method.column);
        }
    }

    void visit(GetExpr *node) override
    {
        node->object->accept(this);
        if (dynamic_cast<ThisExpr *>(node->object) && currentClassKnown)
            thisReads.push_back({node->name.lexeme, currentFilename, node->name.line, node->name.column});
    }

    void visit(SetExpr *node) override
    {
        propertyNames.insert(node->name.lexeme);
        node->object->accept(this);
        node->value->accept(this);
    }

    void visit(CallExpr *node) override
    {
        if (auto *callee = dynamic_cast<VariableExpr *>(node->callee))
            checkUse(callee->name, UseKind::Read, static_cast<int>(node->arguments.size()));
        else
            node->callee->accept(this);
        for (auto &arg : node->arguments)
        {
            arg->accept(this);
        }
    }

    void visit(ExpressionStmt *node) override
    {
        node->expression->accept(this);
    }

    void visit(VarStmt *node) override
    {
        if (node->initializer)
        {
            node->initializer->accept(this);
        }

        std::string actualName = node->name.lexeme;
        if (!currentNamespace.empty() && currentScope->getParent() == nullptr)
        {
            actualName = currentNamespace + "." + actualName;
        }

        Symbol symbol;
        symbol.name = actualName;
        symbol.type = "variable";
        symbol.isConst = node->isConst;
        symbol.line = node->name.line;
        symbol.column = node->name.column;
        symbol.checkUnused = currentScope->getParent() != nullptr && node->name.lexeme[0] != '_';

        if (!currentScope->define(symbol))
        {
            error("Variable '" + actualName + "' already defined in this scope", node->name.line, node->name.column);
        }
    }

    void visit(BlockStmt *node) override
    {
        checkReachable(node->statements);
        pushScope();
        for (auto &stmt : node->statements)
        {
            stmt->accept(this);
        }
        popScope();
    }

    void visit(IfStmt *node) override
    {
        checkAssignmentInCondition(node->condition, node->leftParen);
        node->condition->accept(this);
        node->thenBranch->accept(this);
        if (node->elseBranch)
            node->elseBranch->accept(this);
    }

    void visit(WhileStmt *node) override
    {
        checkAssignmentInCondition(node->condition, node->leftParen);
        node->condition->accept(this);
        node->body->accept(this);
    }

    void visit(DoWhileStmt *node) override
    {
        checkAssignmentInCondition(node->condition, node->leftParen);
        node->body->accept(this);
        node->condition->accept(this);
    }

    void visit(ReturnStmt *node) override
    {
        if (node->value)
            node->value->accept(this);
    }

    void visit(BreakStmt *node) override
    {
    }
    void visit(ContinueStmt *node) override
    {
    }

    void visit(ForStmt *node) override
    {
        // The loop header (e.g. `let i`) lives in its own scope, matching
        // BytecodeCompiler::visit(ForStmt) which calls beginScope()/endScope().
        pushScope();
        if (node->initializer)
            node->initializer->accept(this);
        if (node->condition)
            node->condition->accept(this);
        if (node->increment)
            node->increment->accept(this);
        node->body->accept(this);
        popScope();
    }

    void visit(ForeachStmt *node) override
    {
        node->iterable->accept(this);
        pushScope();
        Symbol symbol;
        symbol.name = node->name.lexeme;
        symbol.type = "variable";
        symbol.isConst = false;
        symbol.line = node->name.line;
        symbol.column = node->name.column;
        symbol.checkUnused = node->name.lexeme[0] != '_';
        currentScope->define(symbol);
        node->body->accept(this);
        popScope();
    }

    void visit(SwitchStmt *node) override
    {
        node->expression->accept(this);
        std::set<std::string> seenValues;
        for (auto &caseClause : node->cases)
        {
            const Token &keyword = caseClause.keywordCaseOrDefault;
            if (auto *literal = dynamic_cast<const LiteralExpr *>(caseClause.value))
            {
                // Only literals are compared: the first matching case wins, so a repeated one
                // can never run.
                std::string key = std::to_string(static_cast<int>(literal->value.type)) + ":" + literal->value.lexeme;
                if (!seenValues.insert(key).second)
                    warn("W0007", "Duplicate case value " + literal->value.lexeme, keyword.line, keyword.column);
            }
            if (caseClause.value)
                caseClause.value->accept(this);
            checkReachable(caseClause.body);
            for (auto &stmt : caseClause.body)
                stmt->accept(this);
        }
    }

    void visit(UsingStmt *node) override
    {
        pushScope();
        node->declaration->accept(this);
        if (auto *resource = dynamic_cast<VarStmt *>(node->declaration))
        {
            // Disposed by the `using` statement itself, so it counts as used.
            if (Symbol *symbol = currentScope->resolve(resource->name.lexeme))
                symbol->used = true;
        }
        node->body->accept(this);
        popScope();
    }

    void visit(LambdaExpr *node) override
    {
        checkDuplicateParameters(node->params);
        ++functionDepth;
        pushScope();
        for (const auto &param : node->params)
        {
            if (param.defaultValue)
            {
                param.defaultValue->accept(this);
            }
            Symbol symbol;
            symbol.name = param.name;
            symbol.type = "parameter";
            symbol.isConst = false;
            symbol.line = param.line;
            symbol.column = param.column;
            currentScope->define(symbol);
        }
        checkReachable(node->body);
        for (auto &stmt : node->body)
            stmt->accept(this);
        popScope();
        --functionDepth;
    }

    void visit(FunctionNode *node) override
    {
        // A method may override or implement something, so its signature is not ours to change.
        bool isMethod = nextFunctionIsMethod;
        nextFunctionIsMethod = false;
        bool checkParams = !isMethod && !node->isAbstract && !node->body.empty();
        checkDuplicateParameters(node->params);

        std::string actualName = node->name;
        if (!currentNamespace.empty() && node->name != "init" && currentScope->getParent() == nullptr)
        {
            actualName = currentNamespace + "." + actualName;
        }

        Symbol functionSymbol;
        functionSymbol.name = actualName;
        functionSymbol.type = "function";
        functionSymbol.isConst = true;
        functionSymbol.line = node->nameToken.line;
        functionSymbol.column = node->nameToken.column;
        if (!isMethod)
        {
            int maxArgs = static_cast<int>(node->params.size());
            int minArgs = maxArgs;
            for (auto it = node->params.rbegin(); it != node->params.rend() && it->defaultValue; ++it)
                minArgs--;
            functionSymbol.minArgs = minArgs;
            functionSymbol.maxArgs = maxArgs;
        }
        // Running a `fn` statement defines a global, wherever the statement is (a function
        // declared inside another one is callable from anywhere once that one has run), so
        // only methods stay in the scope around them.
        SymbolTable *declarationScope = isMethod ? currentScope : rootScope;
        if (!isMethod && !declaredFunctions[currentScope].insert(actualName).second)
        {
            warn("W0009", "Function '" + actualName + "' is already declared in this scope; this declaration replaces it",
                 node->nameToken.line, node->nameToken.column);
        }
        if (!declarationScope->define(functionSymbol))
        {
            // Declared more than once: which declaration a call reaches depends on when it
            // runs, so stop checking calls to this name.
            if (Symbol *existing = declarationScope->resolve(actualName))
                existing->minArgs = existing->maxArgs = -1;
        }

        ++functionDepth;
        pushScope();
        for (const auto &param : node->params)
        {
            if (param.defaultValue)
            {
                param.defaultValue->accept(this);
            }
            Symbol paramSymbol;
            paramSymbol.name = param.name;
            paramSymbol.type = "parameter";
            paramSymbol.line = param.line;
            paramSymbol.column = param.column;
            paramSymbol.checkUnused = checkParams && param.name[0] != '_';
            currentScope->define(paramSymbol);
        }
        checkReachable(node->body);
        for (auto &stmt : node->body)
            stmt->accept(this);
        popScope();
        --functionDepth;
    }

    void visit(FieldDeclNode *node) override
    {
        Symbol fieldSymbol;
        fieldSymbol.name = node->name;
        fieldSymbol.type = "field";
        fieldSymbol.isConst = node->isConst;
        currentScope->define(fieldSymbol);
        if (node->initializer)
            node->initializer->accept(this);
    }

    void visit(ClassNode *node) override
    {
        std::string actualName = node->name;
        if (!currentNamespace.empty())
        {
            actualName = currentNamespace + "." + actualName;
        }

        Symbol classSymbol;
        classSymbol.name = actualName;
        classSymbol.type = "class";
        classSymbol.isConst = true;
        currentScope->define(classSymbol);

        // Running the class statement looks up the parent and everything it implements.
        if (!node->parentName.empty())
            checkUse(node->parentNameToken, UseKind::Read);
        for (const Token &token : node->interfaceTokens)
            checkUse(token, UseKind::Read);

        const ClassInfo *parentInfo = node->parentName.empty() ? nullptr : findClass(node->parentName);
        ClassInfo &info = registerClass(actualName, buildClassInfo(node));
        for (const auto &field : node->fields)
            propertyNames.insert(field->name);
        for (const auto &method : node->methods)
            propertyNames.insert(method->name);
        if (info.known && !info.isAbstract)
        {
            std::string missing;
            for (const auto &method : info.methods)
            {
                if (method.second)
                    missing += (missing.empty() ? "" : ", ") + method.first;
            }
            if (!missing.empty())
            {
                warn("W0010", "Class '" + node->name + "' does not implement abstract method(s) " + missing +
                                  "; it cannot be instantiated",
                     node->nameToken.line, node->nameToken.column);
            }
        }

        const ClassInfo *savedParentInfo = currentParentInfo;
        std::string savedParentName = currentParentName;
        bool savedHasParent = currentClassHasParent;
        bool savedKnown = currentClassKnown;
        bool savedInClass = inClassBody;
        inClassBody = true;
        currentParentInfo = parentInfo;
        currentParentName = node->parentName;
        currentClassHasParent = !node->parentName.empty();
        currentClassKnown = info.known;

        pushScope();
        Symbol thisSymbol;
        thisSymbol.name = "this";
        thisSymbol.type = "instance";
        thisSymbol.isConst = true;
        currentScope->define(thisSymbol);

        std::set<std::string> seenFields;
        for (auto &field : node->fields)
        {
            std::string key = (field->isStatic ? "static " : "") + field->name;
            if (!seenFields.insert(key).second)
                warn("W0006", "Duplicate field '" + field->name + "' in class '" + node->name + "'",
                     field->nameToken.line, field->nameToken.column);
            field->accept(this);
        }
        std::set<std::string> seenMethods;
        for (auto &method : node->methods)
        {
            std::string key = (method->isStatic ? "static " : "") + method->name;
            if (!seenMethods.insert(key).second)
                warn("W0005", "Duplicate method '" + method->name + "' in class '" + node->name + "'",
                     method->nameToken.line, method->nameToken.column);
            nextFunctionIsMethod = true;
            method->accept(this);
        }
        popScope();

        currentParentInfo = savedParentInfo;
        currentParentName = savedParentName;
        currentClassHasParent = savedHasParent;
        currentClassKnown = savedKnown;
        inClassBody = savedInClass;
    }

    void visit(InterfaceNode *node) override
    {
        std::string actualName = node->name;
        if (!currentNamespace.empty())
            actualName = currentNamespace + "." + actualName;

        Symbol ifaceSymbol;
        ifaceSymbol.name = actualName;
        ifaceSymbol.type = "interface";
        ifaceSymbol.isConst = true;
        currentScope->define(ifaceSymbol);
        registerMixin(actualName, node->methods);

        pushScope();
        Symbol thisSymbol;
        thisSymbol.name = "this";
        thisSymbol.type = "instance";
        thisSymbol.isConst = true;
        currentScope->define(thisSymbol);

        for (auto &method : node->methods)
        {
            nextFunctionIsMethod = true;
            method->accept(this);
        }

        popScope();
    }

    void visit(TraitNode *node) override
    {
        std::string actualName = node->name;
        if (!currentNamespace.empty())
            actualName = currentNamespace + "." + actualName;

        Symbol traitSymbol;
        traitSymbol.name = actualName;
        traitSymbol.type = "trait";
        traitSymbol.isConst = true;
        currentScope->define(traitSymbol);
        registerMixin(actualName, node->methods);

        pushScope();
        Symbol thisSymbol;
        thisSymbol.name = "this";
        thisSymbol.type = "instance";
        thisSymbol.isConst = true;
        currentScope->define(thisSymbol);

        for (auto &method : node->methods)
        {
            nextFunctionIsMethod = true;
            method->accept(this);
        }

        popScope();
    }

    void visit(StaticGetExpr *node) override
    {
    }
    void visit(StaticCallExpr *node) override
    {
        for (auto &arg : node->arguments)
            arg->accept(this);
    }
    void visit(StaticSetExpr *node) override
    {
        node->value->accept(this);
    }

    void loadModuleFile(const Token &token)
    {
        const std::string &filename = token.lexeme;
        std::unordered_set<std::string> localModules;
        auto &modules = loadedModules ? *loadedModules : localModules;
        ModuleLoadResult result = ModuleLoader().load(filename, currentFilename, modules);
        if (!result.ok)
        {
            error(result.error.empty() ? ("Could not load module '" + filename + "'") : result.error, token.line,
                  token.column);
            return;
        }
        if (result.alreadyLoaded || !result.ast)
        {
            return;
        }

        std::string previousFilename = currentFilename;
        std::string previousNamespace = currentNamespace;
        std::map<std::string, std::string> previousUseAliases = useAliases;
        SymbolTable *previousScope = currentScope;
        int previousFunctionDepth = functionDepth;
        bool previousNextIsMethod = nextFunctionIsMethod;
        currentFilename = result.canonicalPath;
        // At run time the top level of a loaded module defines globals, wherever the load or
        // import statement is, so analyse it in the global scope and not in the scope (maybe a
        // function's) it appears in.
        currentScope = rootScope;
        functionDepth = 0;
        nextFunctionIsMethod = false;
        result.ast->accept(this);
        delete result.ast;
        currentScope = previousScope;
        functionDepth = previousFunctionDepth;
        nextFunctionIsMethod = previousNextIsMethod;
        currentFilename = previousFilename;
        currentNamespace = previousNamespace;
        useAliases = previousUseAliases;
    }

    void visit(LoadStmt *node) override
    {
        loadModuleFile(node->filename);
    }

    void visit(ImportStmt *node) override
    {
        loadModuleFile(node->filename);
    }

    void visit(DictExpr *node) override
    {
        for (auto &pair : node->elements)
        {
            pair.first->accept(this);
            pair.second->accept(this);
        }
    }

    void visit(NamespaceStmt *node) override
    {
        this->currentNamespace = node->name.lexeme;
    }

    void visit(UseStmt *node) override
    {
        this->useAliases[node->alias.lexeme] = node->name.lexeme;
    }
};

SymbolTable *SemanticAnalyzer::analyze(ASTNode *ast)
{
    if (!ast)
        return nullptr;
    SymbolTable *globals = new SymbolTable();
    std::unordered_set<std::string> loadedModules;
    SemanticVisitor visitor(globals);
    for (const auto &name : extraGlobals)
    {
        if (!globals->resolve(name))
        {
            Symbol sym;
            sym.name = name;
            sym.type = "any";
            sym.isConst = false;
            globals->define(sym);
        }
    }
    visitor.currentFilename = this->currentFilename;
    visitor.loadedModules = &loadedModules;
    ast->accept(&visitor);
    visitor.finish();
    return globals;
}
