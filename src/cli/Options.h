#pragma once

#include "Version.h"

#include <optional>
#include <string>
#include <vector>

namespace cli
{
enum class CommandKind
{
    Run,
    Build,
    Fmt,
    Check
};

struct ParsedArgs
{
    bool showHelp = false;
    bool showVersion = false;
    bool coverage = false;
    bool aot = false;
    bool freestanding = false; // build: bare-metal object output (implies --aot, no linking)
    std::string entry;         // build --freestanding: entry function (default kmain)
    bool noCheck = false;      // run/build anyway when the semantic analysis reports errors
    std::vector<std::string> globals; // --global=NAME: names the host provides (check/run/build)

    std::optional<std::string> helpForCommand;

    CommandKind command = CommandKind::Run;
    std::string commandName;       // explicit keyword ("build"/"fmt"/"run"); empty for implicit run
    std::string file;              // primary file/target;
    std::vector<std::string> rest; // script args (run) | [output] (build) | extra targets (fmt)
};

// Parses argv into a ParsedArgs. Returns std::nullopt on a fatal argument
// error (e.g. an unknown option); callers print a usage message.
std::optional<ParsedArgs> parseArgs(int argc, char **argv);

} // namespace cli
