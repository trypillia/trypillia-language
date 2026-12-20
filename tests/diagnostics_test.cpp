// Runs the semantic analysis over every .try file in a directory (diagnostics_tests/) and compares the diagnostics
// with the expectations written in the file itself:
//
//     print(missing); // expect: error
//     let unused = 1; // expect: W0001
//
// An annotation names the diagnostics reported on its own line: `error` or `warning` for those
// without a code, otherwise the code (e.g. W0001). Several can be listed, separated by spaces
// or commas. A file passes when the reported (line, code) pairs match the annotations exactly,
// so a file without annotations asserts that the analysis is clean.

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "../src/frontend/lexer/Lexer.h"
#include "../src/frontend/parser/Parser.h"
#include "../src/frontend/semantic/SemanticAnalyzer.h"
#include "../src/utils/ErrorHandling.h"

using Finding = std::pair<int, std::string>; // line, code (or "error"/"warning")

static std::vector<Finding> expectedFindings(const std::string &source)
{
    std::vector<Finding> expected;
    std::istringstream lines(source);
    std::string text;
    int line = 0;
    while (std::getline(lines, text))
    {
        line++;
        const std::string marker = "// expect:";
        size_t at = text.find(marker);
        if (at == std::string::npos)
            continue;
        std::string rest = text.substr(at + marker.size());
        for (char &c : rest)
            if (c == ',')
                c = ' ';
        std::istringstream words(rest);
        std::string word;
        while (words >> word)
            expected.push_back({line, word});
    }
    std::sort(expected.begin(), expected.end());
    return expected;
}

static std::vector<Finding> actualFindings(const std::string &path, std::vector<std::string> &messages)
{
    std::vector<Finding> actual;
    for (const auto &d : ErrorHandling::getDiagnostics())
    {
        if (!d.file.empty() && d.file != path)
            continue;
        std::string code = !d.code.empty() ? d.code : (d.severity == Severity::Error ? "error" : "warning");
        actual.push_back({d.line, code});
        messages.push_back(ErrorHandling::format(d));
    }
    std::sort(actual.begin(), actual.end());
    return actual;
}

int main(int argc, char **argv)
{
    std::string dir = argc > 1 ? argv[1] : "diagnostics_tests";

    std::vector<std::string> files;
    for (const auto &entry : std::filesystem::directory_iterator(dir))
    {
        if (entry.is_regular_file() && entry.path().extension() == ".try")
            files.push_back(entry.path().string());
    }
    std::sort(files.begin(), files.end());
    if (files.empty())
    {
        std::cerr << "no .try files found in " << dir << std::endl;
        return 2;
    }

    ErrorHandling::setQuiet(true);
    int number = 0;
    int failed = 0;
    for (const auto &path : files)
    {
        number++;
        std::ifstream in(path);
        std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

        ErrorHandling::clearErrors();
        Lexer lexer(source);
        Parser parser(lexer);
        ASTNode *ast = parser.parse();
        SemanticAnalyzer analyzer;
        analyzer.currentFilename = path;
        SymbolTable *globals = analyzer.analyze(ast);
        delete ast;
        delete globals;

        std::vector<std::string> messages;
        std::vector<Finding> actual = actualFindings(path, messages);
        std::vector<Finding> expected = expectedFindings(source);

        if (actual == expected)
        {
            std::cout << "ok " << number << " - " << path << std::endl;
            continue;
        }

        failed++;
        std::cout << "not ok " << number << " - " << path << std::endl;
        for (const auto &f : expected)
            if (std::find(actual.begin(), actual.end(), f) == actual.end())
                std::cout << "#   missing:    line " << f.first << " " << f.second << std::endl;
        for (const auto &f : actual)
            if (std::find(expected.begin(), expected.end(), f) == expected.end())
                std::cout << "#   unexpected: line " << f.first << " " << f.second << std::endl;
        for (const auto &m : messages)
            std::cout << "#   reported:   " << m << std::endl;
    }

    std::cout << "1.." << number << std::endl;
    std::cout << "# " << number << " files, " << (number - failed) << " passed, " << failed << " failed" << std::endl;
    return failed == 0 ? 0 : 1;
}
