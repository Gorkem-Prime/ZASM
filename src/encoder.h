#pragma once

#include "ast.h"
#include "diagnostics.h"
#include <string>
#include <vector>

namespace zasm {

class Encoder {
public:
    void setFilePath(const std::string& path) { filePath_ = path; }
    void setFlatBin(bool v) { flatBin_ = v; }
    CpuMode mode() const { return mode_; }
    AssembleResult assemble(const std::vector<Statement>& statements);
    static const std::vector<std::string>& supportedMnemonics();

private:
    AssembleResult result_;
    std::string filePath_;
    std::string currentFile_;
    std::string currentSection_ = ".text";
    std::string lastGlobalLabel_;
    CpuMode mode_ = CpuMode::Bits64;
    bool flatBin_ = false;
    int pass_ = 1;

    SectionData& getOrCreateSection(const std::string& name);
    Symbol& getOrCreateSymbol(const std::string& name);
    void addError(const std::string& code, int line, int col, int len,
                  const std::string& msg, const std::string& suggestion = "",
                  const std::string& note = "");
    void addWarning(const std::string& code, int line, int col, int len,
                    const std::string& msg, const std::string& suggestion = "",
                    const std::string& note = "");
    std::string resolveLocalLabel(const std::string& name) const;
    bool resolveConstant(const std::string& name, int64_t& out) const;
    bool getSymbolOffset(const std::string& name, const std::string& curSec, uint64_t& outOffset, bool& sameSection, bool& isExtern) const;
    bool evalEquExpr(const Statement& stmt, const SectionData& sec, int64_t& out);
    bool evalTokens(const std::vector<Token>& toks, int line, const SectionData& sec, int64_t& out, bool reportErrors = true);
    size_t logicalSize(const SectionData& sec) const;
    void materialize(SectionData& sec);
    int64_t resolveMemDisp(const Operand& rmOp, int line, const SectionData& sec, bool& ok);

    void runPass(const std::vector<Statement>& statements, int pass);
    void processStatement(const Statement& stmt);
    void emitData(const Statement& stmt, SectionData& sec);
    void emitReserve(const Statement& stmt, SectionData& sec);
    void emitAlign(const Statement& stmt, SectionData& sec);
    void emitInstruction(const Statement& stmt, SectionData& sec);

    // Byte emission helpers
    static void emitU8(std::vector<uint8_t>& buf, uint8_t v);
    static void emitU16(std::vector<uint8_t>& buf, uint16_t v);
    static void emitU32(std::vector<uint8_t>& buf, uint32_t v);
    static void emitU64(std::vector<uint8_t>& buf, uint64_t v);
    static void emitImm(std::vector<uint8_t>& buf, int64_t v, int width);

    // REX / ModRM / SIB helpers
    static uint8_t makeRex(bool w, bool r, bool x, bool b);
    static uint8_t makeModRM(uint8_t mod, uint8_t reg, uint8_t rm);
    static uint8_t makeSIB(uint8_t scale, uint8_t index, uint8_t base);
    static bool fitsImm8(int64_t v);
    static bool fitsImm32(int64_t v);
    bool validateRexAndHighByte(uint8_t rex, bool needByteRex,
                                const Operand* opA, const Operand* opB,
                                int line);
    void validateImmFits(int64_t imm, RegSize sz, const Operand& immOp, int line);

    void emitModRMAndMem(
        SectionData& sec,
        uint8_t regField,
        const Operand& rmOp,
        int line,
        bool forceW = false,
        bool emitOpSize16 = false,
        uint8_t op1 = 0,
        uint8_t op2 = 0,
        bool hasOp2 = false,
        int trailingImmBytes = 0,
        bool byteOp = false
    );

    void emitMemTail(SectionData& sec, uint8_t regField, const Operand& rmOp, int line, int trailingImmBytes = 0);

    void emitVex3(
        SectionData& sec,
        uint8_t mmmmm, uint8_t pp, bool w, bool L,
        uint8_t dstReg, uint8_t vvvv, const Operand& rmOp,
        uint8_t opcode, int line, int trailingImm = 0
    );

    void emitEvex(
        SectionData& sec,
        uint8_t mm, uint8_t pp, bool w, uint8_t LL,
        uint8_t dstReg, uint8_t vvvv, const Operand& rmOp,
        uint8_t opcode,
        uint8_t opmask, bool zeroMask, bool bBit,
        int line, int trailingImm = 0, int disp8Scale = 0
    );

    void emitRel32Target(SectionData& sec, const std::string& rawLabel, int64_t addend, int line, int col = 0, int len = 1);

    // 16/32-bit legacy mode encoder
    void emitInstructionLegacy(const Statement& stmt, SectionData& sec);
    void emitLegacyMemTail(SectionData& sec, uint8_t regField, const Operand& rmOp, int line, int trailingImmBytes = 0);
    void emitLegacyPrefixes(SectionData& sec, const Operand& rmOp, int opSize, bool addr16, uint8_t segOverride = 0);
    bool legacyResolveImmediate(const Operand& op, int line, const SectionData& sec, int64_t& out);
    void emitLegacyBranch(const Statement& stmt, SectionData& sec, const std::vector<Operand>& rops);
    void emitLegacyAlu(const Statement& stmt, SectionData& sec, const std::vector<Operand>& rops);
    void emitLegacyGroup(const Statement& stmt, SectionData& sec, const std::vector<Operand>& rops);
};

} // namespace zasm
