#include "ErrorHandling.h"

#include <iostream>

std::vector<std::string> ErrorHandling::errors;
std::vector<Diagnostic> ErrorHandling::diagnostics;
bool ErrorHandling::quiet = false;

void ErrorHandling::report(const Diagnostic &diagnostic)
{
    diagnostics.push_back(diagnostic);
    if (diagnostic.severity != Severity::Error)
        return;

    errors.push_back(diagnostic.message);
    if (!quiet)
        std::cerr << "Error: " << diagnostic.message << std::endl;
}

void ErrorHandling::reportError(const std::string &message)
{
    Diagnostic diagnostic;
    diagnostic.message = message;
    report(diagnostic);
}

void ErrorHandling::reportWarning(const std::string &message)
{
    std::cerr << "Warning: " << message << std::endl;
}

const std::vector<std::string> &ErrorHandling::getErrors()
{
    return errors;
}

const std::vector<Diagnostic> &ErrorHandling::getDiagnostics()
{
    return diagnostics;
}

void ErrorHandling::clearErrors()
{
    errors.clear();
    diagnostics.clear();
}

void ErrorHandling::setQuiet(bool value)
{
    quiet = value;
}

std::string ErrorHandling::format(const Diagnostic &diagnostic)
{
    std::string out;
    if (!diagnostic.file.empty())
    {
        out += diagnostic.file;
        if (diagnostic.line > 0)
        {
            out += ":" + std::to_string(diagnostic.line);
            if (diagnostic.column > 0)
                out += ":" + std::to_string(diagnostic.column);
        }
        out += ": ";
    }
    else if (diagnostic.line > 0)
    {
        out += std::to_string(diagnostic.line);
        if (diagnostic.column > 0)
            out += ":" + std::to_string(diagnostic.column);
        out += ": ";
    }
    out += diagnostic.severity == Severity::Error ? "error" : "warning";
    if (!diagnostic.code.empty())
        out += "[" + diagnostic.code + "]";
    out += ": " + diagnostic.message;
    return out;
}
