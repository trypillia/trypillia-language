#include "Command.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

#include "../../utils/ErrorHandling.h"
#include "../../frontend/ast/ASTOptimizer.h"
#include "../../frontend/lexer/Lexer.h"
#include "../../frontend/parser/Parser.h"
#include "../../frontend/semantic/SemanticAnalyzer.h"
#include "../../native/os/OS.h"
#include "../../vm/compiler/BytecodeCompiler.h"
#include "../../vm/core/VM.h"
#include "../../vm/coverage/LcovReporter.h"

namespace cli
{
int runCommand(const ParsedArgs &args, const std::string &programName, const std::string &exePath)
{
    (void)exePath;

    const std::string &inputFile = args.file;
    if (inputFile.empty())
    {
        std::cerr << "Usage: " << programName << " [--coverage] <file> [args...]" << std::endl;
        std::cerr << "Run `" << programName << " --help` for more information." << std::endl;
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

    for (const auto &a : args.rest)
    {
        StdLib::OSModule::commandLineArgs.push_back(a);
    }

    VM vm;
    Lexer lexer(sourceCode);
    Parser parser(lexer);
    ASTNode *ast = parser.parse();

    ASTOptimizer::optimize(ast);

    SemanticAnalyzer semanticAnalyzer;
    semanticAnalyzer.currentFilename = inputFile;
    for (const auto &name : args.globals)
        semanticAnalyzer.extraGlobals.push_back(name);
    SymbolTable *globals = semanticAnalyzer.analyze(ast);

    if (!args.noCheck && !ErrorHandling::getErrors().empty())
    {
        // The errors have been printed already.
        std::cerr << "Not running the program: it has " << ErrorHandling::getErrors().size()
                  << " error(s). Use --no-check to run it anyway." << std::endl;
        delete ast;
        delete globals;
        return 1;
    }

    Compiler compiler;
    compiler.currentFilename = inputFile;
    ObjFunction *function = compiler.compile(ast, globals);

    // The bytecode does not refer back to the AST or the symbol table.
    delete ast;
    if (globals)
    {
        delete globals;
    }

    if (function)
    {
        if (args.coverage)
        {
            vm.collectCoverage = true;
        }
        InterpretResult result = vm.interpret(function);

        if (args.coverage)
        {
            LcovReporter::generateReport(&vm, "coverage.info");
        }

        if (result == InterpretResult::INTERPRET_RUNTIME_ERROR)
        {
            return 1;
        }
    }

    return 0;
}
} // namespace cli
