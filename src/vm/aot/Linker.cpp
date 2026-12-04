#include "Linker.h"

#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>

namespace trypillia::aot
{

bool Linker::link(const std::string &outPath, const std::vector<std::string> &objectFiles,
                  const std::string &rtLibPath, const std::vector<std::string> &ccArgs, std::string &err)
{
    // Build the command line: cc <objs> -L<dir> -ltrypillia_rt -lm -lpthread -o <out> <ccArgs>
    // We use `-Wl,--undefined=<entry>` is *not* needed because the
    // C trampoline's __attribute__((constructor)) already
    // references the entry symbol directly. So the linker will
    // resolve it as part of the regular symbol resolution.
    std::ostringstream cmd;
#if defined(__APPLE__)
    cmd << "c++ -arch x86_64";
#else
    cmd << "c++";
#endif
    for (const auto &obj : objectFiles)
    {
        cmd << " '" << obj << "'";
    }
    // Add the runtime lib as -L<dir> -ltrypillia_rt
    // We extract the directory from rtLibPath to find -L; the
    // library name is "trypillia_rt".
    std::string rtDir;
    {
        auto pos = rtLibPath.find_last_of('/');
        if (pos != std::string::npos)
            rtDir = rtLibPath.substr(0, pos);
    }
    if (!rtDir.empty())
    {
        cmd << " -L'" << rtDir << "'";
    }
#if defined(__APPLE__)
    cmd << " -ltrypillia_rt -ltrypillia_core";
    if (!rtDir.empty())
    {
        cmd << " -L'" << rtDir << "/_deps/mbedtls-build/library'";
    }
    cmd << " -lmbedtls -lmbedx509 -lmbedcrypto -lffi -lm -lpthread";
#else
    cmd << " -Wl,--start-group -ltrypillia_rt -ltrypillia_core -Wl,--end-group";
    // Transitive dependencies of trypillia_core (must come after the group).
    // mbedtls is built via FetchContent into _deps/mbedtls-build/library/
    // under the same build directory that contains libtrypillia_rt.a.
    if (!rtDir.empty())
    {
        cmd << " -L'" << rtDir << "/_deps/mbedtls-build/library'";
    }
    // The hand-written object has no .note.GNU-stack section; without this flag
    // ld silently marks the whole executable's stack as executable.
    cmd << " -Wl,-z,noexecstack";
    cmd << " -lmbedtls -lmbedx509 -lmbedcrypto -lffi -ldl -latomic -lm -lpthread";
#endif
    for (const auto &a : ccArgs)
    {
        cmd << " " << a;
    }
    cmd << " -o '" << outPath << "'";

    std::string cmdStr = cmd.str();
    int rc = std::system(cmdStr.c_str());
    if (rc != 0)
    {
        err = "linker (cc) failed with exit code " + std::to_string(rc) + ": " + cmdStr;
        return false;
    }
    return true;
}

} // namespace trypillia::aot
