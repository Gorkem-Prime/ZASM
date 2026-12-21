#include "parser.h"
#include <algorithm>
#include <cctype>

namespace zasm {

Parser::Parser(const std::vector<Token>& tokens, const std::string& filePath)
    : tokens_(tokens), filePath_(filePath) {}

std::string Parser::toLower(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool Parser::isDataDirective(const std::string& lower) {
    return lower == "db" || lower == "dw" || lower == "dd" || lower == "dq" ||
           lower == "dt" || lower == "do" || lower == "ddq" || lower == "dy" || lower == "dz";
}

bool Parser::isReserveDirective(const std::string& lower) {
    return lower == "resb" || lower == "resw" || lower == "resd" || lower == "resq" ||
           lower == "rest" || lower == "reso" || lower == "resy" || lower == "resz";
}

const Token& Parser::peek(size_t offset) const {
    static const Token eofTok{TokenKind::EndOfFile, "", 0, 0.0, false, 0, 0, 1};
    if (pos_ + offset >= tokens_.size()) return eofTok;
    return tokens_[pos_ + offset];
}

const Token& Parser::advance() {
    const Token& t = peek();
    if (pos_ < tokens_.size()) pos_++;
    return t;
}

bool Parser::check(TokenKind kind) const {
    return peek().kind == kind;
}

bool Parser::match(TokenKind kind) {
    if (check(kind)) {
        advance();
        return true;
    }
    return false;
}

void Parser::skipToEndOfLine() {
    while (!check(TokenKind::NewLine) && !check(TokenKind::EndOfFile)) {
        advance();
    }
    match(TokenKind::NewLine);
}

void Parser::addError(const std::string& code, int line, int col, int len,
                      const std::string& msg, const std::string& suggestion,
                      const std::string& note) {
    errors_.push_back("Satir " + std::to_string(line) + ": " + msg);
    Diagnostic d;
    d.severity = DiagSeverity::Error;
    d.code = code;
    d.phase = "parser";
    d.file = filePath_;
    d.line = line;
    d.column = col;
    d.length = len < 1 ? 1 : len;
    d.message = msg;
    d.suggestion = suggestion;
    d.note = note;
    diagnostics_.push_back(std::move(d));
}

bool Parser::lookupRegister(const std::string& name, RegisterInfo& out) {
    static const std::unordered_map<std::string, RegisterInfo> regs = {
        // 64-bit GPRs
        {"rax", {"rax", 0, RegSize::Qword, false, false}},
        {"rcx", {"rcx", 1, RegSize::Qword, false, false}},
        {"rdx", {"rdx", 2, RegSize::Qword, false, false}},
        {"rbx", {"rbx", 3, RegSize::Qword, false, false}},
        {"rsp", {"rsp", 4, RegSize::Qword, false, false}},
        {"rbp", {"rbp", 5, RegSize::Qword, false, false}},
        {"rsi", {"rsi", 6, RegSize::Qword, false, false}},
        {"rdi", {"rdi", 7, RegSize::Qword, false, false}},
        {"r8",  {"r8",  8, RegSize::Qword, false, false}},
        {"r9",  {"r9",  9, RegSize::Qword, false, false}},
        {"r10", {"r10", 10, RegSize::Qword, false, false}},
        {"r11", {"r11", 11, RegSize::Qword, false, false}},
        {"r12", {"r12", 12, RegSize::Qword, false, false}},
        {"r13", {"r13", 13, RegSize::Qword, false, false}},
        {"r14", {"r14", 14, RegSize::Qword, false, false}},
        {"r15", {"r15", 15, RegSize::Qword, false, false}},
        {"rip", {"rip", 5, RegSize::Qword, false, true}},
        // 32-bit GPRs
        {"eax", {"eax", 0, RegSize::Dword, false, false}},
        {"ecx", {"ecx", 1, RegSize::Dword, false, false}},
        {"edx", {"edx", 2, RegSize::Dword, false, false}},
        {"ebx", {"ebx", 3, RegSize::Dword, false, false}},
        {"esp", {"esp", 4, RegSize::Dword, false, false}},
        {"ebp", {"ebp", 5, RegSize::Dword, false, false}},
        {"esi", {"esi", 6, RegSize::Dword, false, false}},
        {"edi", {"edi", 7, RegSize::Dword, false, false}},
        {"r8d", {"r8d", 8, RegSize::Dword, false, false}},
        {"r9d", {"r9d", 9, RegSize::Dword, false, false}},
        {"r10d", {"r10d", 10, RegSize::Dword, false, false}},
        {"r11d", {"r11d", 11, RegSize::Dword, false, false}},
        {"r12d", {"r12d", 12, RegSize::Dword, false, false}},
        {"r13d", {"r13d", 13, RegSize::Dword, false, false}},
        {"r14d", {"r14d", 14, RegSize::Dword, false, false}},
        {"r15d", {"r15d", 15, RegSize::Dword, false, false}},
        // 16-bit GPRs
        {"ax",   {"ax",   0, RegSize::Word, false, false}},
        {"cx",   {"cx",   1, RegSize::Word, false, false}},
        {"dx",   {"dx",   2, RegSize::Word, false, false}},
        {"bx",   {"bx",   3, RegSize::Word, false, false}},
        {"sp",   {"sp",   4, RegSize::Word, false, false}},
        {"bp",   {"bp",   5, RegSize::Word, false, false}},
        {"si",   {"si",   6, RegSize::Word, false, false}},
        {"di",   {"di",   7, RegSize::Word, false, false}},
        {"r8w",  {"r8w",  8, RegSize::Word, false, false}},
        {"r9w",  {"r9w",  9, RegSize::Word, false, false}},
        {"r10w", {"r10w", 10, RegSize::Word, false, false}},
        {"r11w", {"r11w", 11, RegSize::Word, false, false}},
        {"r12w", {"r12w", 12, RegSize::Word, false, false}},
        {"r13w", {"r13w", 13, RegSize::Word, false, false}},
        {"r14w", {"r14w", 14, RegSize::Word, false, false}},
        {"r15w", {"r15w", 15, RegSize::Word, false, false}},
        // 8-bit GPRs
        {"al",   {"al",   0, RegSize::Byte, false, false}},
        {"cl",   {"cl",   1, RegSize::Byte, false, false}},
        {"dl",   {"dl",   2, RegSize::Byte, false, false}},
        {"bl",   {"bl",   3, RegSize::Byte, false, false}},
        {"ah",   {"ah",   4, RegSize::Byte, true, false}},
        {"ch",   {"ch",   5, RegSize::Byte, true, false}},
        {"dh",   {"dh",   6, RegSize::Byte, true, false}},
        {"bh",   {"bh",   7, RegSize::Byte, true, false}},
        {"spl",  {"spl",  4, RegSize::Byte, false, false}},
        {"bpl",  {"bpl",  5, RegSize::Byte, false, false}},
        {"sil",  {"sil",  6, RegSize::Byte, false, false}},
        {"dil",  {"dil",  7, RegSize::Byte, false, false}},
        {"r8b",  {"r8b",  8, RegSize::Byte, false, false}},
        {"r9b",  {"r9b",  9, RegSize::Byte, false, false}},
        {"r10b", {"r10b", 10, RegSize::Byte, false, false}},
        {"r11b", {"r11b", 11, RegSize::Byte, false, false}},
        {"r12b", {"r12b", 12, RegSize::Byte, false, false}},
        {"r13b", {"r13b", 13, RegSize::Byte, false, false}},
        {"r14b", {"r14b", 14, RegSize::Byte, false, false}},
        {"r15b", {"r15b", 15, RegSize::Byte, false, false}},
    };

    std::string lo = toLower(name);
    auto it = regs.find(lo);
    if (it != regs.end()) {
        out = it->second;
        return true;
    }

    auto parseIdx = [](const std::string& s, const std::string& prefix, int maxVal, int& idx) -> bool {
        if (s.size() <= prefix.size() || s.compare(0, prefix.size(), prefix) != 0) return false;
        int val = 0;
        for (size_t i = prefix.size(); i < s.size(); ++i) {
            if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
            val = val * 10 + (s[i] - '0');
            if (val > maxVal) return false;
        }
        if (val < 0 || val > maxVal) return false;
        idx = val;
        return true;
    };

    int idx = 0;
    if (parseIdx(lo, "xmm", 31, idx)) {
        out = RegisterInfo{lo, static_cast<uint8_t>(idx), RegSize::Xmm, false, false, true};
        return true;
    }
    if (parseIdx(lo, "ymm", 31, idx)) {
        out = RegisterInfo{lo, static_cast<uint8_t>(idx), RegSize::Ymm, false, false, false, true};
        return true;
    }
    if (parseIdx(lo, "zmm", 31, idx)) {
        out = RegisterInfo{lo, static_cast<uint8_t>(idx), RegSize::Zmm, false, false, false, false, true};
        return true;
    }
    if (parseIdx(lo, "mm", 7, idx)) {
        out = RegisterInfo{lo, static_cast<uint8_t>(idx), RegSize::Mm, false, false, false, false, false, true};
        return true;
    }
    if (parseIdx(lo, "k", 7, idx)) {
        out = RegisterInfo{lo, static_cast<uint8_t>(idx), RegSize::Mask, false, false, false, false, false, false, true};
        return true;
    }
    if (parseIdx(lo, "cr", 8, idx) && (idx <= 4 || idx == 8)) {
        out = RegisterInfo{lo, static_cast<uint8_t>(idx), RegSize::Cr, false, false, false, false, false, false, false, true};
        return true;
    }
    if (parseIdx(lo, "dr", 7, idx)) {
        out = RegisterInfo{lo, static_cast<uint8_t>(idx), RegSize::Dr, false, false, false, false, false, false, false, false, true};
        return true;
    }
    if (parseIdx(lo, "st", 7, idx)) {
        out = RegisterInfo{lo, static_cast<uint8_t>(idx), RegSize::St, false, false, false, false, false, false, false, false, false, true};
        return true;
    }
    if (parseIdx(lo, "tmm", 7, idx)) {
        out = RegisterInfo{lo, static_cast<uint8_t>(idx), RegSize::Tmm, false, false, false, false, false, false, false, false, false, false, true};
        return true;
    }

    return false;
}

bool Parser::parseSizeKeyword(const std::string& lower, RegSize& size) {
    if (lower == "byte") { size = RegSize::Byte; return true; }
    if (lower == "word") { size = RegSize::Word; return true; }
    if (lower == "dword") { size = RegSize::Dword; return true; }
    if (lower == "qword") { size = RegSize::Qword; return true; }
    if (lower == "tword" || lower == "tbyte") { size = RegSize::Tword; return true; }
    if (lower == "xmmword" || lower == "oword" || lower == "dqword") { size = RegSize::Xmm; return true; }
    if (lower == "ymmword" || lower == "qqword") { size = RegSize::Ymm; return true; }
    if (lower == "zmmword") { size = RegSize::Zmm; return true; }
    return false;
}

int64_t Parser::parseConstExpr(int line, bool& ok) {
    ok = true;
    struct ExprParser {
        Parser& p;
        int line;
        bool& ok;

        int64_t parseOr() {
            int64_t v = parseXor();
            while (ok && p.match(TokenKind::Pipe)) v |= parseXor();
            return v;
        }
        int64_t parseXor() {
            int64_t v = parseAnd();
            while (ok && p.match(TokenKind::Caret)) v ^= parseAnd();
            return v;
        }
        int64_t parseAnd() {
            int64_t v = parseShift();
            while (ok && p.match(TokenKind::Amp)) v &= parseShift();
            return v;
        }
        int64_t parseShift() {
            int64_t v = parseAdd();
            while (ok) {
                if (p.match(TokenKind::Shl)) {
                    int64_t sh = parseAdd();
                    v = (sh >= 0 && sh < 64) ? static_cast<int64_t>(static_cast<uint64_t>(v) << sh) : 0;
                } else if (p.match(TokenKind::Shr)) {
                    int64_t sh = parseAdd();
                    v = (sh >= 0 && sh < 64) ? static_cast<int64_t>(static_cast<uint64_t>(v) >> sh) : 0;
                } else break;
            }
            return v;
        }
        int64_t parseAdd() {
            int64_t v = parseMul();
            while (ok) {
                if (p.match(TokenKind::Plus)) v += parseMul();
                else if (p.match(TokenKind::Minus)) v -= parseMul();
                else break;
            }
            return v;
        }
        int64_t parseMul() {
            int64_t v = parseUnary();
            while (ok) {
                if (p.match(TokenKind::Star)) v *= parseUnary();
                else if (p.match(TokenKind::Slash)) {
                    const Token& tok = p.peek();
                    int64_t rhs = parseUnary();
                    if (rhs == 0) {
                        p.addError("E3005", line, tok.column, tok.length,
                                   "Sabit ifadede sifira bolme hatasi.");
                        ok = false;
                        return v;
                    }
                    v /= rhs;
                } else if (p.match(TokenKind::Percent)) {
                    const Token& tok = p.peek();
                    int64_t rhs = parseUnary();
                    if (rhs == 0) {
                        p.addError("E3005", line, tok.column, tok.length,
                                   "Sabit ifadede sifira gore mod (%) hatasi.");
                        ok = false;
                        return v;
                    }
                    v %= rhs;
                } else break;
            }
            return v;
        }
        int64_t parseUnary() {
            if (p.match(TokenKind::Minus)) return -parseUnary();
            if (p.match(TokenKind::Plus)) return parseUnary();
            if (p.match(TokenKind::Tilde)) return ~parseUnary();
            if (p.match(TokenKind::LParen)) {
                int64_t v = parseOr();
                if (!p.match(TokenKind::RParen)) {
                    const Token& tok = p.peek();
                    p.addError("E3002", line, tok.column, 1,
                               "Sabit ifadede ')' parantezi eksik.",
                               "Acilan '(' parantezini ')' ile kapatin.");
                    ok = false;
                }
                return v;
            }
            if (p.check(TokenKind::Number)) {
                return p.advance().numValue;
            }
            if (p.check(TokenKind::String) && p.peek().text.size() == 1) {
                return static_cast<unsigned char>(p.advance().text[0]);
            }
            const Token& tok = p.peek();
            p.addError("E3001", line, tok.column, tok.length,
                       "Sabit sayi bekleniyordu, bulunan: '" + (tok.text.empty() ? "<satir sonu>" : tok.text) + "'",
                       "Decimal (10), hex (0x10), binary (0b1010) veya karakter ('A') kullanin.");
            ok = false;
            return 0;
        }
    };
    ExprParser ep{*this, line, ok};
    return ep.parseOr();
}

bool Parser::parseEquExpr(int line, Statement& eq) {
    eq.hasEquExpr = false;
    eq.equExpr.clear();
    eq.value = 0;

    bool first = true;
    bool hasSymbolic = false;
    int64_t constAccum = 0;

    while (!check(TokenKind::NewLine) && !check(TokenKind::EndOfFile)) {
        int sign = 1;
        if (match(TokenKind::Plus)) sign = 1;
        else if (match(TokenKind::Minus)) sign = -1;
        else if (!first) break;
        first = false;

        ExprTerm term;
        term.sign = sign;

        if (match(TokenKind::Dollar)) {
            term.isDollar = true;
            hasSymbolic = true;
            eq.equExpr.push_back(term);
        } else if (match(TokenKind::DoubleDollar)) {
            term.isDoubleDollar = true;
            hasSymbolic = true;
            eq.equExpr.push_back(term);
        } else if (check(TokenKind::Identifier)) {
            term.isLabel = true;
            term.label = advance().text;
            hasSymbolic = true;
            eq.equExpr.push_back(term);
        } else if (check(TokenKind::Number) || check(TokenKind::LParen) || check(TokenKind::Tilde)) {
            bool ok = false;
            int64_t v = parseConstExpr(line, ok);
            if (!ok) return false;
            term.value = v;
            constAccum += sign * v;
            eq.equExpr.push_back(term);
        } else if (check(TokenKind::String) && peek().text.size() == 1) {
            int64_t v = static_cast<unsigned char>(advance().text[0]);
            term.value = v;
            constAccum += sign * v;
            eq.equExpr.push_back(term);
        } else {
            const Token& tok = peek();
            addError("E3006", line, tok.column, tok.length,
                     "EQU ifadesinde gecersiz token: '" + tok.text + "'",
                     "Ornek: len equ $ - msg  veya  BUF_SIZE equ 1024");
            return false;
        }
    }

    if (hasSymbolic) eq.hasEquExpr = true;
    else eq.value = constAccum;
    return true;
}

bool Parser::parseDirective(const std::string& name, int line, int col, Statement& stmt) {
    std::string lower = toLower(name);
    stmt.line = line;
    stmt.column = col;
    stmt.length = static_cast<int>(name.size());

    if (lower == "section" || lower == "segment") {
        stmt.kind = StatementKind::DirectiveSection;
        if (check(TokenKind::Identifier) || check(TokenKind::String)) {
            stmt.sectionName = advance().text;
        } else {
            addError("E3004", line, peek().column, 1,
                     "section direktifi bir bolum adi bekliyor.",
                     "Ornek: section .text, section .data, section .bss, section .rdata");
            return false;
        }
        skipToEndOfLine();
        return true;
    }

    if (lower == "global" || lower == "globl" || lower == "export") {
        stmt.kind = StatementKind::DirectiveGlobal;
        while (check(TokenKind::Identifier)) {
            stmt.names.push_back(advance().text);
            if (!match(TokenKind::Comma)) break;
        }
        if (stmt.names.empty()) {
            addError("E3004", line, peek().column, 1,
                     "global direktifi en az bir sembol adi bekliyor.",
                     "Ornek: global _start  veya  global main, helper");
            return false;
        }
        stmt.name = stmt.names[0];
        skipToEndOfLine();
        return true;
    }

    if (lower == "extern" || lower == "extrn") {
        stmt.kind = StatementKind::DirectiveExtern;
        while (check(TokenKind::Identifier)) {
            stmt.names.push_back(advance().text);
            if (!match(TokenKind::Comma)) break;
        }
        if (stmt.names.empty()) {
            addError("E3004", line, peek().column, 1,
                     "extern direktifi en az bir sembol adi bekliyor.",
                     "Ornek: extern ExitProcess, GetStdHandle");
            return false;
        }
        stmt.name = stmt.names[0];
        skipToEndOfLine();
        return true;
    }

    if (lower == "import") {
        stmt.kind = StatementKind::DirectiveImport;
        if (check(TokenKind::Identifier) || check(TokenKind::String)) {
            stmt.name = advance().text;
        } else {
            addError("E3004", line, peek().column, 1,
                     "import direktifi DLL adi bekliyor.",
                     "Ornek: import user32.dll MessageBoxA, GetAsyncKeyState");
            return false;
        }
        match(TokenKind::Comma);
        while (check(TokenKind::Identifier)) {
            stmt.names.push_back(advance().text);
            if (!match(TokenKind::Comma)) break;
        }
        if (stmt.names.empty()) {
            addError("E3004", line, peek().column, 1,
                     "import direktifi en az bir fonksiyon adi bekliyor.",
                     "Ornek: import kernel32.dll ExitProcess");
            return false;
        }
        skipToEndOfLine();
        return true;
    }

    if (lower == "align" || lower == "alignb") {
        stmt.kind = StatementKind::DirectiveAlign;
        bool ok = false;
        stmt.value = parseConstExpr(line, ok);
        skipToEndOfLine();
        return ok;
    }

    if (isDataDirective(lower)) {
        stmt.kind = StatementKind::DirectiveData;
        if (lower == "db") stmt.dataWidth = 1;
        else if (lower == "dw") stmt.dataWidth = 2;
        else if (lower == "dd") stmt.dataWidth = 4;
        else if (lower == "dq") stmt.dataWidth = 8;
        else if (lower == "dt") stmt.dataWidth = 10;
        else if (lower == "do" || lower == "ddq") stmt.dataWidth = 16;
        else if (lower == "dy") stmt.dataWidth = 32;
        else stmt.dataWidth = 64;

        while (!check(TokenKind::NewLine) && !check(TokenKind::EndOfFile)) {
            DataItem item;
            if (check(TokenKind::String)) {
                item.isString = true;
                item.str = advance().text;
                stmt.dataItems.push_back(item);
            } else if (check(TokenKind::Float) ||
                       ((check(TokenKind::Minus) || check(TokenKind::Plus)) && peek(1).kind == TokenKind::Float)) {
                double sign = 1.0;
                if (match(TokenKind::Minus)) sign = -1.0;
                else match(TokenKind::Plus);
                item.isFloat = true;
                item.floatValue = sign * advance().floatValue;
                stmt.dataItems.push_back(item);
            } else if (check(TokenKind::Identifier)) {
                item.isLabel = true;
                item.label = advance().text;
                if (match(TokenKind::Plus)) {
                    bool ok = false;
                    item.value = parseConstExpr(line, ok);
                    if (!ok) { skipToEndOfLine(); return false; }
                } else if (match(TokenKind::Minus)) {
                    bool ok = false;
                    item.value = -parseConstExpr(line, ok);
                    if (!ok) { skipToEndOfLine(); return false; }
                }
                stmt.dataItems.push_back(item);
            } else {
                bool ok = false;
                item.value = parseConstExpr(line, ok);
                if (!ok) { skipToEndOfLine(); return false; }
                stmt.dataItems.push_back(item);
            }
            if (!match(TokenKind::Comma)) break;
        }
        skipToEndOfLine();
        return true;
    }

    if (isReserveDirective(lower)) {
        stmt.kind = StatementKind::DirectiveReserve;
        if (lower == "resb") stmt.dataWidth = 1;
        else if (lower == "resw") stmt.dataWidth = 2;
        else if (lower == "resd") stmt.dataWidth = 4;
        else if (lower == "resq") stmt.dataWidth = 8;
        else if (lower == "rest") stmt.dataWidth = 10;
        else if (lower == "reso") stmt.dataWidth = 16;
        else if (lower == "resy") stmt.dataWidth = 32;
        else stmt.dataWidth = 64;
        bool ok = false;
        stmt.value = parseConstExpr(line, ok);
        skipToEndOfLine();
        return ok;
    }

    return false;
}

bool Parser::parseDecorators(Operand& op, int line) {
    while (check(TokenKind::LBrace)) {
        const Token& lb = advance(); // '{'
        if (!check(TokenKind::Identifier) && !check(TokenKind::Number)) {
            addError("E3007", line, peek().column, 1,
                     "AVX-512 dekoratoru ({...}) icinde gecersiz ifade.",
                     "Gecerli dekoratorler: {k1}..{k7}, {z}, {sae}, {rn-sae}, {rd-sae}, {ru-sae}, {rz-sae}, {1to2/4/8/16}");
            return false;
        }
        std::string dec = toLower(advance().text);
        if (dec == "1" && check(TokenKind::Identifier)) {
            std::string tail = toLower(peek().text);
            if (tail == "to2" || tail == "to4" || tail == "to8" || tail == "to16") {
                dec += toLower(advance().text);
            }
        }
        if (match(TokenKind::Minus) && check(TokenKind::Identifier)) {
            dec += "-" + toLower(advance().text);
        }

        if (dec.size() == 2 && dec[0] == 'k' && dec[1] >= '1' && dec[1] <= '7') {
            op.opmask = static_cast<uint8_t>(dec[1] - '0');
        } else if (dec == "k0") {
            op.opmask = 0;
        } else if (dec == "z") {
            op.zeroMask = true;
        } else if (dec == "sae") {
            op.sae = true;
        } else if (dec == "rn-sae") {
            op.hasRounding = true; op.sae = true; op.rounding = 0;
        } else if (dec == "rd-sae") {
            op.hasRounding = true; op.sae = true; op.rounding = 1;
        } else if (dec == "ru-sae") {
            op.hasRounding = true; op.sae = true; op.rounding = 2;
        } else if (dec == "rz-sae") {
            op.hasRounding = true; op.sae = true; op.rounding = 3;
        } else if (dec == "1to2") {
            op.broadcast = true; op.broadcastFactor = 2;
        } else if (dec == "1to4") {
            op.broadcast = true; op.broadcastFactor = 4;
        } else if (dec == "1to8") {
            op.broadcast = true; op.broadcastFactor = 8;
        } else if (dec == "1to16") {
            op.broadcast = true; op.broadcastFactor = 16;
        } else {
            addError("E3007", line, lb.column, static_cast<int>(dec.size()) + 2,
                     "Bilinmeyen AVX-512 dekoratoru: '{" + dec + "}'",
                     "Desteklenenler: {k1}..{k7}, {z}, {sae}, {rn-sae}, {rd-sae}, {ru-sae}, {rz-sae}, {1to2}, {1to4}, {1to8}, {1to16}");
            return false;
        }

        if (!match(TokenKind::RBrace)) {
            addError("E3002", line, peek().column, 1,
                     "AVX-512 dekoratorunde '}' eksik.");
            return false;
        }
    }
    return true;
}

bool Parser::parseMemoryOperand(Operand& op, int line) {
    op.kind = OperandKind::Memory;
    advance(); // '['

    bool first = true;
    while (!check(TokenKind::RBracket) && !check(TokenKind::NewLine) && !check(TokenKind::EndOfFile)) {
        int64_t sign = 1;
        if (match(TokenKind::Plus)) {
            sign = 1;
        } else if (match(TokenKind::Minus)) {
            sign = -1;
        } else if (!first) {
            const Token& tok = peek();
            addError("E3003", line, tok.column, tok.length,
                     "Bellek isleneni icinde '+', '-' veya ']' bekleniyordu, bulunan: '" + tok.text + "'");
            return false;
        }
        first = false;

        if (check(TokenKind::Identifier)) {
            const Token& idTok = peek();
            std::string ident = advance().text;
            std::string lo = toLower(ident);
            if ((lo == "fs" || lo == "gs" || lo == "cs" || lo == "ds" || lo == "es" || lo == "ss") && check(TokenKind::Colon)) {
                advance();
                if (lo == "fs") op.mem.segPrefix = 0x64;
                else if (lo == "gs") op.mem.segPrefix = 0x65;
                else if (lo == "cs") op.mem.segPrefix = 0x2E;
                else if (lo == "ds") op.mem.segPrefix = 0x3E;
                else if (lo == "es") op.mem.segPrefix = 0x26;
                else if (lo == "ss") op.mem.segPrefix = 0x36;
                first = true;
                continue;
            }
            if (lo == "rel") {
                op.mem.ripRelative = true;
                if (check(TokenKind::Identifier)) {
                    ident = advance().text;
                } else {
                    addError("E3003", line, peek().column, 1,
                             "'rel' anahtar sozcugunden sonra etiket bekleniyordu.",
                             "Ornek: [rel mesaj]");
                    return false;
                }
            }

            RegisterInfo reg;
            if (lookupRegister(ident, reg)) {
                int scale = 1;
                if (match(TokenKind::Star)) {
                    if (!check(TokenKind::Number)) {
                        addError("E3003", line, peek().column, 1,
                                 "Olcek carpani (1, 2, 4, 8) bekleniyordu.");
                        return false;
                    }
                    const Token& scTok = advance();
                    scale = static_cast<int>(scTok.numValue);
                    if (scale != 1 && scale != 2 && scale != 4 && scale != 8) {
                        addError("E3003", line, scTok.column, scTok.length,
                                 "Gecersiz SIB olcegi: " + std::to_string(scale),
                                 "x86-64 SIB adreslemesinde sadece 1, 2, 4 veya 8 kullanilabilir.");
                        return false;
                    }
                    op.mem.hasIndex = true;
                    op.mem.index = reg;
                    op.mem.scale = scale;
                } else if (reg.isRip) {
                    op.mem.ripRelative = true;
                    op.mem.hasBase = true;
                    op.mem.base = reg;
                } else if (!op.mem.hasBase) {
                    op.mem.hasBase = true;
                    op.mem.base = reg;
                } else if (!op.mem.hasIndex) {
                    op.mem.hasIndex = true;
                    op.mem.index = reg;
                    op.mem.scale = 1;
                } else {
                    addError("E3003", line, idTok.column, idTok.length,
                             "Bellek isleneni icinde en fazla 2 yazmac (base + index*scale) olabilir.");
                    return false;
                }
            } else {
                op.mem.hasLabel = true;
                op.mem.label = ident;
                op.mem.dispSymbols.push_back({static_cast<int>(sign), ident});
            }
        } else if (check(TokenKind::Number)) {
            const Token& numTok = peek();
            int64_t val = advance().numValue;
            if (match(TokenKind::Star)) {
                if (val != 1 && val != 2 && val != 4 && val != 8) {
                    addError("E3003", line, numTok.column, numTok.length,
                             "Gecersiz SIB olcegi: " + std::to_string(val),
                             "x86-64 SIB adreslemesinde sadece 1, 2, 4 veya 8 kullanilabilir.");
                    return false;
                }
                if (check(TokenKind::Identifier)) {
                    std::string ident = advance().text;
                    RegisterInfo reg;
                    if (lookupRegister(ident, reg)) {
                        op.mem.hasIndex = true;
                        op.mem.index = reg;
                        op.mem.scale = static_cast<int>(val);
                        continue;
                    }
                }
                addError("E3003", line, peek().column, 1,
                         "Olcek carpanindan sonra yazmac bekleniyordu.");
                return false;
            }
            op.mem.disp += sign * val;
        } else {
            const Token& tok = peek();
            addError("E3003", line, tok.column, tok.length,
                     "Beklenmeyen bellek isleneni tokeni: '" + tok.text + "'");
            return false;
        }
    }

    if (!match(TokenKind::RBracket)) {
        addError("E3002", line, peek().column, 1,
                 "Bellek isleneninde kapatma parantezi ']' eksik.");
        return false;
    }
    return parseDecorators(op, line);
}

bool Parser::parseOperand(Operand& op, int line) {
    op.line = line;
    op.column = peek().column;
    op.length = peek().length;

    // Optional size keyword (byte/word/dword/qword/xmmword/ymmword/zmmword [ptr])
    if (check(TokenKind::Identifier)) {
        RegSize sz = RegSize::None;
        if (parseSizeKeyword(toLower(peek().text), sz)) {
            advance();
            if (check(TokenKind::Identifier) && toLower(peek().text) == "ptr") {
                advance();
            }
            op.sizeOverride = sz;
        }
    }

    // Optional segment prefix before '[' e.g. gs:[0x60]
    if (check(TokenKind::Identifier) && peek(1).kind == TokenKind::Colon) {
        std::string lo = toLower(peek().text);
        uint8_t seg = 0;
        if (lo == "fs") seg = 0x64;
        else if (lo == "gs") seg = 0x65;
        else if (lo == "cs") seg = 0x2E;
        else if (lo == "ds") seg = 0x3E;
        else if (lo == "es") seg = 0x26;
        else if (lo == "ss") seg = 0x36;
        if (seg != 0) {
            advance(); // segment
            advance(); // ':'
            op.mem.segPrefix = seg;
        }
    }

    if (check(TokenKind::LBracket)) {
        return parseMemoryOperand(op, line);
    }

    // Standalone rounding decorator {rn-sae}, {rd-sae}, {ru-sae}, {rz-sae}, {sae}
    if (check(TokenKind::LBrace)) {
        return parseDecorators(op, line);
    }

    if (check(TokenKind::Identifier)) {
        const Token& idTok = advance();
        std::string ident = idTok.text;
        std::string lo = toLower(ident);
        if (lo == "short" || lo == "near" || lo == "rel") {
            if (check(TokenKind::Identifier)) {
                ident = advance().text;
            }
        }
        RegisterInfo reg;
        if (lookupRegister(ident, reg)) {
            op.kind = OperandKind::Register;
            op.reg = reg;
            op.length = idTok.length;
            return parseDecorators(op, line);
        }
        op.kind = OperandKind::Label;
        op.label = ident;
        op.length = idTok.length;
        if (match(TokenKind::Plus)) {
            bool ok = false;
            op.labelOffset = parseConstExpr(line, ok);
            if (!ok) return false;
        } else if (match(TokenKind::Minus)) {
            bool ok = false;
            op.labelOffset = -parseConstExpr(line, ok);
            if (!ok) return false;
        }
        return parseDecorators(op, line);
    }

    if (check(TokenKind::Number) || check(TokenKind::Minus) || check(TokenKind::Plus) ||
        check(TokenKind::LParen) || check(TokenKind::Tilde)) {
        op.kind = OperandKind::Immediate;
        bool ok = false;
        op.imm = parseConstExpr(line, ok);
        return ok;
    }

    if (check(TokenKind::String) && !peek().text.empty() && peek().text.size() <= 8) {
        std::string s = advance().text;
        uint64_t packed = 0;
        for (size_t i = 0; i < s.size(); ++i) {
            packed |= (static_cast<uint64_t>(static_cast<unsigned char>(s[i])) << (i * 8));
        }
        op.kind = OperandKind::Immediate;
        op.imm = static_cast<int64_t>(packed);
        return true;
    }

    const Token& bad = peek();
    addError("E3001", line, bad.column, bad.length,
             "Gecersiz islenen: '" + (bad.text.empty() ? "<satir sonu>" : bad.text) + "'",
             "Yazmac, sabit sayi, etiket veya bellek adresi ([...]) bekleniyordu.");
    return false;
}

bool Parser::parseStatement(std::vector<Statement>& out) {
    while (match(TokenKind::NewLine)) {}
    if (check(TokenKind::EndOfFile)) return false;

    const Token& first = peek();
    int line = first.line;
    int col = first.column;

    if (first.kind != TokenKind::Identifier) {
        addError("E3001", line, col, first.length,
                 "Satir basinda etiket, komut veya direktif bekleniyordu: '" + first.text + "'");
        skipToEndOfLine();
        return true;
    }

    std::string firstLower = toLower(first.text);

    // Ignore harmless NASM header directives
    if (firstLower == "bits" || firstLower == "default" || firstLower == "cpu" || firstLower == "use64") {
        skipToEndOfLine();
        return true;
    }

    // 1) Explicit label with colon: "foo:"
    if (peek(1).kind == TokenKind::Colon) {
        Statement lbl;
        lbl.kind = StatementKind::Label;
        lbl.line = line;
        lbl.column = col;
        lbl.length = first.length;
        lbl.name = advance().text;
        advance(); // ':'
        out.push_back(lbl);
        if (check(TokenKind::NewLine) || check(TokenKind::EndOfFile)) {
            match(TokenKind::NewLine);
            return true;
        }
        return parseStatement(out);
    }

    // 2) "NAME equ EXPR" or "NAME = EXPR"
    if ((peek(1).kind == TokenKind::Identifier && toLower(peek(1).text) == "equ") ||
        peek(1).kind == TokenKind::Equals) {
        Statement eq;
        eq.kind = StatementKind::DirectiveEqu;
        eq.line = line;
        eq.column = col;
        eq.length = first.length;
        eq.name = advance().text;
        advance(); // 'equ' or '='
        bool ok = parseEquExpr(line, eq);
        skipToEndOfLine();
        if (ok) out.push_back(eq);
        return true;
    }

    // 3) NASM-style label WITHOUT colon before data/reserve/times
    if (peek(1).kind == TokenKind::Identifier) {
        std::string nextLower = toLower(peek(1).text);
        if (isDataDirective(nextLower) || isReserveDirective(nextLower) || nextLower == "times") {
            Statement lbl;
            lbl.kind = StatementKind::Label;
            lbl.line = line;
            lbl.column = col;
            lbl.length = first.length;
            lbl.name = advance().text;
            out.push_back(lbl);

            if (nextLower == "times") return parseStatement(out);

            Statement dir;
            const Token& dt = advance();
            if (parseDirective(dt.text, line, dt.column, dir)) {
                out.push_back(dir);
            }
            return true;
        }
    }

    // 4) "times N <stmt>"
    if (firstLower == "times") {
        advance();
        bool ok = false;
        int64_t count = parseConstExpr(line, ok);
        if (!ok || count < 0) {
            if (ok && count < 0) {
                addError("E3004", line, col, 5, "times sayisi negatif olamaz: " + std::to_string(count));
            }
            skipToEndOfLine();
            return true;
        }
        Statement ts;
        ts.kind = StatementKind::DirectiveTimes;
        ts.line = line;
        ts.column = col;
        ts.value = count;
        parseStatement(ts.innerStatements);
        out.push_back(ts);
        return true;
    }

    const Token& wordTok = advance();
    std::string word = wordTok.text;
    std::string lower = toLower(word);

    // 5) Standalone directives
    if (lower == "section" || lower == "segment" || lower == "global" || lower == "globl" ||
        lower == "export" || lower == "extern" || lower == "extrn" || lower == "import" ||
        lower == "align" || lower == "alignb" || isDataDirective(lower) || isReserveDirective(lower)) {
        Statement dir;
        if (parseDirective(word, line, wordTok.column, dir)) {
            out.push_back(dir);
        }
        return true;
    }

    // 6) Optional instruction prefixes
    std::string prefix;
    if (lower == "rep" || lower == "repe" || lower == "repz" || lower == "repne" ||
        lower == "repnz" || lower == "lock" || lower == "xacquire" || lower == "xrelease" ||
        lower == "notrack") {
        prefix = lower;
        if (check(TokenKind::Identifier)) {
            const Token& nextTok = advance();
            lower = toLower(nextTok.text);
            col = nextTok.column;
        } else {
            addError("E3001", line, peek().column, 1,
                     "On ek ('" + prefix + "') sonrasi komut bekleniyordu.",
                     "Ornek: rep movsb  veya  lock xadd [rcx], rax");
            skipToEndOfLine();
            return true;
        }
    }

    // 7) Regular instruction
    Statement inst;
    inst.kind = StatementKind::Instruction;
    inst.line = line;
    inst.column = col;
    inst.length = static_cast<int>(lower.size());
    inst.name = lower;
    inst.prefix = prefix;

    while (!check(TokenKind::NewLine) && !check(TokenKind::EndOfFile)) {
        Operand op;
        if (!parseOperand(op, line)) {
            skipToEndOfLine();
            return true;
        }
        inst.operands.push_back(op);
        if (!match(TokenKind::Comma)) break;
    }
    skipToEndOfLine();
    out.push_back(inst);
    return true;
}

std::vector<Statement> Parser::parse() {
    std::vector<Statement> stmts;
    while (!check(TokenKind::EndOfFile)) {
        if (!parseStatement(stmts)) break;
    }
    return stmts;
}

} // namespace zasm
