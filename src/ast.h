#pragma once

#include "diagnostics.h"
#include "token.h"
#include <cstdint>
#include <string>
#include <vector>

namespace zasm {

enum class RegSize : uint8_t {
    None = 0,
    Byte = 1,
    Word = 2,
    Dword = 4,
    Qword = 8,
    Tword = 10,
    Xmm = 16,
    Ymm = 32,
    Zmm = 64,
    Mm = 80,
    Mask = 90,
    Cr = 100,
    Dr = 101,
    St = 102,
    Tmm = 103,
    Segment = 104
};

struct RegisterInfo {
    std::string name;
    uint8_t code = 0;        // 0..31
    RegSize size = RegSize::None;
    bool isHighByte = false; // ah, bh, ch, dh
    bool isRip = false;
    bool isXmm = false;
    bool isYmm = false;
    bool isZmm = false;
    bool isMm = false;
    bool isMask = false;
    bool isCr = false;
    bool isDr = false;
    bool isSt = false;
    bool isTmm = false;
};

enum class OperandKind {
    None,
    Register,
    Immediate,
    Memory,
    Label
};

enum class CpuMode : uint8_t {
    Bits16 = 16,
    Bits32 = 32,
    Bits64 = 64
};

enum class JumpHint : uint8_t {
    Default,
    Short,
    Near,
    Far
};

struct MemoryOperand {
    bool hasBase = false;
    RegisterInfo base;
    bool hasIndex = false;
    RegisterInfo index;
    int scale = 1; // 1, 2, 4, 8
    int64_t disp = 0;
    bool hasLabel = false;
    std::string label;
    std::vector<std::pair<int, std::string>> dispSymbols;
    std::vector<Token> dispExprTokens;
    bool hasDispExpr = false;
    bool ripRelative = false;
    uint8_t segPrefix = 0; // 0 = none, 0x64 = fs:, 0x65 = gs:, etc.
};

struct Operand {
    OperandKind kind = OperandKind::None;
    RegSize sizeOverride = RegSize::None; // byte/word/dword/qword/xmmword/ymmword/zmmword ptr
    RegisterInfo reg;
    int64_t imm = 0;
    std::string label;
    int64_t labelOffset = 0;
    MemoryOperand mem;

    // AVX-512 EVEX decorators
    uint8_t opmask = 0;      // 0 = none, 1..7 = {k1}..{k7}
    bool zeroMask = false;   // {z}
    bool broadcast = false;  // {1to2}, {1to4}, {1to8}, {1to16}
    int broadcastFactor = 0; // 2, 4, 8, 16
    bool sae = false;        // {sae}
    bool hasRounding = false;// {rn-sae}, {rd-sae}, {ru-sae}, {rz-sae}
    uint8_t rounding = 0;    // 0=rn, 1=rd, 2=ru, 3=rz

    // Legacy (16/32-bit) jump distance hint and far-pointer support
    JumpHint jumpHint = JumpHint::Default;
    bool isFar = false;
    std::string farSegLabel;
    int64_t farSegImm = 0;
    bool farSegIsLabel = false;

    // Raw expression tokens for deferred (symbol-aware) evaluation
    std::vector<Token> exprTokens;
    bool hasExpr = false;

    // Source location for accurate diagnostics
    int line = 0;
    int column = 0;
    int length = 1;
};

struct ExprTerm {
    bool isLabel = false;
    bool isDollar = false;
    bool isDoubleDollar = false;
    int sign = 1;
    int64_t value = 0;
    std::string label;
};

enum class StatementKind {
    Label,
    Instruction,
    DirectiveSection,
    DirectiveGlobal,
    DirectiveExtern,
    DirectiveImport,
    DirectiveEqu,
    DirectiveData,     // db, dw, dd, dq, dt, do, dy, dz
    DirectiveReserve,  // resb, resw, resd, resq, rest, reso, resy, resz
    DirectiveAlign,
    DirectiveTimes,
    DirectiveBits,
    DirectiveOrg,
    DirectiveAbsolute
};

struct DataItem {
    bool isString = false;
    std::string str;
    int64_t value = 0;
    bool isFloat = false;
    double floatValue = 0.0;
    bool isLabel = false;
    std::string label;
    std::vector<Token> exprTokens;
    bool hasExpr = false;
};

struct Statement {
    StatementKind kind = StatementKind::Instruction;
    int line = 0;
    int column = 0;
    int length = 1;
    std::string file;
    std::string sectionName;
    std::string name;
    std::vector<std::string> names;
    std::vector<Operand> operands;
    int dataWidth = 1; // 1, 2, 4, 8, 10, 16, 32, 64
    std::vector<DataItem> dataItems;
    int64_t value = 0;
    std::vector<ExprTerm> equExpr;
    bool hasEquExpr = false;
    std::vector<Token> equTokens;
    bool hasEquTokens = false;
    std::string prefix;
    std::vector<Statement> innerStatements;
};

enum class SectionKind {
    Text,
    Data,
    Bss,
    Rdata
};

struct Relocation {
    uint32_t offset = 0;
    std::string symbolName;
    enum class Type : uint16_t {
        Rel32 = 0x0004,
        Addr64 = 0x0001,
        Addr32NB = 0x0003
    } type = Type::Rel32;
    int64_t addend = 0;
};

struct SectionData {
    std::string name;
    SectionKind kind = SectionKind::Text;
    std::vector<uint8_t> bytes;
    uint32_t bssSize = 0;
    std::vector<Relocation> relocs;
    uint32_t virtualAddress = 0;
    uint32_t bssTail = 0; // uninitialized bytes that only advance the address in flat binary
};

struct Symbol {
    std::string name;
    std::string sectionName;
    std::string importDll;
    uint64_t offset = 0;
    bool isGlobal = false;
    bool isExtern = false;
    bool isAbsolute = false;
    bool defined = false;
};

struct ListingEntry {
    std::string file;
    std::string section;
    int line = 0;
    uint64_t offset = 0;
    std::vector<uint8_t> bytes;
};

struct AssembleResult {
    bool success = false;
    std::vector<std::string> errors;
    std::vector<Diagnostic> diagnostics;
    std::vector<SectionData> sections;
    std::vector<Symbol> symbols;
    std::vector<ListingEntry> listing;
    std::string entryPoint;

    SectionData* findSection(const std::string& n) {
        for (auto& s : sections) {
            if (s.name == n) return &s;
        }
        return nullptr;
    }

    const SectionData* findSection(const std::string& n) const {
        for (const auto& s : sections) {
            if (s.name == n) return &s;
        }
        return nullptr;
    }

    Symbol* findSymbol(const std::string& n) {
        for (auto& s : symbols) {
            if (s.name == n) return &s;
        }
        return nullptr;
    }

    const Symbol* findSymbol(const std::string& n) const {
        for (const auto& s : symbols) {
            if (s.name == n) return &s;
        }
        return nullptr;
    }
};

} // namespace zasm
