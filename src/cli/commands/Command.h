#pragma once

#include "../Options.h"

#include <string>

namespace cli
{
// Executes a .try source file. Returns the process exit code.
int runCommand(const ParsedArgs &args, const std::string &programName, const std::string &exePath);

// Compiles a .try source file into a standalone executable.
int buildCommand(const ParsedArgs &args, const std::string &programName, const std::string &exePath);

// Formats .try source files in place.
int fmtCommand(const ParsedArgs &args, const std::string &programName, const std::string &exePath);

// Analyses a .try source file without running it and prints errors and warnings.
// Returns 1 if any error was found, 0 otherwise.
int checkCommand(const ParsedArgs &args, const std::string &programName, const std::string &exePath);
} // namespace cli
