#ifndef SEMANTIC_ANALYZER_H
#define SEMANTIC_ANALYZER_H

#include <string>
#include <vector>

#include "../ast/AST.h"
#include "../symbol/SymbolTable.h"

class SemanticAnalyzer
{
  public:
    std::string currentFilename;
    std::vector<std::string> extraGlobals;
    SymbolTable *analyze(ASTNode *ast);
};

#endif // SEMANTIC_ANALYZER_H
