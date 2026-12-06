#include "ModuleLoader.h"

#ifndef TRYPILLIA_EMBEDDED
#include <filesystem>
#include <fstream>
#include <iterator>
#endif

#include "../lexer/Lexer.h"
#include "../parser/Parser.h"

std::string ModuleLoader::stripQuotes(const std::string &filename)
{
    if (filename.size() >= 2 && filename.front() == '"' && filename.back() == '"')
    {
        return filename.substr(1, filename.size() - 2);
    }
    return filename;
}

std::string ModuleLoader::resolvePath(const std::string &filename, const std::string &currentFile)
{
    std::string path = stripQuotes(filename);
    if (!path.empty() && path.front() != '/' && path.front() != '\\')
    {
        size_t slashPos = currentFile.find_last_of("/\\");
        if (slashPos != std::string::npos)
        {
            path = currentFile.substr(0, slashPos + 1) + path;
        }
    }

#ifndef TRYPILLIA_EMBEDDED
    std::ifstream file(path);
    if (!file.is_open())
    {
        std::string cwd = std::filesystem::current_path().string();
        size_t sep = path.find_last_of("/\\");
        std::string base = (sep == std::string::npos) ? path : path.substr(sep + 1);
        std::string libPath = cwd + "/lib/" + base;
        std::ifstream libFile(libPath);
        if (libFile.is_open())
        {
            return libPath;
        }
    }
#endif
    return path;
}

ModuleLoadResult ModuleLoader::load(const std::string &filename, const std::string &currentFile,
                                    std::unordered_set<std::string> &loadedModules)
{
    ModuleLoadResult result;
#ifdef TRYPILLIA_EMBEDDED
    (void)currentFile;
    (void)loadedModules;
    result.ok = false;
    result.error = "File imports are not supported in embedded mode ('" + stripQuotes(filename) + "')";
    return result;
#else
    std::string path = resolvePath(filename, currentFile);

    std::ifstream file(path);
    if (!file.is_open())
    {
        result.error = "Could not load file '" + stripQuotes(filename) + "'";
        return result;
    }

    result.canonicalPath = std::filesystem::weakly_canonical(path).string();
    if (!loadedModules.insert(result.canonicalPath).second)
    {
        result.ok = true;
        result.alreadyLoaded = true;
        return result;
    }

    result.source.assign((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    Lexer lexer(result.source);
    Parser parser(lexer);
    result.ast = parser.parse();
    result.ok = result.ast != nullptr;
    if (!result.ok)
    {
        result.error = "Parse error in '" + stripQuotes(filename) + "'";
    }
    return result;
#endif
}
