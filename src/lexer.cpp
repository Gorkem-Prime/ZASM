#include "lexer.h"
#include <cctype>
#include <cstdlib>
#include <sstream>

namespace zasm {

Lexer::Lexer(const std::string& source, const std::string& filePath)
    : src_(source), filePath_(filePath), currentFile_(filePath) {}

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
    d.file = currentFile_;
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
    tok.file = currentFile_;
    size_t startPos = pos_;

    std::string raw;
    while (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_' || peek() == '.') {
        raw += advance();
    }

    tok.text = raw;
    tok.length = static_cast<int>(pos_ - startPos);

    // Floating point: decimal point or exponent on decimal mantissa
    if (raw.find('.') != std::string::npos ||
        ((raw.find('e') != std::string::npos || raw.find('E') != std::string::npos) &&
         raw.find_first_of("xXhHbBoOqQyY") == std::string::npos)) {
        tok.kind = TokenKind::Float;
        tok.floatValue = std::strtod(raw.c_str(), nullptr);
        return tok;
    }

    int base = 10;
    std::string digits = raw;
    bool hasSuffix = false;

    auto lowerRaw = [](const std::string& s) {
        std::string o = s;
        for (char& c : o) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return o;
    };
    std::string lo = lowerRaw(raw);
    char last = lo.empty() ? '\0' : lo.back();

    if (lo.size() >= 2 && lo[0] == '0' && lo[1] == 'x') {
        base = 16; digits = raw.substr(2);
    } else if (lo.size() >= 3 && lo[0] == '0' && lo[1] == 'b' && last != 'h') {
        base = 2; digits = raw.substr(2);
    } else if (lo.size() >= 2 && lo[0] == '0' && (lo[1] == 'y' || lo[1] == 'b') && last == 'h') {
        // NASM: 0BH / 0B0h -> hexadecimal because of trailing 'h'
        base = 16; digits = raw.substr(0, raw.size() - 1); hasSuffix = true;
    } else if (lo.size() >= 2 && lo[0] == '0' && lo[1] == 'y') {
        base = 2; digits = raw.substr(2);
    } else if (lo.size() >= 2 && lo[0] == '0' && (lo[1] == 'o' || lo[1] == 'q')) {
        base = 8; digits = raw.substr(2);
    } else if (lo.size() >= 3 && lo[0] == '0' && lo[1] == 'd' &&
               digits.find_first_not_of("0123456789_", 2) == std::string::npos) {
        base = 10; digits = raw.substr(2);
    } else if (last == 'h') {
        base = 16; digits = raw.substr(0, raw.size() - 1); hasSuffix = true;
    } else if (last == 'b' || last == 'y') {
        std::string body = raw.substr(0, raw.size() - 1);
        bool allBin = !body.empty();
        for (char ch : body) if (ch != '0' && ch != '1' && ch != '_') { allBin = false; break; }
        if (allBin) { base = 2; digits = body; hasSuffix = true; }
    } else if (last == 'q' || last == 'o') {
        base = 8; digits = raw.substr(0, raw.size() - 1); hasSuffix = true;
    } else if (last == 'd') {
        std::string body = raw.substr(0, raw.size() - 1);
        bool allDec = !body.empty();
        for (char ch : body) if (!std::isdigit(static_cast<unsigned char>(ch)) && ch != '_') { allDec = false; break; }
        if (allDec) { base = 10; digits = body; hasSuffix = true; }
    }

    std::string parseStr;
    for (char c : digits) if (c != '_') parseStr += c;

    if (parseStr.empty() && !hasSuffix) {
        addError("E2003", tok.line, tok.column, tok.length,
                 "Gecersiz sayi sabiti: '" + raw + "'");
        return tok;
    }

    uint64_t uv = 0;
    for (char c : parseStr) {
        uint64_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint64_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint64_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = static_cast<uint64_t>(c - 'A' + 10);
        if (d >= static_cast<uint64_t>(base)) {
            addError("E2003", tok.line, tok.column, tok.length,
                     "Sayi tabani (" + std::to_string(base) + ") icin gecersiz rakam: '" + std::string(1, c) + "'",
                     "NASM sabitleri: 0FFh, 0BH, 1010b, 0b1010, 755o, 0x1A");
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
    return tok;
}

Token Lexer::readString(char quote) {
    Token tok;
    tok.kind = TokenKind::String;
    tok.line = line_;
    tok.column = col_;
    tok.file = currentFile_;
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
    tok.file = currentFile_;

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
        tokens.push_back({k, t, 0, 0.0, false, line, col, len, currentFile_});
    };

    while (pos_ < src_.size()) {
        skipSpacesAndComments();
        if (pos_ >= src_.size()) break;

        char c = peek();
        int line = line_;
        int col = col_;

        // Preprocessor line marker: #line <num> "<file>"
        if (c == '#' && col == 1) {
            size_t end = pos_;
            while (end < src_.size() && src_[end] != '\n') ++end;
            std::string directive = src_.substr(pos_, end - pos_);
            if (directive.rfind("#line ", 0) == 0) {
                std::istringstream ls(directive.substr(6));
                int ln = 0;
                std::string fn;
                ls >> ln;
                ls >> std::ws;
                if (ls.peek() == '"') {
                    std::getline(ls, fn);
                    if (!fn.empty() && fn.front() == '"') fn.erase(fn.begin());
                    if (!fn.empty() && fn.back() == '"') fn.pop_back();
                }
                if (ln > 0) {
                    line_ = ln - 1; // advancing past this marker's newline brings us to line ln
                    if (!fn.empty()) currentFile_ = fn;
                }
                pos_ = end;
                continue;
            }
        }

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
