#pragma once

#include "token.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace zasm {

struct ExprResult {
    bool ok = true;
    int64_t value = 0;
    std::string error;
    int column = 1;
    int length = 1;
};

// Evaluates NASM-like constant expressions (with optional symbol resolution).
class ExprEvaluator {
public:
    using Resolver = std::function<bool(const std::string&, int64_t&)>;

    ExprEvaluator(const std::vector<Token>& tokens, int64_t currentOffset, Resolver resolver)
        : toks_(tokens), curOffset_(currentOffset), resolver_(std::move(resolver)) {}

    ExprResult evaluate() {
        pos_ = 0;
        ExprResult r;
        if (toks_.empty()) {
            r.ok = false;
            r.error = "Bos sabit ifade.";
            return r;
        }
        r.value = parseOr(r);
        if (r.ok && pos_ < toks_.size()) {
            fail(r, "Ifadede beklenmeyen token: '" + toks_[pos_].text + "'");
        }
        return r;
    }

private:
    const std::vector<Token>& toks_;
    int64_t curOffset_ = 0;
    Resolver resolver_;
    size_t pos_ = 0;

    const Token& peek() const {
        static const Token eof{TokenKind::EndOfFile, "", 0, 0.0, false, 0, 0, 1};
        return pos_ < toks_.size() ? toks_[pos_] : eof;
    }
    bool match(TokenKind k) {
        if (peek().kind == k) { ++pos_; return true; }
        return false;
    }
    void fail(ExprResult& r, const std::string& msg) {
        if (!r.ok) return;
        r.ok = false;
        r.error = msg;
        r.column = peek().column;
        r.length = peek().length < 1 ? 1 : peek().length;
    }

    int64_t parseOr(ExprResult& r) {
        int64_t v = parseXor(r);
        while (r.ok && match(TokenKind::Pipe)) v |= parseXor(r);
        return v;
    }
    int64_t parseXor(ExprResult& r) {
        int64_t v = parseAnd(r);
        while (r.ok && match(TokenKind::Caret)) v ^= parseAnd(r);
        return v;
    }
    int64_t parseAnd(ExprResult& r) {
        int64_t v = parseShift(r);
        while (r.ok && match(TokenKind::Amp)) v &= parseShift(r);
        return v;
    }
    int64_t parseShift(ExprResult& r) {
        int64_t v = parseAdd(r);
        while (r.ok) {
            if (match(TokenKind::Shl)) {
                int64_t sh = parseAdd(r);
                v = (sh >= 0 && sh < 64) ? static_cast<int64_t>(static_cast<uint64_t>(v) << sh) : 0;
            } else if (match(TokenKind::Shr)) {
                int64_t sh = parseAdd(r);
                v = (sh >= 0 && sh < 64) ? static_cast<int64_t>(static_cast<uint64_t>(v) >> sh) : 0;
            } else break;
        }
        return v;
    }
    int64_t parseAdd(ExprResult& r) {
        int64_t v = parseMul(r);
        while (r.ok) {
            if (match(TokenKind::Plus)) v += parseMul(r);
            else if (match(TokenKind::Minus)) v -= parseMul(r);
            else break;
        }
        return v;
    }
    int64_t parseMul(ExprResult& r) {
        int64_t v = parseUnary(r);
        while (r.ok) {
            if (match(TokenKind::Star)) v *= parseUnary(r);
            else if (match(TokenKind::Slash) || match(TokenKind::Percent)) {
                bool isMod = (toks_[pos_ - 1].kind == TokenKind::Percent);
                int64_t rhs = parseUnary(r);
                if (rhs == 0) {
                    fail(r, "Sabit ifadede sifira bolme.");
                    return v;
                }
                v = isMod ? (v % rhs) : (v / rhs);
            } else break;
        }
        return v;
    }
    int64_t parseUnary(ExprResult& r) {
        if (match(TokenKind::Minus)) return -parseUnary(r);
        if (match(TokenKind::Plus)) return parseUnary(r);
        if (match(TokenKind::Tilde)) return ~parseUnary(r);
        if (match(TokenKind::LParen)) {
            int64_t v = parseOr(r);
            if (r.ok && !match(TokenKind::RParen)) fail(r, "Sabit ifadede ')' eksik.");
            return v;
        }
        const Token& t = peek();
        if (t.kind == TokenKind::Number) { ++pos_; return t.numValue; }
        if (t.kind == TokenKind::String) {
            ++pos_;
            uint64_t packed = 0;
            size_t n = std::min<size_t>(t.text.size(), 8);
            for (size_t i = 0; i < n; ++i)
                packed |= (static_cast<uint64_t>(static_cast<unsigned char>(t.text[i])) << (i * 8));
            return static_cast<int64_t>(packed);
        }
        if (t.kind == TokenKind::Dollar) { ++pos_; return curOffset_; }
        if (t.kind == TokenKind::DoubleDollar) { ++pos_; return 0; }
        if (t.kind == TokenKind::Identifier) {
            ++pos_;
            int64_t val = 0;
            if (resolver_ && resolver_(t.text, val)) return val;
            fail(r, "Sabit ifadede tanimsiz sembol: '" + t.text + "'");
            return 0;
        }
        fail(r, "Sabit sayi bekleniyordu, bulunan: '" + (t.text.empty() ? "<satir sonu>" : t.text) + "'");
        return 0;
    }
};

} // namespace zasm
