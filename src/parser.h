#pragma once

#include "ast.h"
#include "diagnostics.h"
#include "token.h"
#include <string>
#include <unordered_map>
#include <vector>

namespace zasm {

class Parser {
public:
    explicit Parser(const std::vector<Token>& tokens, const std::string& filePath = "");
    std::vector<Statement> parse();
    const std::vector<std::string>& errors() const { return errors_; }
    const std::vector<Diagnostic>& diagnostics() const { return diagnostics_; }

    static bool lookupRegister(const std::string& name, RegisterInfo& out);

private:
    const std::vector<Token>& tokens_;
    std::string filePath_;
    size_t pos_ = 0;
    std::vector<std::string> errors_;
    std::vector<Diagnostic> diagnostics_;

    const Token& peek(size_t offset = 0) const;
    const Token& advance();
    bool check(TokenKind kind) const;
    bool match(TokenKind kind);
    void skipToEndOfLine();
    void addError(const std::string& code, int line, int col, int len,
                  const std::string& msg, const std::string& suggestion = "",
                  const std::string& note = "");

    static std::string toLower(const std::string& s);
    static bool isDataDirective(const std::string& lower);
    static bool isReserveDirective(const std::string& lower);

    bool parseStatement(std::vector<Statement>& out);
    bool parseDirective(const std::string& name, int line, int col, Statement& stmt);
    bool parseOperand(Operand& op, int line);
    bool parseDecorators(Operand& op, int line);
    bool parseMemoryOperand(Operand& op, int line);
    bool parseSizeKeyword(const std::string& lower, RegSize& size);
    int64_t parseConstExpr(int line, bool& ok);
    bool parseEquExpr(int line, Statement& eq);
    void collectExprTokens(std::vector<Token>& out);
};

} // namespace zasm
