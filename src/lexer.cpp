#include "lexer.h"
#include <cctype>
#include <cstdlib>

namespace zasm {

Lexer::Lexer(const std::string& source, const std::string& filePath)
    : src_(source), filePath_(filePath) {}

char Lexer::peek(size_t offset) const {
    if (pos_ + offset >= src_.size()) return '\0';
    return src_[pos_ + offset];
}

char Lexer::advance() {
    char c = peek();
    if (pos_ < src_.size()) pos_++;
    if (c == '\n') {
        line_++;
        col_ = 1;
    } else {
        col_++;
    }
    return c;
}

void Lexer::addError(const std::string& code, int line, int col, int len,
                     const std::string& msg, const std::string& suggestion) {
    Diagnostic d;
    d.severity = DiagSeverity::Error;
    d.code = code;
    d.phase = "lexer";
    d.file = filePath_;
    d.line = line;
    d.column = col;
    d.length = len < 1 ? 1 : len;
    d.message = msg;
    d.suggestion = suggestion;
    diagnostics_.push_back(std::move(d));
}

void Lexer::skipSpacesAndComments() {
    while (pos_ < src_.size()) {
        char c = peek();
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            advance();
        } else if (c == ';') {
            while (pos_ < src_.size() && peek() != '\n') advance();
        } else if (c == '/' && peek(1) == '/') {
            while (pos_ < src_.size() && peek() != '\n') advance();
        } else if (c == '/' && peek(1) == '*') {
            int startLine = line_;
            int startCol = col_;
            advance(); advance();
            bool closed = false;
            while (pos_ < src_.size()) {
                if (peek() == '*' && peek(1) == '/') {
                    advance(); advance();
                    closed = true;
                    break;
                }
                advance();
            }
            if (!closed) {
                addError("E2004", startLine, startCol, 2,
                         "Kapanmamis cok satirli yorum blogu ('/*').",
                         "Yorum blogunu '*/' ile kapatin.");
            }
        } else {
            break;
        }
    }
}

Token Lexer::readNumber() {
    Token tok;
    tok.kind = TokenKind::Number;
    tok.line = line_;
    tok.column = col_;
    size_t startPos = pos_;

    std::string raw;
    int base = 10;
    bool isFloat = false;

    if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X')) {
        raw += advance();
        raw += advance();
        base = 16;
        while (std::isxdigit(static_cast<unsigned char>(peek())) || peek() == '_') {
            char c = advance();
            if (c != '_') raw += c;
        }
        if (raw.size() <= 2) {
            addError("E2003", tok.line, tok.column, static_cast<int>(pos_ - startPos),
                     "Gecersiz onaltilik (hex) sayi sabiti: '" + raw + "'",
                     "Ornek: 0x1A, 0xFF");
        }
    } else if (peek() == '0' && (peek(1) == 'b' || peek(1) == 'B')) {
        raw += advance();
        raw += advance();
        base = 2;
        while (peek() == '0' || peek() == '1' || peek() == '_') {
            char c = advance();
            if (c != '_') raw += c;
        }
        if (raw.size() <= 2) {
            addError("E2003", tok.line, tok.column, static_cast<int>(pos_ - startPos),
                     "Gecersiz ikilik (binary) sayi sabiti: '" + raw + "'",
                     "Ornek: 0b1010");
        }
    } else if (peek() == '0' && (peek(1) == 'o' || peek(1) == 'O')) {
        raw += advance();
        raw += advance();
        base = 8;
        while ((peek() >= '0' && peek() <= '7') || peek() == '_') {
            char c = advance();
            if (c != '_') raw += c;
        }
        if (raw.size() <= 2) {
            addError("E2003", tok.line, tok.column, static_cast<int>(pos_ - startPos),
                     "Gecersiz sekizlik (octal) sayi sabiti: '" + raw + "'",
                     "Ornek: 0o755");
        }
    } else {
        while (std::isxdigit(static_cast<unsigned char>(peek())) || peek() == '_') {
            char c = advance();
            if (c != '_') raw += c;
        }

        if (peek() == '.' && std::isdigit(static_cast<unsigned char>(peek(1)))) {
            isFloat = true;
            raw += advance();
            while (std::isdigit(static_cast<unsigned char>(peek())) || peek() == '_') {
                char c = advance();
                if (c != '_') raw += c;
            }
        }
        if ((peek() == 'e' || peek() == 'E') &&
            (isFloat || (peek(1) == '+' || peek(1) == '-' || std::isdigit(static_cast<unsigned char>(peek(1)))))) {
            isFloat = true;
            raw += advance();
            if (peek() == '+' || peek() == '-') raw += advance();
            while (std::isdigit(static_cast<unsigned char>(peek()))) {
                raw += advance();
            }
        }

        if (!isFloat) {
            char suffix = peek();
            if (suffix == 'h' || suffix == 'H') {
                advance();
                base = 16;
            } else if ((suffix == 'q' || suffix == 'Q' || suffix == 'o' || suffix == 'O') &&
                       !std::isalnum(static_cast<unsigned char>(peek(1)))) {
                advance();
                base = 8;
            } else if ((suffix == 'b' || suffix == 'B') && !std::isalnum(static_cast<unsigned char>(peek(1)))) {
                bool allBin = !raw.empty();
                for (char ch : raw) {
                    if (ch != '0' && ch != '1') { allBin = false; break; }
                }
                if (allBin) {
                    advance();
                    base = 2;
                }
            }
        }
    }

    tok.text = raw;
    tok.length = static_cast<int>(pos_ - startPos);
    if (isFloat) {
        tok.kind = TokenKind::Float;
        tok.floatValue = std::strtod(raw.c_str(), nullptr);
        return tok;
    }

    std::string parseStr = raw;
    if (base == 16 && parseStr.size() >= 2 && parseStr[0] == '0' && (parseStr[1] == 'x' || parseStr[1] == 'X')) {
        parseStr = parseStr.substr(2);
    } else if (base == 2 && parseStr.size() >= 2 && parseStr[0] == '0' && (parseStr[1] == 'b' || parseStr[1] == 'B')) {
        parseStr = parseStr.substr(2);
    } else if (base == 8 && parseStr.size() >= 2 && parseStr[0] == '0' && (parseStr[1] == 'o' || parseStr[1] == 'O')) {
        parseStr = parseStr.substr(2);
    }

    if (!parseStr.empty()) {
        uint64_t uv = 0;
        for (char c : parseStr) {
            uint64_t d = 0;
            if (c >= '0' && c <= '9') d = static_cast<uint64_t>(c - '0');
            else if (c >= 'a' && c <= 'f') d = static_cast<uint64_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = static_cast<uint64_t>(c - 'A' + 10);
            if (d >= static_cast<uint64_t>(base)) {
                addError("E2003", tok.line, tok.column, tok.length,
                         "Sayi tabani (" + std::to_string(base) + ") icin gecersiz rakam: '" + std::string(1, c) + "'");
                break;
            }
            if (uv > (UINT64_MAX - d) / static_cast<uint64_t>(base)) {
                addError("E2003", tok.line, tok.column, tok.length,
                         "Sayi sabiti 64-bit sinirini asti: '" + raw + "'",
                         "64-bit isaretsiz tamsayi siniri (0..0xFFFFFFFFFFFFFFFF) icinde bir deger kullanin.");
                break;
            }
            uv = uv * static_cast<uint64_t>(base) + d;
        }
        tok.numValue = static_cast<int64_t>(uv);
        tok.isUnsigned = (uv > 0x7FFFFFFFFFFFFFFFULL);
    }
    return tok;
}

Token Lexer::readString(char quote) {
    Token tok;
    tok.kind = TokenKind::String;
    tok.line = line_;
    tok.column = col_;
    size_t startPos = pos_;
    advance(); // opening quote

    bool closed = false;
    while (pos_ < src_.size()) {
        if (peek() == quote) {
            advance();
            closed = true;
            break;
        }
        if (peek() == '\n') {
            break;
        }
        char c = advance();
        if (quote == '"' && c == '\\' && pos_ < src_.size()) {
            char next = advance();
            switch (next) {
                case 'n': tok.text += '\n'; break;
                case 'r': tok.text += '\r'; break;
                case 't': tok.text += '\t'; break;
                case '0': tok.text += '\0'; break;
                case '\\': tok.text += '\\'; break;
                case '\'': tok.text += '\''; break;
                case '"': tok.text += '"'; break;
                default: tok.text += next; break;
            }
        } else {
            tok.text += c;
        }
    }
    tok.length = static_cast<int>(pos_ - startPos);
    if (!closed) {
        addError("E2002", tok.line, tok.column, tok.length,
                 std::string("Kapanmamis metin/karakter sabiti (") + quote + ").",
                 std::string("Satir sonundan once ") + quote + " ile kapatin.");
    }
    return tok;
}

Token Lexer::readIdentifier() {
    Token tok;
    tok.kind = TokenKind::Identifier;
    tok.line = line_;
    tok.column = col_;

    while (std::isalnum(static_cast<unsigned char>(peek())) ||
           peek() == '_' || peek() == '.' || peek() == '@' || peek() == '?') {
        tok.text += advance();
    }
    tok.length = static_cast<int>(tok.text.size());
    return tok;
}

std::vector<Token> Lexer::tokenize() {
    std::vector<Token> tokens;
    auto pushTok = [&](TokenKind k, const std::string& t, int line, int col, int len = 1) {
        tokens.push_back({k, t, 0, 0.0, false, line, col, len});
    };

    while (pos_ < src_.size()) {
        skipSpacesAndComments();
        if (pos_ >= src_.size()) break;

        char c = peek();
        int line = line_;
        int col = col_;

        if (c == '\n') {
            advance();
            if (!tokens.empty() && tokens.back().kind != TokenKind::NewLine) {
                pushTok(TokenKind::NewLine, "\n", line, col);
            }
        } else if (c == ':') { advance(); pushTok(TokenKind::Colon, ":", line, col); }
        else if (c == ',') { advance(); pushTok(TokenKind::Comma, ",", line, col); }
        else if (c == '[') { advance(); pushTok(TokenKind::LBracket, "[", line, col); }
        else if (c == ']') { advance(); pushTok(TokenKind::RBracket, "]", line, col); }
        else if (c == '{') { advance(); pushTok(TokenKind::LBrace, "{", line, col); }
        else if (c == '}') { advance(); pushTok(TokenKind::RBrace, "}", line, col); }
        else if (c == '+') { advance(); pushTok(TokenKind::Plus, "+", line, col); }
        else if (c == '-') { advance(); pushTok(TokenKind::Minus, "-", line, col); }
        else if (c == '*') { advance(); pushTok(TokenKind::Star, "*", line, col); }
        else if (c == '/') { advance(); pushTok(TokenKind::Slash, "/", line, col); }
        else if (c == '%') { advance(); pushTok(TokenKind::Percent, "%", line, col); }
        else if (c == '(') { advance(); pushTok(TokenKind::LParen, "(", line, col); }
        else if (c == ')') { advance(); pushTok(TokenKind::RParen, ")", line, col); }
        else if (c == '|') { advance(); pushTok(TokenKind::Pipe, "|", line, col); }
        else if (c == '&') { advance(); pushTok(TokenKind::Amp, "&", line, col); }
        else if (c == '^') { advance(); pushTok(TokenKind::Caret, "^", line, col); }
        else if (c == '~') { advance(); pushTok(TokenKind::Tilde, "~", line, col); }
        else if (c == '=') { advance(); pushTok(TokenKind::Equals, "=", line, col); }
        else if (c == '<' && peek(1) == '<') {
            advance(); advance(); pushTok(TokenKind::Shl, "<<", line, col, 2);
        } else if (c == '>' && peek(1) == '>') {
            advance(); advance(); pushTok(TokenKind::Shr, ">>", line, col, 2);
        } else if (c == '$') {
            advance();
            if (peek() == '$') {
                advance();
                pushTok(TokenKind::DoubleDollar, "$$", line, col, 2);
            } else {
                pushTok(TokenKind::Dollar, "$", line, col, 1);
            }
        } else if (c == '\'' || c == '"') {
            tokens.push_back(readString(c));
        } else if (std::isdigit(static_cast<unsigned char>(c))) {
            tokens.push_back(readNumber());
        } else if (std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '@') {
            tokens.push_back(readIdentifier());
        } else {
            advance();
            addError("E2001", line, col, 1,
                     "Beklenmeyen veya gecersiz karakter: '" + std::string(1, c) + "'",
                     "Bu karakteri kaldirin veya yorum satiri (';' veya '//') icine alin.");
        }
    }
    if (!tokens.empty() && tokens.back().kind != TokenKind::NewLine) {
        pushTok(TokenKind::NewLine, "\n", line_, col_);
    }
    pushTok(TokenKind::EndOfFile, "", line_, col_);
    return tokens;
}

} // namespace zasm
