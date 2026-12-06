#include "Linker.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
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
    std::string rtDir;
    {
        auto pos = rtLibPath.find_last_of("/\\");
        if (pos != std::string::npos)
            rtDir = rtLibPath.substr(0, pos);
    }

    std::ostringstream cmd;
#if defined(_WIN32)
    cmd << "cl /nologo";
    for (const auto &obj : objectFiles)
    {
        cmd << " \"" << obj << "\"";
    }
    cmd << " /Fe\"" << outPath << "\" /link";
    if (!rtDir.empty())
    {
        cmd << " /LIBPATH:\"" << rtDir << "\"";
        cmd << " /LIBPATH:\"" << rtDir << "/_deps/mbedtls-build/library/Release\"";
        cmd << " /LIBPATH:\"" << rtDir << "/_deps/mbedtls-build/library\"";
    }
    cmd << " trypillia_rt.lib trypillia_core.lib mbedtls.lib mbedx509.lib mbedcrypto.lib";
#if defined(TRYPILLIA_ENABLE_FFI)
    {
        std::string vcpkgLib;
        if (const char *vcpkgRoot = std::getenv("VCPKG_ROOT"))
        {
            std::string cand = std::string(vcpkgRoot) + "/installed/x64-windows-static/lib";
            if (std::filesystem::exists(cand))
                vcpkgLib = cand;
        }
        if (vcpkgLib.empty() && std::filesystem::exists("C:/vcpkg/installed/x64-windows-static/lib"))
        {
            vcpkgLib = "C:/vcpkg/installed/x64-windows-static/lib";
        }
        if (!vcpkgLib.empty())
        {
            cmd << " /LIBPATH:\"" << vcpkgLib << "\"";
        }
        if (!vcpkgLib.empty() && std::filesystem::exists(vcpkgLib + "/ffi.lib"))
            cmd << " ffi.lib";
        else
            cmd << " libffi.lib";
    }
#endif
    cmd << " ws2_32.lib bcrypt.lib";
    for (const auto &a : ccArgs)
    {
        cmd << " " << a;
    }
#else
#if defined(__APPLE__)
#if defined(__aarch64__)
    cmd << "c++ -arch arm64";
#else
    cmd << "c++ -arch x86_64";
#endif
#else
    const char *cxx = std::getenv("TRYPILLIA_AOT_CXX");
    cmd << ((cxx && cxx[0] != '\0') ? cxx : "c++");
#endif
    for (const auto &obj : objectFiles)
    {
        cmd << " '" << obj << "'";
    }
    // Add the runtime lib as -L<dir> -ltrypillia_rt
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
#endif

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
