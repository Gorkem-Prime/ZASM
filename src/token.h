#pragma once

#include <cstdint>
#include <string>

namespace zasm {

enum class TokenKind {
    EndOfFile,
    NewLine,
    Identifier,
    Number,
    Float,
    String,
    Colon,        // :
    Comma,        // ,
    LBracket,     // [
    RBracket,     // ]
    LBrace,       // {
    RBrace,       // }
    Plus,         // +
    Minus,        // -
    Star,         // *
    Slash,        // /
    Percent,      // %
    LParen,       // (
    RParen,       // )
    Pipe,         // |
    Amp,          // &
    Caret,        // ^
    Tilde,        // ~
    Shl,          // <<
    Shr,          // >>
    Equals,       // =
    Dot,          // .
    Dollar,       // $
    DoubleDollar  // $$
};

struct Token {
    TokenKind kind = TokenKind::EndOfFile;
    std::string text;
    int64_t numValue = 0;
    double floatValue = 0.0;
    bool isUnsigned = false;
    int line = 1;
    int column = 1;
    int length = 1;
    std::string file;
};

} // namespace zasm
