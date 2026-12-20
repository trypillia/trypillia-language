#ifndef ERROR_HANDLING_H
#define ERROR_HANDLING_H

#include <string>
#include <vector>

enum class Severity
{
    Error,
    Warning
};

// A problem found before the program runs. `code` is empty for the older, message-only
// errors; `line` and `column` are 1-based, and 0 means the position is unknown.
struct Diagnostic
{
    Severity severity = Severity::Error;
    std::string code;
    std::string message;
    std::string file;
    int line = 0;
    int column = 0;
};

class ErrorHandling
{
  public:
    // Records a diagnostic. Errors are also added to getErrors() and printed to stderr
    // immediately unless quiet mode is on. Warnings are only recorded: whoever asked for
    // them (e.g. `check`) decides whether and how to show them.
    static void report(const Diagnostic &diagnostic);

    static void reportError(const std::string &message);
    static void reportWarning(const std::string &message);

    // Messages of the errors only. Kept as plain strings for existing callers.
    static const std::vector<std::string> &getErrors();
    static const std::vector<Diagnostic> &getDiagnostics();
    static void clearErrors();

    // When quiet, errors are recorded but not printed as they happen.
    static void setQuiet(bool quiet);

    // "file:line:col: error: message", leaving out the parts that are unknown.
    static std::string format(const Diagnostic &diagnostic);

  private:
    static std::vector<std::string> errors;
    static std::vector<Diagnostic> diagnostics;
    static bool quiet;
};

#endif // ERROR_HANDLING_H
