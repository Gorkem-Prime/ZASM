#pragma once

#include "diagnostics.h"
#include "token.h"
#include <string>
#include <vector>

namespace zasm {

class Lexer {
public:
    explicit Lexer(const std::string& source, const std::string& filePath = "");
    std::vector<Token> tokenize();
    const std::vector<Diagnostic>& diagnostics() const { return diagnostics_; }
    bool hasErrors() const { return !diagnostics_.empty(); }

private:
    const std::string& src_;
    std::string filePath_;
    std::string currentFile_;
    size_t pos_ = 0;
    int line_ = 1;
    int col_ = 1;
    std::vector<Diagnostic> diagnostics_;

    char peek(size_t offset = 0) const;
    char advance();
    void addError(const std::string& code, int line, int col, int len,
                  const std::string& msg, const std::string& suggestion = "");
    void skipSpacesAndComments();
    Token readNumber();
    Token readString(char quote);
    Token readIdentifier();
};

} // namespace zasm
