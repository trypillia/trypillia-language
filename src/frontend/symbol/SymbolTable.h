#ifndef SYMBOL_TABLE_H
#define SYMBOL_TABLE_H

#include <string>
#include <unordered_map>

class Symbol
{
  public:
    std::string name;
    std::string type;
    bool isConst = false;

    // Where the symbol was declared (1-based, 0 = unknown) and whether it has been
    // referenced, so that unused declarations can be reported.
    int line = 0;
    int column = 0;
    bool used = false;
    bool checkUnused = false;

    // For a function whose declaration is known exactly: how many arguments a call may pass.
    // -1 when unknown.
    int minArgs = -1;
    int maxArgs = -1;
};

class SymbolTable
{
  private:
    std::unordered_map<std::string, Symbol> symbols;
    SymbolTable *parent;

  public:
    SymbolTable(SymbolTable *parent = nullptr);

    bool define(const Symbol &symbol);

    Symbol *resolve(const std::string &name);

    SymbolTable *getParent() const;

    const std::unordered_map<std::string, Symbol> &getSymbols() const;
};

#endif // SYMBOL_TABLE_H
