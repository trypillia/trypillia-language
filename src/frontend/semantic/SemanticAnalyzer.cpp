#include "SemanticAnalyzer.h"

#include <iostream>
#include <map>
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
    };

    SymbolTable *currentScope;
    SymbolTable *rootScope;
    int functionDepth = 0;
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

    void checkUse(const Token &token, UseKind kind)
    {
        const std::string &lexeme = token.lexeme;
        std::string name = resolveName(lexeme);
        Symbol *symbol = currentScope->resolve(name);
        if (!symbol && functionDepth > 0)
        {
            bool namespaced =
                !useAliases.count(lexeme) && !currentNamespace.empty() && lexeme.find('.') == std::string::npos;
            deferredUses.push_back(
                {name, namespaced ? lexeme : name, lexeme, kind, currentFilename, token.line, token.column});
            return;
        }
        reportUse(symbol, lexeme, kind, currentFilename, token.line, token.column);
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
        }
        deferredUses.clear();
    }

    ~SemanticVisitor()
    {
        // Parent scopes are deleted by the owner of the root SymbolTable
    }

    void visit(ProgramNode *node) override
    {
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
        }
    }

    void visit(GetExpr *node) override
    {
        node->object->accept(this);
    }

    void visit(SetExpr *node) override
    {
        node->object->accept(this);
        node->value->accept(this);
    }

    void visit(CallExpr *node) override
    {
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

        if (!currentScope->define(symbol))
        {
            error("Variable '" + actualName + "' already defined in this scope", node->name.line, node->name.column);
        }
    }

    void visit(BlockStmt *node) override
    {
        SymbolTable *enclosingScope = currentScope;
        currentScope = new SymbolTable(enclosingScope);
        for (auto &stmt : node->statements)
        {
            stmt->accept(this);
        }
        SymbolTable *previous = currentScope;
        currentScope = currentScope->getParent();
        delete previous;
    }

    void visit(IfStmt *node) override
    {
        node->condition->accept(this);
        node->thenBranch->accept(this);
        if (node->elseBranch)
            node->elseBranch->accept(this);
    }

    void visit(WhileStmt *node) override
    {
        node->condition->accept(this);
        node->body->accept(this);
    }

    void visit(DoWhileStmt *node) override
    {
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
        currentScope = new SymbolTable(currentScope);
        if (node->initializer)
            node->initializer->accept(this);
        if (node->condition)
            node->condition->accept(this);
        if (node->increment)
            node->increment->accept(this);
        node->body->accept(this);
        SymbolTable *old = currentScope;
        currentScope = currentScope->getParent();
        delete old;
    }

    void visit(ForeachStmt *node) override
    {
        node->iterable->accept(this);
        currentScope = new SymbolTable(currentScope);
        Symbol symbol;
        symbol.name = node->name.lexeme;
        symbol.type = "variable";
        symbol.isConst = false;
        currentScope->define(symbol);
        node->body->accept(this);
        SymbolTable *old = currentScope;
        currentScope = currentScope->getParent();
        delete old;
    }

    void visit(SwitchStmt *node) override
    {
        node->expression->accept(this);
        for (auto &caseClause : node->cases)
        {
            if (caseClause.value)
                caseClause.value->accept(this);
            for (auto &stmt : caseClause.body)
                stmt->accept(this);
        }
    }

    void visit(UsingStmt *node) override
    {
        currentScope = new SymbolTable(currentScope);
        node->declaration->accept(this);
        node->body->accept(this);
        SymbolTable *old = currentScope;
        currentScope = currentScope->getParent();
        delete old;
    }

    void visit(LambdaExpr *node) override
    {
        ++functionDepth;
        currentScope = new SymbolTable(currentScope);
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
            currentScope->define(symbol);
        }
        for (auto &stmt : node->body)
            stmt->accept(this);
        SymbolTable *old = currentScope;
        currentScope = currentScope->getParent();
        delete old;
        --functionDepth;
    }

    void visit(FunctionNode *node) override
    {
        std::string actualName = node->name;
        if (!currentNamespace.empty() && node->name != "init" && currentScope->getParent() == nullptr)
        {
            actualName = currentNamespace + "." + actualName;
        }

        Symbol functionSymbol;
        functionSymbol.name = actualName;
        functionSymbol.type = "function";
        functionSymbol.isConst = true;
        currentScope->define(functionSymbol);

        ++functionDepth;
        currentScope = new SymbolTable(currentScope);
        for (const auto &param : node->params)
        {
            if (param.defaultValue)
            {
                param.defaultValue->accept(this);
            }
            Symbol paramSymbol;
            paramSymbol.name = param.name;
            paramSymbol.type = "parameter";
            currentScope->define(paramSymbol);
        }
        for (auto &stmt : node->body)
            stmt->accept(this);
        SymbolTable *old = currentScope;
        currentScope = currentScope->getParent();
        delete old;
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

        currentScope = new SymbolTable(currentScope);
        Symbol thisSymbol;
        thisSymbol.name = "this";
        thisSymbol.type = "instance";
        thisSymbol.isConst = true;
        currentScope->define(thisSymbol);

        for (auto &field : node->fields)
            field->accept(this);
        for (auto &method : node->methods)
            method->accept(this);
        SymbolTable *old = currentScope;
        currentScope = currentScope->getParent();
        delete old;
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

        currentScope = new SymbolTable(currentScope);
        Symbol thisSymbol;
        thisSymbol.name = "this";
        thisSymbol.type = "instance";
        thisSymbol.isConst = true;
        currentScope->define(thisSymbol);

        for (auto &method : node->methods)
            method->accept(this);

        SymbolTable *old = currentScope;
        currentScope = currentScope->getParent();
        delete old;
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

        currentScope = new SymbolTable(currentScope);
        Symbol thisSymbol;
        thisSymbol.name = "this";
        thisSymbol.type = "instance";
        thisSymbol.isConst = true;
        currentScope->define(thisSymbol);

        for (auto &method : node->methods)
            method->accept(this);

        SymbolTable *old = currentScope;
        currentScope = currentScope->getParent();
        delete old;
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
        currentFilename = result.canonicalPath;
        result.ast->accept(this);
        delete result.ast;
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
