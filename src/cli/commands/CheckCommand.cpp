#include "Command.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#include "../../frontend/lexer/Lexer.h"
#include "../../frontend/parser/Parser.h"
#include "../../frontend/semantic/SemanticAnalyzer.h"
#include "../../utils/ErrorHandling.h"

namespace cli
{
int checkCommand(const ParsedArgs &args, const std::string &programName, const std::string &exePath)
{
    (void)exePath;

    const std::string &inputFile = args.file;
    if (inputFile.empty())
    {
        std::cerr << "Usage: " << programName << " check <file>" << std::endl;
        std::cerr << "Run `" << programName << " check --help` for more information." << std::endl;
        return 1;
    }
    if (std::filesystem::is_directory(inputFile))
    {
        std::cerr << "Error: " << inputFile << " is a directory. Please provide a source file." << std::endl;
        return 1;
    }

    std::ifstream sourceFile(inputFile);
    if (!sourceFile.is_open())
    {
        std::cerr << "Error: Could not open source file: " << inputFile << std::endl;
        return 1;
    }
    std::string sourceCode((std::istreambuf_iterator<char>(sourceFile)), std::istreambuf_iterator<char>());

    // Diagnostics are collected and printed below, sorted and with their positions.
    ErrorHandling::clearErrors();
    ErrorHandling::setQuiet(true);

    Lexer lexer(sourceCode);
    Parser parser(lexer);
    ASTNode *ast = parser.parse();

    SemanticAnalyzer semanticAnalyzer;
    semanticAnalyzer.currentFilename = inputFile;
    for (const auto &name : args.globals)
        semanticAnalyzer.extraGlobals.push_back(name);
    SymbolTable *globals = semanticAnalyzer.analyze(ast);
    delete ast;
    delete globals;

    std::vector<Diagnostic> diagnostics = ErrorHandling::getDiagnostics();
    std::stable_sort(diagnostics.begin(), diagnostics.end(), [](const Diagnostic &a, const Diagnostic &b) {
        if (a.file != b.file)
            return a.file < b.file;
        if (a.line != b.line)
            return a.line < b.line;
        return a.column < b.column;
    });

    int errors = 0;
    int warnings = 0;
    for (const auto &diagnostic : diagnostics)
    {
        std::cerr << ErrorHandling::format(diagnostic) << std::endl;
        if (diagnostic.severity == Severity::Error)
            errors++;
        else
            warnings++;
    }
    if (errors > 0 || warnings > 0)
        std::cerr << errors << " error(s), " << warnings << " warning(s)" << std::endl;

    return errors > 0 ? 1 : 0;
}
} // namespace cli
