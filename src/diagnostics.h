#pragma once

#include <string>
#include <vector>

namespace zasm {

enum class DiagSeverity {
    Error,
    Warning,
    Note,
    Hint
};

enum class ColorMode {
    Auto,
    Always,
    Never
};

struct Diagnostic {
    DiagSeverity severity = DiagSeverity::Error;
    std::string code;          // e.g. "E4001", "W4002"
    std::string phase;         // "preprocessor", "lexer", "parser", "encoder", "linker", "writer"
    std::string file;          // source file path
    int line = 0;              // 1-based line number
    int column = 0;            // 1-based column number (0 = unknown)
    int length = 1;            // highlight length for caret
    std::string message;       // primary error message
    std::string snippet;       // source line text (if available)
    std::string note;          // extra context / explanation
    std::string suggestion;    // "Bunu mu demek istediniz?" / fix hint
};

class DiagnosticEngine {
public:
    void setSource(const std::string& file, const std::string& source);
    void setMaxErrors(size_t maxErr) { maxErrors_ = maxErr; }

    void report(Diagnostic d);
    void error(const std::string& code, const std::string& phase, const std::string& file,
               int line, int col, int len, const std::string& message,
               const std::string& suggestion = "", const std::string& note = "");
    void warning(const std::string& code, const std::string& phase, const std::string& file,
                 int line, int col, int len, const std::string& message,
                 const std::string& suggestion = "", const std::string& note = "");

    const std::vector<Diagnostic>& diagnostics() const { return items_; }
    size_t errorCount() const { return errorCount_; }
    size_t warningCount() const { return warningCount_; }
    bool hasErrors() const { return errorCount_ > 0; }
    void clear();

    std::string getLine(const std::string& file, int line) const;
    std::string formatAll(ColorMode colorMode = ColorMode::Auto, bool isTty = false) const;
    std::string formatPlain() const;
    std::string formatJson() const;

    // Fuzzy suggestion helpers
    static int levenshtein(const std::string& a, const std::string& b);
    static std::string findClosest(const std::string& target, const std::vector<std::string>& candidates, int maxDist = 2);

private:
    std::vector<Diagnostic> items_;
    std::vector<std::pair<std::string, std::vector<std::string>>> sourceCache_;
    size_t errorCount_ = 0;
    size_t warningCount_ = 0;
    size_t maxErrors_ = 50;
    bool truncatedNotified_ = false;

    std::string formatOne(const Diagnostic& d, bool useColor) const;
    static std::string jsonEscape(const std::string& s);
    static std::string severityLabel(DiagSeverity s);
};

} // namespace zasm
