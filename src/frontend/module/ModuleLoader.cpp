#include "ModuleLoader.h"

#include <vector>

#ifndef TRYPILLIA_EMBEDDED
#include <filesystem>
#include <fstream>
#include <iterator>
#endif

#include "../lexer/Lexer.h"
#include "../parser/Parser.h"

#ifdef TRYPILLIA_EMBEDDED
namespace
{
ModuleLoader::EmbeddedLoaderFn g_embeddedLoader = nullptr;
void *g_embeddedLoaderUserData = nullptr;
} // namespace

void ModuleLoader::setEmbeddedLoader(EmbeddedLoaderFn fn, void *userData)
{
    g_embeddedLoader = fn;
    g_embeddedLoaderUserData = userData;
}

ModuleLoader::EmbeddedLoaderFn ModuleLoader::getEmbeddedLoader(void **outUserData)
{
    if (outUserData)
    {
        *outUserData = g_embeddedLoaderUserData;
    }
    return g_embeddedLoader;
}
#endif

std::string ModuleLoader::stripQuotes(const std::string &filename)
{
    if (filename.size() >= 2 && filename.front() == '"' && filename.back() == '"')
    {
        return filename.substr(1, filename.size() - 2);
    }
    return filename;
}

std::string ModuleLoader::normalizePath(const std::string &path)
{
    if (path.empty())
    {
        return "";
    }
    bool leadingSlash = (path.front() == '/' || path.front() == '\\');
    std::vector<std::string> parts;
    size_t i = 0;
    while (i < path.size())
    {
        while (i < path.size() && (path[i] == '/' || path[i] == '\\'))
        {
            ++i;
        }
        if (i >= path.size())
        {
            break;
        }
        size_t start = i;
        while (i < path.size() && path[i] != '/' && path[i] != '\\')
        {
            ++i;
        }
        std::string seg = path.substr(start, i - start);
        if (seg == ".")
        {
            continue;
        }
        if (seg == "..")
        {
            if (!parts.empty() && parts.back() != "..")
            {
                parts.pop_back();
            }
            else if (!leadingSlash)
            {
                parts.push_back("..");
            }
            continue;
        }
        parts.push_back(std::move(seg));
    }

    std::string out;
    if (leadingSlash)
    {
        out.push_back('/');
    }
    for (size_t idx = 0; idx < parts.size(); ++idx)
    {
        if (idx > 0)
        {
            out.push_back('/');
        }
        out += parts[idx];
    }
    return out.empty() && !leadingSlash ? "." : out;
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
    if (!g_embeddedLoader)
    {
        result.ok = false;
        result.error = "File imports require a module loader in embedded mode ('" + stripQuotes(filename) + "')";
        return result;
    }

    std::string rawPath = resolvePath(filename, currentFile);
    std::string outCanonical;
    std::string outError;
    if (!g_embeddedLoader(rawPath, currentFile, result.source, outCanonical, outError, g_embeddedLoaderUserData))
    {
        result.ok = false;
        result.error = outError.empty() ? ("Could not load file '" + stripQuotes(filename) + "'") : outError;
        return result;
    }

    result.canonicalPath = outCanonical.empty() ? normalizePath(rawPath) : normalizePath(outCanonical);
    if (!loadedModules.insert(result.canonicalPath).second)
    {
        result.ok = true;
        result.alreadyLoaded = true;
        result.source.clear();
        return result;
    }

    Lexer lexer(result.source);
    Parser parser(lexer);
    result.ast = parser.parse();
    result.ok = result.ast != nullptr;
    if (!result.ok)
    {
        result.error = "Parse error in '" + stripQuotes(filename) + "'";
    }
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
