#ifndef MODULE_LOADER_H
#define MODULE_LOADER_H

#include <string>
#include <unordered_set>

#include "../ast/AST.h"

struct ModuleLoadResult
{
    bool ok = false;
    bool alreadyLoaded = false;
    std::string canonicalPath;
    std::string source;
    ASTNode *ast = nullptr;
    std::string error;
};

class ModuleLoader
{
  public:
    ModuleLoadResult load(const std::string &filename, const std::string &currentFile,
                          std::unordered_set<std::string> &loadedModules);
    static std::string resolvePath(const std::string &filename, const std::string &currentFile);

  private:
    static std::string stripQuotes(const std::string &filename);
};

#endif // MODULE_LOADER_H
