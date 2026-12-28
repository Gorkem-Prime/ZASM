#include "encoder.h"
#include "expr.h"
#include <algorithm>
#include <cstring>
#include <functional>
#include <set>
#include <unordered_map>

namespace zasm {

void Encoder::emitU8(std::vector<uint8_t>& buf, uint8_t v) {
    buf.push_back(v);
}

void Encoder::emitU16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFF));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

void Encoder::emitU32(std::vector<uint8_t>& buf, uint32_t v) {
    for (int i = 0; i < 4; ++i) buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
}

void Encoder::emitU64(std::vector<uint8_t>& buf, uint64_t v) {
    for (int i = 0; i < 8; ++i) buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
}

void Encoder::emitImm(std::vector<uint8_t>& buf, int64_t v, int width) {
    for (int i = 0; i < width; ++i) buf.push_back(static_cast<uint8_t>((static_cast<uint64_t>(v) >> (i * 8)) & 0xFF));
}

uint8_t Encoder::makeRex(bool w, bool r, bool x, bool b) {
    return static_cast<uint8_t>(0x40 | (w ? 8 : 0) | (r ? 4 : 0) | (x ? 2 : 0) | (b ? 1 : 0));
}

uint8_t Encoder::makeModRM(uint8_t mod, uint8_t reg, uint8_t rm) {
    return static_cast<uint8_t>(((mod & 3) << 6) | ((reg & 7) << 3) | (rm & 7));
}

uint8_t Encoder::makeSIB(uint8_t scale, uint8_t index, uint8_t base) {
    uint8_t ss = 0;
    if (scale == 2) ss = 1;
    else if (scale == 4) ss = 2;
    else if (scale == 8) ss = 3;
    return static_cast<uint8_t>((ss << 6) | ((index & 7) << 3) | (base & 7));
}

bool Encoder::fitsImm8(int64_t v) {
    return v >= -128 && v <= 127;
}

bool Encoder::fitsImm32(int64_t v) {
    return v >= -2147483648LL && v <= 2147483647LL;
}

SectionData& Encoder::getOrCreateSection(const std::string& name) {
    if (auto* s = result_.findSection(name)) return *s;
    SectionData sec;
    sec.name = name;
    if (name == ".text" || name == ".code") sec.kind = SectionKind::Text;
    else if (name == ".bss") sec.kind = SectionKind::Bss;
    else if (name == ".rdata" || name == ".rodata") sec.kind = SectionKind::Rdata;
    else sec.kind = SectionKind::Data;
    result_.sections.push_back(sec);
    return result_.sections.back();
}

Symbol& Encoder::getOrCreateSymbol(const std::string& name) {
    if (auto* s = result_.findSymbol(name)) return *s;
    Symbol sym;
    sym.name = name;
    result_.symbols.push_back(sym);
    return result_.symbols.back();
}

void Encoder::addError(const std::string& code, int line, int col, int len,
                       const std::string& msg, const std::string& suggestion,
                       const std::string& note) {
    if (pass_ == 2) {
        result_.errors.push_back("Satir " + std::to_string(line) + ": " + msg);
        Diagnostic d;
        d.severity = DiagSeverity::Error;
        d.code = code;
        d.phase = "encoder";
        d.file = currentFile_.empty() ? filePath_ : currentFile_;
        d.line = line;
        d.column = col;
        d.length = len < 1 ? 1 : len;
        d.message = msg;
        d.suggestion = suggestion;
        d.note = note;
        result_.diagnostics.push_back(std::move(d));
    }
}

void Encoder::addWarning(const std::string& code, int line, int col, int len,
                         const std::string& msg, const std::string& suggestion,
                         const std::string& note) {
    if (pass_ == 2) {
        Diagnostic d;
        d.severity = DiagSeverity::Warning;
        d.code = code;
        d.phase = "encoder";
        d.file = currentFile_.empty() ? filePath_ : currentFile_;
        d.line = line;
        d.column = col;
        d.length = len < 1 ? 1 : len;
        d.message = msg;
        d.suggestion = suggestion;
        d.note = note;
        result_.diagnostics.push_back(std::move(d));
    }
}

std::string Encoder::resolveLocalLabel(const std::string& name) const {
    if (!name.empty() && name[0] == '.' && !lastGlobalLabel_.empty()) {
        return lastGlobalLabel_ + name;
    }
    return name;
}

bool Encoder::resolveConstant(const std::string& name, int64_t& out) const {
    const Symbol* sym = result_.findSymbol(name);
    if (sym && sym->isAbsolute && sym->defined) {
        out = static_cast<int64_t>(sym->offset);
        return true;
    }
    return false;
}

bool Encoder::getSymbolOffset(const std::string& name, const std::string& curSec,
                              uint64_t& outOffset, bool& sameSection, bool& isExtern) const {
    std::string full = resolveLocalLabel(name);
    const Symbol* sym = result_.findSymbol(full);
    if (!sym) return false;
    isExtern = sym->isExtern || !sym->defined;
    if (isExtern) {
        outOffset = 0;
        sameSection = false;
        return true;
    }
    outOffset = sym->offset;
    sameSection = (sym->sectionName == curSec);
    return true;
}

size_t Encoder::logicalSize(const SectionData& sec) const {
    if (flatBin_) return sec.bytes.size() + sec.bssTail;
    return (sec.kind == SectionKind::Bss) ? sec.bssSize : sec.bytes.size();
}

void Encoder::materialize(SectionData& sec) {
    if (flatBin_ && sec.bssTail > 0) {
        sec.bytes.resize(sec.bytes.size() + sec.bssTail, 0);
        sec.bssTail = 0;
    }
}

bool Encoder::evalTokens(const std::vector<Token>& toks, int line, const SectionData& sec,
                         int64_t& out, bool reportErrors) {
    auto resolver = [&](const std::string& name, int64_t& val) -> bool {
        std::string full = resolveLocalLabel(name);
        const Symbol* sym = result_.findSymbol(full);
        if (!sym || !sym->defined) return false;
        val = static_cast<int64_t>(sym->offset);
        return true;
    };
    ExprEvaluator ev(toks, static_cast<int64_t>(logicalSize(sec)), resolver);
    ExprResult r = ev.evaluate();
    if (!r.ok) {
        if (pass_ == 1) {
            out = 0;
            return true; // keep pass 1 byte counts identical to pass 2
        }
        if (reportErrors) {
            addError("E4003", line, r.column, r.length, r.error);
        }
        return false;
    }
    out = r.value;
    return true;
}

int64_t Encoder::resolveMemDisp(const Operand& rmOp, int line, const SectionData& sec, bool& ok) {
    ok = true;
    int64_t disp = rmOp.mem.disp;
    for (const auto& ds : rmOp.mem.dispSymbols) {
        int64_t cval = 0;
        if (resolveConstant(ds.second, cval)) disp += ds.first * cval;
        else { ok = false; addError("E4003", line, rmOp.column, rmOp.length,
                                    "Bellek yerdegistirmesinde tanimsiz sabit: '" + ds.second + "'"); }
    }
    if (rmOp.mem.hasDispExpr) {
        int64_t v = 0;
        if (evalTokens(rmOp.mem.dispExprTokens, line, sec, v)) disp += v;
        else ok = false;
    }
    return disp;
}

bool Encoder::evalEquExpr(const Statement& stmt, const SectionData& sec, int64_t& out) {
    if (stmt.hasEquTokens) {
        return evalTokens(stmt.equTokens, stmt.line, sec, out);
    }
    int64_t curOff = static_cast<int64_t>(logicalSize(sec));
    int64_t total = 0;
    for (const auto& t : stmt.equExpr) {
        if (t.isDollar) total += t.sign * curOff;
        else if (t.isDoubleDollar) total += 0;
        else if (t.isLabel) {
            std::string full = resolveLocalLabel(t.label);
            const Symbol* sym = result_.findSymbol(full);
            if (!sym || !sym->defined) {
                addError("E4003", stmt.line, stmt.column, stmt.length,
                         "EQU ifadesinde tanimsiz sembol: '" + full + "'");
                return false;
            }
            total += t.sign * static_cast<int64_t>(sym->offset);
        } else {
            total += t.sign * t.value;
        }
    }
    out = total;
    return true;
}

void Encoder::emitMemTail(SectionData& sec, uint8_t regField, const Operand& rmOp, int line, int trailingImmBytes) {
    materialize(sec);
    if (rmOp.kind == OperandKind::Register) {
        emitU8(sec.bytes, makeModRM(3, regField & 7, rmOp.reg.code & 7));
        return;
    }
    if (rmOp.kind != OperandKind::Memory) {
        addError("E4002", line, rmOp.column, rmOp.length,
                 "Bellek adresi ([...]) veya yazmac isleneni bekleniyordu.");
        return;
    }

    const MemoryOperand& mem = rmOp.mem;
    if (mem.ripRelative || (!mem.hasBase && !mem.hasIndex && mem.hasLabel)) {
        emitU8(sec.bytes, makeModRM(0, regField & 7, 5));
        if (mem.hasLabel) {
            std::string fullName = resolveLocalLabel(mem.label);
            uint32_t patchOff = static_cast<uint32_t>(sec.bytes.size());
            if (pass_ == 2) {
                uint64_t symOff = 0;
                bool sameSec = false;
                bool isExt = false;
                if (getSymbolOffset(mem.label, sec.name, symOff, sameSec, isExt) && sameSec && !isExt) {
                    int64_t nextRip = static_cast<int64_t>(patchOff + 4 + trailingImmBytes);
                    int32_t disp = static_cast<int32_t>(static_cast<int64_t>(symOff) + mem.disp - nextRip);
                    emitU32(sec.bytes, static_cast<uint32_t>(disp));
                } else {
                    if (!result_.findSymbol(fullName)) {
                        std::vector<std::string> syms;
                        for (const auto& s : result_.symbols) syms.push_back(s.name);
                        std::string close = DiagnosticEngine::findClosest(fullName, syms);
                        std::string hint = close.empty() ? "" : "Bunu mu demek istediniz: '" + close + "'?";
                        addError("E4003", line, rmOp.column, rmOp.length,
                                 "Tanimsiz sembol: '" + fullName + "'", hint);
                    }
                    Relocation rel;
                    rel.offset = patchOff;
                    rel.symbolName = fullName;
                    rel.type = Relocation::Type::Rel32;
                    rel.addend = mem.disp - trailingImmBytes;
                    sec.relocs.push_back(rel);
                    emitU32(sec.bytes, 0);
                }
            } else {
                emitU32(sec.bytes, 0);
            }
        } else {
            emitU32(sec.bytes, static_cast<uint32_t>(mem.disp));
        }
        return;
    }

    bool dispOk = true;
    int64_t disp = resolveMemDisp(rmOp, line, sec, dispOk);
    if (!dispOk) disp = 0;
    if (mem.hasIndex && (mem.index.code & 7) == 4 && mem.index.code < 8) {
        addError("E4002", line, rmOp.column, rmOp.length,
                 "x86-64 SIB adreslemesinde 'rsp'/'esp' indeks yazmaci olarak kullanilamaz.");
        return;
    }

    bool needSIB = mem.hasIndex || (mem.hasBase && (mem.base.code & 7) == 4) || (!mem.hasBase && !mem.hasIndex);
    if (!mem.hasBase && !mem.hasIndex) {
        emitU8(sec.bytes, makeModRM(0, regField & 7, 4));
        emitU8(sec.bytes, makeSIB(1, 4, 5));
        emitU32(sec.bytes, static_cast<uint32_t>(disp));
        return;
    }

    bool baseIsRbpOrR13 = mem.hasBase && ((mem.base.code & 7) == 5);
    uint8_t mod = 0;
    if (!mem.hasBase) mod = 0;
    else if (disp == 0 && !baseIsRbpOrR13) mod = 0;
    else if (fitsImm8(disp)) mod = 1;
    else mod = 2;

    if (needSIB) {
        uint8_t baseCode = mem.hasBase ? (mem.base.code & 7) : 5;
        uint8_t idxCode = mem.hasIndex ? (mem.index.code & 7) : 4;
        emitU8(sec.bytes, makeModRM(mod, regField & 7, 4));
        emitU8(sec.bytes, makeSIB(static_cast<uint8_t>(mem.scale), idxCode, baseCode));
    } else {
        emitU8(sec.bytes, makeModRM(mod, regField & 7, mem.base.code & 7));
    }

    if (!mem.hasBase) emitU32(sec.bytes, static_cast<uint32_t>(disp));
    else if (mod == 1) emitU8(sec.bytes, static_cast<uint8_t>(disp & 0xFF));
    else if (mod == 2) emitU32(sec.bytes, static_cast<uint32_t>(disp));
}

static bool isRexOnlyByteReg(const RegisterInfo& r) {
    return r.size == RegSize::Byte && !r.isHighByte && r.code >= 4;
}

static bool operandUsesHighByte(const Operand* op) {
    return op && op->kind == OperandKind::Register &&
           op->reg.size == RegSize::Byte && op->reg.isHighByte;
}

bool Encoder::validateRexAndHighByte(uint8_t rex, bool needByteRex,
                                     const Operand* opA, const Operand* opB,
                                     int line) {
    bool hasHighByte = operandUsesHighByte(opA) || operandUsesHighByte(opB);
    if (!hasHighByte) return true;

    bool needsRex = (rex != 0x40) || needByteRex;
    if (opA && opA->kind == OperandKind::Register && isRexOnlyByteReg(opA->reg)) needsRex = true;
    if (opB && opB->kind == OperandKind::Register && isRexOnlyByteReg(opB->reg)) needsRex = true;

    if (needsRex) {
        const Operand* bad = operandUsesHighByte(opA) ? opA : opB;
        addError("E4008", line, bad->column, bad->length,
                 "REX prefix ile yuksek bayt registerlari (AH/BH/CH/DH) birlikte kullanilamaz.",
                 "AH/BH/CH/DH yerine AL/BL/CL/DL veya 32/64-bit yazmac kullanin.");
        return false;
    }
    return true;
}

void Encoder::validateImmFits(int64_t imm, RegSize sz, const Operand& immOp, int line) {
    bool overflow = false;
    const char* bits = "";
    switch (sz) {
        case RegSize::Byte:
            overflow = (imm < -128 || imm > 255);
            bits = "8-bit";
            break;
        case RegSize::Word:
            overflow = (imm < -32768 || imm > 65535);
            bits = "16-bit";
            break;
        case RegSize::Dword:
            overflow = (imm < -2147483648LL || imm > 4294967295LL);
            bits = "32-bit";
            break;
        default:
            return;
    }
    if (overflow) {
        addWarning("W4004", line, immOp.column, immOp.length,
                   std::string(bits) + " islenene sigmayan sabit deger (" +
                   std::to_string(imm) + "); ust bitler kesilecek.");
    }
}

void Encoder::emitModRMAndMem(
    SectionData& sec, uint8_t regField, const Operand& rmOp, int line,
    bool forceW, bool emitOpSize16, uint8_t op1, uint8_t op2, bool hasOp2,
    int trailingImmBytes, bool byteOp) {

    bool rexR = (regField & 8) != 0;
    bool rexX = false;
    bool rexB = false;
    materialize(sec);

    if (rmOp.kind == OperandKind::Register) {
        rexB = (rmOp.reg.code & 8) != 0;
        bool needByteRex = byteOp && !rmOp.reg.isHighByte &&
                           ((rmOp.reg.code >= 4 && rmOp.reg.code <= 7) || (regField >= 4 && regField <= 7));
        uint8_t rex = makeRex(forceW, rexR, false, rexB);
        if (!validateRexAndHighByte(rex, needByteRex, &rmOp, nullptr, line)) return;
        if (emitOpSize16) emitU8(sec.bytes, 0x66);
        if (rex != 0x40 || needByteRex) emitU8(sec.bytes, rex);
        emitU8(sec.bytes, op1);
        if (hasOp2) emitU8(sec.bytes, op2);
        emitU8(sec.bytes, makeModRM(3, regField & 7, rmOp.reg.code & 7));
        return;
    }

    if (rmOp.kind != OperandKind::Memory) {
        addError("E4002", line, rmOp.column, rmOp.length,
                 "Bellek veya yazmac isleneni bekleniyordu.");
        return;
    }

    const MemoryOperand& mem = rmOp.mem;
    if (mem.segPrefix != 0) emitU8(sec.bytes, mem.segPrefix);
    if (emitOpSize16) emitU8(sec.bytes, 0x66);

    if (!mem.ripRelative && (mem.hasBase || mem.hasIndex || !mem.hasLabel)) {
        if (mem.hasBase) rexB = (mem.base.code & 8) != 0;
        if (mem.hasIndex) rexX = (mem.index.code & 8) != 0;
    }

    uint8_t rex = makeRex(forceW, rexR, rexX, rexB);
    if (rex != 0x40) emitU8(sec.bytes, rex);
    emitU8(sec.bytes, op1);
    if (hasOp2) emitU8(sec.bytes, op2);
    emitMemTail(sec, regField, rmOp, line, trailingImmBytes);
}

void Encoder::emitVex3(
    SectionData& sec, uint8_t mmmmm, uint8_t pp, bool w, bool L,
    uint8_t dstReg, uint8_t vvvv, const Operand& rmOp,
    uint8_t opcode, int line, int trailingImm) {

    bool R = (dstReg & 8) == 0;
    bool X = true;
    bool B = true;
    if (rmOp.kind == OperandKind::Register) {
        B = (rmOp.reg.code & 8) == 0;
    } else if (rmOp.kind == OperandKind::Memory) {
        if (rmOp.mem.hasBase && !rmOp.mem.ripRelative) B = (rmOp.mem.base.code & 8) == 0;
        if (rmOp.mem.hasIndex) X = (rmOp.mem.index.code & 8) == 0;
    }
    emitU8(sec.bytes, 0xC4);
    emitU8(sec.bytes, static_cast<uint8_t>((R ? 0x80 : 0) | (X ? 0x40 : 0) | (B ? 0x20 : 0) | (mmmmm & 0x1F)));
    emitU8(sec.bytes, static_cast<uint8_t>((w ? 0x80 : 0) | ((~vvvv & 0xF) << 3) | (L ? 0x04 : 0) | (pp & 0x03)));
    emitU8(sec.bytes, opcode);
    emitMemTail(sec, dstReg, rmOp, line, trailingImm);
}

void Encoder::emitEvex(
    SectionData& sec, uint8_t mm, uint8_t pp, bool w, uint8_t LL,
    uint8_t dstReg, uint8_t vvvv, const Operand& rmOp,
    uint8_t opcode, uint8_t opmask, bool zeroMask, bool bBit,
    int line, int trailingImm, int /*disp8Scale*/) {

    bool R  = (dstReg & 0x08) == 0;
    bool Rp = (dstReg & 0x10) == 0;
    bool X  = true;
    bool B  = true;
    if (rmOp.kind == OperandKind::Register) {
        B = (rmOp.reg.code & 0x08) == 0;
        X = (rmOp.reg.code & 0x10) == 0; // EVEX.X encodes rm[4] for register form!
    } else if (rmOp.kind == OperandKind::Memory) {
        if (rmOp.mem.hasBase && !rmOp.mem.ripRelative) B = (rmOp.mem.base.code & 0x08) == 0;
        if (rmOp.mem.hasIndex) X = (rmOp.mem.index.code & 0x08) == 0;
    }
    bool Vp = (vvvv & 0x10) == 0;

    uint8_t p0 = static_cast<uint8_t>((R ? 0x80 : 0) | (X ? 0x40 : 0) | (B ? 0x20 : 0) | (Rp ? 0x10 : 0) | (mm & 0x03));
    uint8_t p1 = static_cast<uint8_t>((w ? 0x80 : 0) | ((~vvvv & 0x0F) << 3) | 0x04 | (pp & 0x03));
    uint8_t p2 = static_cast<uint8_t>((zeroMask ? 0x80 : 0) | ((LL & 0x03) << 5) | (bBit ? 0x10 : 0) | (Vp ? 0x08 : 0) | (opmask & 0x07));

    emitU8(sec.bytes, 0x62);
    emitU8(sec.bytes, p0);
    emitU8(sec.bytes, p1);
    emitU8(sec.bytes, p2);
    emitU8(sec.bytes, opcode);
    emitMemTail(sec, dstReg, rmOp, line, trailingImm);
}

void Encoder::emitRel32Target(SectionData& sec, const std::string& rawLabel, int64_t addend, int line, int col, int len) {
    materialize(sec);
    uint32_t patchOff = static_cast<uint32_t>(sec.bytes.size());
    std::string fullName = resolveLocalLabel(rawLabel);

    if (pass_ == 2) {
        uint64_t symOff = 0;
        bool sameSec = false;
        bool isExt = false;
        if (getSymbolOffset(rawLabel, sec.name, symOff, sameSec, isExt) && sameSec && !isExt) {
            int64_t nextRip = static_cast<int64_t>(patchOff + 4);
            int32_t disp = static_cast<int32_t>(static_cast<int64_t>(symOff) + addend - nextRip);
            emitU32(sec.bytes, static_cast<uint32_t>(disp));
        } else {
            if (!result_.findSymbol(fullName)) {
                std::vector<std::string> syms;
                for (const auto& s : result_.symbols) syms.push_back(s.name);
                std::string close = DiagnosticEngine::findClosest(fullName, syms);
                std::string hint = close.empty() ? "Etiketi tanimlayin veya extern/import ile bildirin."
                                                 : "Bunu mu demek istediniz: '" + close + "'?";
                addError("E4003", line, col, len,
                         "Tanimsiz etiket/sembol: '" + fullName + "'", hint);
            }
            Relocation rel;
            rel.offset = patchOff;
            rel.symbolName = fullName;
            rel.type = Relocation::Type::Rel32;
            rel.addend = addend;
            sec.relocs.push_back(rel);
            emitU32(sec.bytes, 0);
        }
    } else {
        emitU32(sec.bytes, 0);
    }
}

void Encoder::emitData(const Statement& stmt, SectionData& sec) {
    materialize(sec);
    int w = stmt.dataWidth;
    for (const auto& item : stmt.dataItems) {
        if (item.isString) {
            for (char c : item.str) emitU8(sec.bytes, static_cast<uint8_t>(c));
        } else if (item.isFloat) {
            if (w == 4) {
                float f = static_cast<float>(item.floatValue);
                uint32_t bits = 0;
                std::memcpy(&bits, &f, 4);
                emitU32(sec.bytes, bits);
            } else {
                double d = item.floatValue;
                uint64_t bits = 0;
                std::memcpy(&bits, &d, 8);
                emitU64(sec.bytes, bits);
                if (w > 8) sec.bytes.resize(sec.bytes.size() + static_cast<size_t>(w - 8), 0);
            }
        } else if (item.hasExpr) {
            int64_t val = 0;
            if (!evalTokens(item.exprTokens, stmt.line, sec, val)) val = 0;
            if (w <= 8) emitImm(sec.bytes, val, w);
            else {
                emitImm(sec.bytes, val, 8);
                sec.bytes.resize(sec.bytes.size() + static_cast<size_t>(w - 8), 0);
            }
        } else if (item.isLabel) {
            int64_t constVal = 0;
            bool isConst = resolveConstant(item.label, constVal);
            int64_t flatAddr = 0;
            bool flatOk = false;
            if (!isConst && flatBin_) {
                std::string full = resolveLocalLabel(item.label);
                const Symbol* sym = result_.findSymbol(full);
                if (sym && sym->defined && !sym->isExtern) {
                    flatAddr = static_cast<int64_t>(sym->offset) + item.value;
                    flatOk = true;
                } else {
                    addError("E4003", stmt.line, stmt.column, stmt.length,
                             "Tanimsiz veri sembolu: '" + full + "'");
                }
            }
            if (isConst) {
                emitImm(sec.bytes, constVal + item.value, w <= 8 ? w : 8);
                if (w > 8) sec.bytes.resize(sec.bytes.size() + static_cast<size_t>(w - 8), 0);
            } else if (flatOk) {
                emitImm(sec.bytes, flatAddr, w <= 8 ? w : 8);
                if (w > 8) sec.bytes.resize(sec.bytes.size() + static_cast<size_t>(w - 8), 0);
            } else {
                if (w < 4) {
                    addError("E4002", stmt.line, stmt.column, stmt.length,
                             "Etiket adresi en az 4 bayt (dd veya dq) gerektirir: '" + item.label + "'");
                    emitImm(sec.bytes, 0, w);
                    continue;
                }
                uint32_t patchOff = static_cast<uint32_t>(sec.bytes.size());
                std::string full = resolveLocalLabel(item.label);
                if (pass_ == 2) {
                    if (!result_.findSymbol(full)) {
                        addError("E4003", stmt.line, stmt.column, stmt.length,
                                 "Tanimsiz veri sembolu: '" + full + "'");
                    }
                    Relocation rel;
                    rel.offset = patchOff;
                    rel.symbolName = full;
                    rel.type = (w == 8) ? Relocation::Type::Addr64 : Relocation::Type::Addr32NB;
                    rel.addend = item.value;
                    sec.relocs.push_back(rel);
                }
                emitImm(sec.bytes, 0, w <= 8 ? w : 8);
                if (w > 8) sec.bytes.resize(sec.bytes.size() + static_cast<size_t>(w - 8), 0);
            }
        } else {
            if (w <= 8) emitImm(sec.bytes, item.value, w);
            else {
                emitImm(sec.bytes, item.value, 8);
                sec.bytes.resize(sec.bytes.size() + static_cast<size_t>(w - 8), 0);
            }
        }
    }
}

void Encoder::emitReserve(const Statement& stmt, SectionData& sec) {
    int64_t countVal = stmt.value;
    if (stmt.hasEquTokens) {
        if (!evalTokens(stmt.equTokens, stmt.line, sec, countVal)) return;
    }
    if (countVal < 0) {
        addError("E4002", stmt.line, stmt.column, stmt.length, "Rezervasyon miktari negatif olamaz.");
        return;
    }
    uint64_t total = static_cast<uint64_t>(countVal) * static_cast<uint64_t>(stmt.dataWidth);
    if (total > 0x10000000ULL) {
        addError("E4002", stmt.line, stmt.column, stmt.length, "Rezervasyon boyutu cok buyuk (maksimum 256 MB).");
        return;
    }
    uint32_t count = static_cast<uint32_t>(total);
    if (flatBin_) sec.bssTail += count;
    else if (sec.kind == SectionKind::Bss) sec.bssSize += count;
    else sec.bytes.resize(sec.bytes.size() + count, 0);
}

void Encoder::emitAlign(const Statement& stmt, SectionData& sec) {
    int64_t alignVal = stmt.value;
    if (stmt.hasEquTokens) {
        if (!evalTokens(stmt.equTokens, stmt.line, sec, alignVal)) return;
    }
    if (alignVal <= 1) return;
    uint64_t a = static_cast<uint64_t>(alignVal);
    if (flatBin_) {
        uint64_t rem = logicalSize(sec) % a;
        if (rem != 0) sec.bssTail += static_cast<uint32_t>(a - rem);
    } else if (sec.kind == SectionKind::Bss) {
        uint64_t rem = sec.bssSize % a;
        if (rem != 0) sec.bssSize += static_cast<uint32_t>(a - rem);
    } else {
        uint8_t padByte = (sec.kind == SectionKind::Text) ? 0x90 : 0x00;
        while ((sec.bytes.size() % a) != 0) sec.bytes.push_back(padByte);
    }
}

static RegSize resolveOperandSize(const Operand& a, const Operand& b) {
    if (a.kind == OperandKind::Register) return a.reg.size;
    if (b.kind == OperandKind::Register) return b.reg.size;
    if (a.sizeOverride != RegSize::None) return a.sizeOverride;
    if (b.sizeOverride != RegSize::None) return b.sizeOverride;
    return RegSize::Qword;
}

static bool needsEvexForOperands(const std::vector<Operand>& rops) {
    for (const auto& op : rops) {
        if (op.opmask != 0 || op.zeroMask || op.broadcast || op.sae || op.hasRounding) return true;
        if (op.kind == OperandKind::Register) {
            if (op.reg.isZmm) return true;
            if ((op.reg.isXmm || op.reg.isYmm) && op.reg.code >= 16) return true;
        }
    }
    return false;
}

static uint8_t evexLLFromOperands(const std::vector<Operand>& rops, bool isScalar) {
    for (const auto& op : rops) {
        if (op.hasRounding) return op.rounding; // ER mode: L'L holds rounding control!
    }
    if (isScalar) return 0;
    for (const auto& op : rops) {
        if (op.kind == OperandKind::Register) {
            if (op.reg.isZmm) return 2;
            if (op.reg.isYmm) return 1;
            if (op.reg.isXmm) return 0;
        }
    }
    return 0;
}

const std::vector<std::string>& Encoder::supportedMnemonics() {
    static const std::vector<std::string> list = {
        // Core & Control
        "nop","ret","leave","hlt","int","int1","int3","into","ud0","ud1","ud2","syscall","sysret","sysretq","sysenter","sysexit","iret","iretq","swapgs",
        "cpuid","rdtsc","rdtscp","rdpmc","rdmsr","wrmsr","xgetbv","xsetbv","pause","lfence","mfence","sfence","serialize","endbr64","endbr32",
        "pushf","pushfq","popf","popfq","clc","stc","cmc","cli","sti","cld","std","lahf","sahf","salc",
        "cbw","cwde","cdqe","cdq","cqo","bswap","enter","push","pop","call","jmp","loop","loope","loopz","loopne","loopnz",
        "jcxz","jecxz","jrcxz","lea","mov","movzx","movsx","movsxd","movbe","movnti","movdiri","movdir64b",
        // ALU & Bit
        "add","or","adc","sbb","and","sub","xor","cmp","test","inc","dec","not","neg","mul","imul","div","idiv",
        "rol","ror","rcl","rcr","shl","sal","shr","sar","shld","shrd","bsf","bsr","bt","bts","btr","btc",
        "xchg","xadd","cmpxchg","cmpxchg8b","cmpxchg16b","adcx","adox",
        // BMI1 / BMI2 / ABM
        "popcnt","tzcnt","lzcnt","andn","bextr","blsi","blsmsk","blsr","bzhi","pdep","pext","rorx","sarx","shlx","shrx","mulx",
        // Strings & IO
        "movsb","movsw","movsd","movsq","stosb","stosw","stosd","stosq","lodsb","lodsw","lodsd","lodsq","cmpsb","cmpsw","cmpsd","cmpsq","scasb","scasw","scasd","scasq","in","out",
        // System / Cache / FSGSBASE / TSX / PKU / CET
        "rdfsbase","rdgsbase","wrfsbase","wrgsbase","rdrand","rdseed","clflush","clflushopt","clwb","cldemote","clzero","invlpg",
        "prefetcht0","prefetcht1","prefetcht2","prefetchnta","prefetchw","lgdt","lidt","sgdt","sidt","sldt","str","smsw","lmsw","wbinvd","invd","rsm",
        "fxsave","fxrstor","xsave","xrstor","xsaveopt","xsavec","xsaves","xrstors","ldmxcsr","stmxcsr","emms",
        "xbegin","xend","xabort","xtest","rdpkru","wrpkru",
        "incsspd","incsspq","rdsspd","rdsspq","saveprevssp","rstorssp","setssbsy","clrssbsy","wrssd","wrssq","wrussd","wrussq",
        // Jcc / CMOVcc / SETcc (representative)
        "jo","jno","jb","jae","jc","jnc","je","jz","jne","jnz","jbe","ja","js","jns","jp","jnp","jl","jge","jle","jg",
        "cmovo","cmovno","cmovb","cmovae","cmove","cmovne","cmovbe","cmova","cmovs","cmovns","cmovl","cmovge","cmovle","cmovg",
        "seto","setno","setb","setae","sete","setne","setbe","seta","sets","setns","setl","setge","setle","setg",
        // x87 FPU
        "finit","fninit","fld1","fldz","fldpi","fld","fst","fstp","fild","fadd","faddp","fsub","fsubp","fmul","fmulp","fdiv","fdivp","fidiv",
        "fsqrt","fsin","fcos","frndint","fyl2x","f2xm1","fscale","fcom","fucom","fxch",
        // SSE/SSE2/SSE3/SSSE3/SSE4.1/SSE4.2
        "movss","movaps","movups","movapd","movupd","movdqa","movdqu","movq","movd","movhlps","movlhps","movhps","movlps","movhpd","movlpd",
        "movntps","movntpd","movntdq","movntdqa","movmskps","movmskpd","pmovmskb","movshdup","movsldup","movddup","lddqu",
        "addsd","subsd","mulsd","divsd","sqrtsd","minsd","maxsd","addss","subss","mulss","divss","sqrtss","minss","maxss","rcpss","rsqrtss",
        "addpd","subpd","mulpd","divpd","sqrtpd","minpd","maxpd","xorpd","andpd","andnpd","orpd","comisd","ucomisd","haddpd","hsubpd","addsubpd",
        "addps","subps","mulps","divps","sqrtps","minps","maxps","rcpps","rsqrtps","xorps","andps","andnps","orps","comiss","ucomiss","haddps","hsubps","addsubps",
        "cmpps","cmppd","cmpss","cmpsd","shufps","shufpd","unpcklps","unpcklpd","unpckhps","unpckhpd","ptest","dpps","dppd",
        "blendps","blendpd","blendvps","blendvpd","pblendw","pblendvb","roundps","roundpd","roundss","roundsd",
        "pxor","pand","pandn","por","paddb","paddw","paddd","paddq","psubb","psubw","psubd","psubq",
        "paddsb","paddsw","psubsb","psubsw","paddusb","paddusw","psubusb","psubusw",
        "pmullw","pmulld","pmulhw","pmulhuw","pmulhrsw","pmuludq","pmuldq","pmaddwd","pmaddubsw",
        "pavgb","pavgw","psadbw","pabsb","pabsw","pabsd","psignb","psignw","psignd","phaddw","phaddd","phaddsw","phsubw","phsubd","phsubsw",
        "pminub","pminuw","pminud","pminsb","pminsw","pminsd","pmaxub","pmaxuw","pmaxud","pmaxsb","pmaxsw","pmaxsd",
        "pcmpeqb","pcmpeqw","pcmpeqd","pcmpeqq","pcmpgtb","pcmpgtw","pcmpgtd","pcmpgtq",
        "pshufb","pshufd","pshuflw","pshufhw","palignr","punpcklbw","punpcklwd","punpckldq","punpcklqdq","punpckhbw","punpckhwd","punpckhdq","punpckhqdq",
        "packsswb","packssdw","packuswb","packusdw","psllw","pslld","psllq","psrlw","psrld","psrlq","psraw","psrad","pslldq","psrldq",
        "pmovsxbw","pmovsxbd","pmovsxbq","pmovsxwd","pmovsxwq","pmovsxdq","pmovzxbw","pmovzxbd","pmovzxbq","pmovzxwd","pmovzxwq","pmovzxdq",
        "pinsrb","pinsrw","pinsrd","pinsrq","pextrb","pextrw","pextrd","pextrq","pcmpistri","pcmpistrm","pcmpestri","pcmpestrm","mpsadbw","phminposuw","crc32",
        "cvtsi2sd","cvtsi2ss","cvtsd2si","cvtss2si","cvttsd2si","cvttss2si","cvtsd2ss","cvtss2sd",
        "cvtps2pd","cvtpd2ps","cvtps2dq","cvttps2dq","cvtpd2dq","cvttpd2dq","cvtdq2ps","cvtdq2pd",
        // Crypto: AES-NI / PCLMULQDQ / SHA
        "aesenc","aesenclast","aesdec","aesdeclast","aesimc","aeskeygenassist","vaesenc","vaesenclast","vaesdec","vaesdeclast","vaesimc","vaeskeygenassist",
        "pclmulqdq","vpclmulqdq","sha1rnds4","sha1nexte","sha1msg1","sha1msg2","sha256rnds2","sha256msg1","sha256msg2",
        // AVX / AVX2 / F16C
        "vzeroupper","vzeroall","vmovaps","vmovapd","vmovups","vmovupd","vmovdqa","vmovdqu","vmovss","vmovsd","vmovd","vmovq",
        "vmovdqa32","vmovdqa64","vmovdqu8","vmovdqu16","vmovdqu32","vmovdqu64",
        "vmovhlps","vmovlhps","vmovntps","vmovntpd","vmovntdq","vmovntdqa","vmovmskps","vmovmskpd","vpmovmskb","vmovshdup","vmovsldup","vmovddup","vlddqu",
        "vaddps","vaddpd","vaddss","vaddsd","vsubps","vsubpd","vsubss","vsubsd","vmulps","vmulpd","vmulss","vmulsd","vdivps","vdivpd","vdivss","vdivsd",
        "vminps","vminpd","vminss","vminsd","vmaxps","vmaxpd","vmaxss","vmaxsd","vsqrtps","vsqrtpd","vsqrtss","vsqrtsd","vrcpps","vrcpss","vrsqrtps","vrsqrtss",
        "vhaddps","vhaddpd","vhsubps","vhsubpd","vaddsubps","vaddsubpd","vandps","vandpd","vandnps","vandnpd","vorps","vorpd","vxorps","vxorpd",
        "vcmpps","vcmppd","vcmpss","vcmpsd","vcomiss","vcomisd","vucomiss","vucomisd","vdpps","vdppd","vroundps","vroundpd","vroundss","vroundsd",
        "vblendps","vblendpd","vblendvps","vblendvpd","vptest","vshufps","vshufpd","vunpcklps","vunpcklpd","vunpckhps","vunpckhpd",
        "vperm2f128","vperm2i128","vpermilps","vpermilpd","vpermps","vpermpd","vpermd","vpermq",
        "vbroadcastss","vbroadcastsd","vbroadcastf128","vbroadcasti128","vpbroadcastb","vpbroadcastw","vpbroadcastd","vpbroadcastq",
        "vextractf128","vinsertf128","vextracti128","vinserti128",
        "vpaddb","vpaddw","vpaddd","vpaddq","vpsubb","vpsubw","vpsubd","vpsubq","vpaddsb","vpaddsw","vpsubsb","vpsubsw","vpaddusb","vpaddusw","vpsubusb","vpsubusw",
        "vpmullw","vpmulld","vpmullq","vpmulhw","vpmulhuw","vpmulhrsw","vpmuludq","vpmuldq","vpmaddwd","vpmaddubsw",
        "vpavgb","vpavgw","vpsadbw","vpabsb","vpabsw","vpabsd","vpabsq","vpsignb","vpsignw","vpsignd","vphaddw","vphaddd","vphaddsw","vphsubw","vphsubd","vphsubsw",
        "vpminub","vpminuw","vpminud","vpminsb","vpminsw","vpminsd","vpmaxub","vpmaxuw","vpmaxud","vpmaxsb","vpmaxsw","vpmaxsd",
        "vpand","vpandn","vpandd","vpandq","vpor","vpord","vporq","vpxor","vpxord","vpxorq",
        "vpcmpeqb","vpcmpeqw","vpcmpeqd","vpcmpeqq","vpcmpgtb","vpcmpgtw","vpcmpgtd","vpcmpgtq",
        "vpshufb","vpshufd","vpshuflw","vpshufhw","vpalignr","vpblendd","vpblendw","vpblendvb",
        "vpunpcklbw","vpunpcklwd","vpunpckldq","vpunpcklqdq","vpunpckhbw","vpunpckhwd","vpunpckhdq","vpunpckhqdq",
        "vpacksswb","vpackssdw","vpackuswb","vpackusdw","vpsllw","vpslld","vpsllq","vpsrlw","vpsrld","vpsrlq","vpsraw","vpsrad","vpslldq","vpsrldq",
        "vpsllvd","vpsllvq","vpsrlvd","vpsrlvq","vpsravd",
        "vpmovsxbw","vpmovsxbd","vpmovsxbq","vpmovsxwd","vpmovsxwq","vpmovsxdq","vpmovzxbw","vpmovzxbd","vpmovzxbq","vpmovzxwd","vpmovzxwq","vpmovzxdq",
        "vcvtph2ps","vcvtps2ph","vcvtps2pd","vcvtpd2ps","vcvtps2dq","vcvttps2dq","vcvtpd2dq","vcvttpd2dq","vcvtdq2ps","vcvtdq2pd",
        "vcvtsi2ss","vcvtsi2sd","vcvtss2si","vcvtsd2si","vcvttss2si","vcvttsd2si",
        // FMA3
        "vfmadd132ps","vfmadd213ps","vfmadd231ps","vfmadd132pd","vfmadd213pd","vfmadd231pd",
        "vfmadd132ss","vfmadd213ss","vfmadd231ss","vfmadd132sd","vfmadd213sd","vfmadd231sd",
        "vfmsub132ps","vfmsub213ps","vfmsub231ps","vfmsub132pd","vfmsub213pd","vfmsub231pd",
        "vfmsub132ss","vfmsub213ss","vfmsub231ss","vfmsub132sd","vfmsub213sd","vfmsub231sd",
        "vfnmadd132ps","vfnmadd213ps","vfnmadd231ps","vfnmadd132pd","vfnmadd213pd","vfnmadd231pd",
        "vfnmadd132ss","vfnmadd213ss","vfnmadd231ss","vfnmadd132sd","vfnmadd213sd","vfnmadd231sd",
        "vfnmsub132ps","vfnmsub213ps","vfnmsub231ps","vfnmsub132pd","vfnmsub213pd","vfnmsub231pd",
        "vfnmsub132ss","vfnmsub213ss","vfnmsub231ss","vfnmsub132sd","vfnmsub213sd","vfnmsub231sd",
        "vfmaddsub132ps","vfmaddsub213ps","vfmaddsub231ps","vfmaddsub132pd","vfmaddsub213pd","vfmaddsub231pd",
        "vfmsubadd132ps","vfmsubadd213ps","vfmsubadd231ps","vfmsubadd132pd","vfmsubadd213pd","vfmsubadd231pd",
        // AVX-512 VNNI / AVX-VNNI
        "vpdpbusd","vpdpbusds","vpdpwssd","vpdpwssds",
        // AVX-512 Opmask
        "kmovb","kmovw","kmovd","kmovq","kandb","kandw","kandd","kandq","kandnb","kandnw","kandnd","kandnq",
        "korb","korw","kord","korq","kxorb","kxornb","kxorw","kxord","kxorq","kxnorb","kxnorw","kxnord","kxnorq",
        "knotb","knotw","knotd","knotq","kaddb","kaddw","kaddd","kaddq","kshiftlb","kshiftlw","kshiftld","kshiftlq",
        "kshiftrb","kshiftrw","kshiftrd","kshiftrq","ktestb","ktestw","ktestd","ktestq","kortestb","kortestw","kortestd","kortestq",
        "kunpckbw","kunpckwd","kunpckdq"
    };
    return list;
}

void Encoder::emitInstruction(const Statement& stmt, SectionData& sec) {
    if (mode_ != CpuMode::Bits64) {
        emitInstructionLegacy(stmt, sec);
        return;
    }
    materialize(sec);
    const std::string& m = stmt.name;
    const auto& ops = stmt.operands;
    int line = stmt.line;
    int col = stmt.column;
    int mlen = stmt.length > 0 ? stmt.length : static_cast<int>(m.size());

    // Optional instruction prefixes
    if (!stmt.prefix.empty()) {
        if (stmt.prefix == "rep" || stmt.prefix == "repe" || stmt.prefix == "repz") emitU8(sec.bytes, 0xF3);
        else if (stmt.prefix == "repne" || stmt.prefix == "repnz") emitU8(sec.bytes, 0xF2);
        else if (stmt.prefix == "lock") emitU8(sec.bytes, 0xF0);
        else if (stmt.prefix == "xacquire") emitU8(sec.bytes, 0xF2);
        else if (stmt.prefix == "xrelease") emitU8(sec.bytes, 0xF3);
        else if (stmt.prefix == "notrack") emitU8(sec.bytes, 0x3E);
    }

    // Resolve `equ` constants and deferred expressions
    std::vector<Operand> rops = ops;
    for (auto& op : rops) {
        if (op.hasExpr) {
            int64_t v = 0;
            if (evalTokens(op.exprTokens, line, sec, v)) op.imm = v;
        }
        if (op.kind == OperandKind::Memory && op.mem.hasDispExpr) {
            int64_t v = 0;
            if (evalTokens(op.mem.dispExprTokens, line, sec, v)) op.mem.disp += v;
            op.mem.hasDispExpr = false;
        }
        if (op.kind == OperandKind::Label) {
            int64_t val = 0;
            if (resolveConstant(op.label, val)) {
                op.kind = OperandKind::Immediate;
                op.imm = val + op.labelOffset;
            }
        }
    }

    // 0-operand instructions
    if (rops.empty()) {
        struct FixedOp { std::vector<uint8_t> bytes; };
        static const std::unordered_map<std::string, std::vector<uint8_t>> zeroOps = {
            {"nop", {0x90}}, {"ret", {0xC3}}, {"leave", {0xC9}}, {"hlt", {0xF4}},
            {"int1", {0xF1}}, {"int3", {0xCC}}, {"into", {0xCE}},
            {"ud2", {0x0F, 0x0B}}, {"syscall", {0x0F, 0x05}}, {"sysret", {0x0F, 0x07}},
            {"sysretq", {0x48, 0x0F, 0x07}}, {"sysenter", {0x0F, 0x34}}, {"sysexit", {0x0F, 0x35}},
            {"iret", {0xCF}}, {"iretq", {0x48, 0xCF}}, {"swapgs", {0x0F, 0x01, 0xF8}},
            {"cpuid", {0x0F, 0xA2}}, {"rdtsc", {0x0F, 0x31}}, {"rdtscp", {0x0F, 0x01, 0xF9}},
            {"rdpmc", {0x0F, 0x33}}, {"rdmsr", {0x0F, 0x32}}, {"wrmsr", {0x0F, 0x30}},
            {"xgetbv", {0x0F, 0x01, 0xD0}}, {"xsetbv", {0x0F, 0x01, 0xD1}},
            {"pushf", {0x9C}}, {"pushfq", {0x9C}}, {"popf", {0x9D}}, {"popfq", {0x9D}},
            {"pause", {0xF3, 0x90}},
            {"lfence", {0x0F, 0xAE, 0xE8}}, {"mfence", {0x0F, 0xAE, 0xF0}}, {"sfence", {0x0F, 0xAE, 0xF8}},
            {"serialize", {0x0F, 0x01, 0xE8}}, {"clzero", {0x0F, 0x01, 0xFC}},
            {"endbr64", {0xF3, 0x0F, 0x1E, 0xFA}}, {"endbr32", {0xF3, 0x0F, 0x1E, 0xFB}},
            {"clc", {0xF8}}, {"stc", {0xF9}}, {"cmc", {0xF5}}, {"cli", {0xFA}}, {"sti", {0xFB}},
            {"cld", {0xFC}}, {"std", {0xFD}}, {"lahf", {0x9F}}, {"sahf", {0x9E}}, {"salc", {0xD6}},
            {"cbw", {0x66, 0x98}}, {"cwde", {0x98}}, {"cdqe", {0x48, 0x98}},
            {"cdq", {0x99}}, {"cqo", {0x48, 0x99}},
            {"movsb", {0xA4}}, {"movsw", {0x66, 0xA5}}, {"movsd", {0xA5}}, {"movsq", {0x48, 0xA5}},
            {"stosb", {0xAA}}, {"stosw", {0x66, 0xAB}}, {"stosd", {0xAB}}, {"stosq", {0x48, 0xAB}},
            {"lodsb", {0xAC}}, {"lodsw", {0x66, 0xAD}}, {"lodsd", {0xAD}}, {"lodsq", {0x48, 0xAD}},
            {"cmpsb", {0xA6}}, {"cmpsw", {0x66, 0xA7}}, {"cmpsd", {0xA7}}, {"cmpsq", {0x48, 0xA7}},
            {"scasb", {0xAE}}, {"scasw", {0x66, 0xAF}}, {"scasd", {0xAF}}, {"scasq", {0x48, 0xAF}},
            {"emms", {0x0F, 0x77}}, {"wbinvd", {0x0F, 0x09}}, {"invd", {0x0F, 0x08}}, {"rsm", {0x0F, 0xAA}},
            {"xend", {0x0F, 0x01, 0xD5}}, {"xtest", {0x0F, 0x01, 0xD6}},
            {"rdpkru", {0x0F, 0x01, 0xEE}}, {"wrpkru", {0x0F, 0x01, 0xEF}},
            {"saveprevssp", {0xF3, 0x0F, 0x01, 0xEA}}, {"setssbsy", {0xF3, 0x0F, 0x01, 0xE8}},
            {"vzeroupper", {0xC5, 0xF8, 0x77}}, {"vzeroall", {0xC5, 0xFC, 0x77}},
            // x87 0-op
            {"finit", {0x9B, 0xDB, 0xE3}}, {"fninit", {0xDB, 0xE3}},
            {"fld1", {0xD9, 0xE8}}, {"fldz", {0xD9, 0xEE}}, {"fldpi", {0xD9, 0xEB}},
            {"frndint", {0xD9, 0xFC}}, {"fyl2x", {0xD9, 0xF1}}, {"f2xm1", {0xD9, 0xF0}},
            {"fscale", {0xD9, 0xFD}}, {"fsqrt", {0xD9, 0xFA}}, {"fsin", {0xD9, 0xFE}}, {"fcos", {0xD9, 0xFF}},
            {"fadd", {0xDE, 0xC1}}, {"fsub", {0xDE, 0xE9}}, {"fmul", {0xDE, 0xC9}}, {"fdiv", {0xDE, 0xF9}},
            {"faddp", {0xDE, 0xC1}}, {"fsubp", {0xDE, 0xE9}}, {"fmulp", {0xDE, 0xC9}}, {"fdivp", {0xDE, 0xF9}},
            {"fcom", {0xD8, 0xD1}}, {"fucom", {0xDD, 0xE1}},
        };
        auto it = zeroOps.find(m);
        if (it != zeroOps.end()) {
            for (uint8_t b : it->second) emitU8(sec.bytes, b);
            return;
        }
    }

    // INT imm8 / XABORT imm8
    if (m == "int" && rops.size() == 1 && rops[0].kind == OperandKind::Immediate) {
        if (rops[0].imm == 3) { emitU8(sec.bytes, 0xCC); return; }
        emitU8(sec.bytes, 0xCD);
        emitU8(sec.bytes, static_cast<uint8_t>(rops[0].imm));
        return;
    }
    if (m == "xabort" && rops.size() == 1 && rops[0].kind == OperandKind::Immediate) {
        emitU8(sec.bytes, 0xC6); emitU8(sec.bytes, 0xF8);
        emitU8(sec.bytes, static_cast<uint8_t>(rops[0].imm & 0xFF));
        return;
    }
    if (m == "xbegin" && rops.size() == 1 && rops[0].kind == OperandKind::Label) {
        emitU8(sec.bytes, 0xC7); emitU8(sec.bytes, 0xF8);
        emitRel32Target(sec, rops[0].label, rops[0].labelOffset, line, rops[0].column, rops[0].length);
        return;
    }

    // RET imm16
    if (m == "ret" && rops.size() == 1 && rops[0].kind == OperandKind::Immediate) {
        emitU8(sec.bytes, 0xC2);
        emitU16(sec.bytes, static_cast<uint16_t>(rops[0].imm & 0xFFFF));
        return;
    }

    // IN / OUT
    if (m == "in" && rops.size() == 2 && rops[0].kind == OperandKind::Register) {
        bool isByte = (rops[0].reg.size == RegSize::Byte);
        bool isWord = (rops[0].reg.size == RegSize::Word);
        if (isWord) emitU8(sec.bytes, 0x66);
        if (rops[1].kind == OperandKind::Immediate) {
            emitU8(sec.bytes, isByte ? 0xE4 : 0xE5);
            emitU8(sec.bytes, static_cast<uint8_t>(rops[1].imm & 0xFF));
            return;
        }
        if (rops[1].kind == OperandKind::Register && rops[1].reg.name == "dx") {
            emitU8(sec.bytes, isByte ? 0xEC : 0xED);
            return;
        }
    }
    if (m == "out" && rops.size() == 2 && rops[1].kind == OperandKind::Register) {
        bool isByte = (rops[1].reg.size == RegSize::Byte);
        bool isWord = (rops[1].reg.size == RegSize::Word);
        if (isWord) emitU8(sec.bytes, 0x66);
        if (rops[0].kind == OperandKind::Immediate) {
            emitU8(sec.bytes, isByte ? 0xE6 : 0xE7);
            emitU8(sec.bytes, static_cast<uint8_t>(rops[0].imm & 0xFF));
            return;
        }
        if (rops[0].kind == OperandKind::Register && rops[0].reg.name == "dx") {
            emitU8(sec.bytes, isByte ? 0xEE : 0xEF);
            return;
        }
    }

    // BSWAP r32/r64
    if (m == "bswap" && rops.size() == 1 && rops[0].kind == OperandKind::Register) {
        bool w = (rops[0].reg.size == RegSize::Qword);
        bool b = (rops[0].reg.code & 8) != 0;
        if (w || b) emitU8(sec.bytes, makeRex(w, false, false, b));
        emitU8(sec.bytes, 0x0F);
        emitU8(sec.bytes, static_cast<uint8_t>(0xC8 + (rops[0].reg.code & 7)));
        return;
    }

    // PUSH / POP
    if (m == "push" && rops.size() == 1) {
        const auto& op = rops[0];
        if (op.kind == OperandKind::Register) {
            if (op.reg.code & 8) emitU8(sec.bytes, makeRex(false, false, false, true));
            emitU8(sec.bytes, static_cast<uint8_t>(0x50 + (op.reg.code & 7)));
            return;
        }
        if (op.kind == OperandKind::Immediate) {
            if (fitsImm8(op.imm)) { emitU8(sec.bytes, 0x6A); emitU8(sec.bytes, static_cast<uint8_t>(op.imm)); }
            else { emitU8(sec.bytes, 0x68); emitU32(sec.bytes, static_cast<uint32_t>(op.imm)); }
            return;
        }
        if (op.kind == OperandKind::Memory) {
            emitModRMAndMem(sec, 6, op, line, false, false, 0xFF);
            return;
        }
    }
    if (m == "pop" && rops.size() == 1) {
        const auto& op = rops[0];
        if (op.kind == OperandKind::Register) {
            if (op.reg.code & 8) emitU8(sec.bytes, makeRex(false, false, false, true));
            emitU8(sec.bytes, static_cast<uint8_t>(0x58 + (op.reg.code & 7)));
            return;
        }
        if (op.kind == OperandKind::Memory) {
            emitModRMAndMem(sec, 0, op, line, false, false, 0x8F);
            return;
        }
    }

    // CALL / JMP
    if (m == "call" && rops.size() == 1) {
        if (rops[0].kind == OperandKind::Label) {
            emitU8(sec.bytes, 0xE8);
            emitRel32Target(sec, rops[0].label, rops[0].labelOffset, line, rops[0].column, rops[0].length);
            return;
        }
        if (rops[0].kind == OperandKind::Register || rops[0].kind == OperandKind::Memory) {
            emitModRMAndMem(sec, 2, rops[0], line, false, false, 0xFF);
            return;
        }
    }
    if (m == "jmp" && rops.size() == 1) {
        if (rops[0].kind == OperandKind::Label) {
            emitU8(sec.bytes, 0xE9);
            emitRel32Target(sec, rops[0].label, rops[0].labelOffset, line, rops[0].column, rops[0].length);
            return;
        }
        if (rops[0].kind == OperandKind::Register || rops[0].kind == OperandKind::Memory) {
            emitModRMAndMem(sec, 4, rops[0], line, false, false, 0xFF);
            return;
        }
    }

    // LOOP / LOOPE / LOOPNE
    if ((m == "loop" || m == "loope" || m == "loopz" || m == "loopne" || m == "loopnz") &&
        rops.size() == 1 && rops[0].kind == OperandKind::Label) {
        uint8_t opcode = (m == "loope" || m == "loopz") ? 0xE1 : ((m == "loopne" || m == "loopnz") ? 0xE0 : 0xE2);
        emitU8(sec.bytes, opcode);
        if (pass_ == 2) {
            uint64_t symOff = 0; bool sameSec = false, isExt = false;
            if (getSymbolOffset(rops[0].label, sec.name, symOff, sameSec, isExt) && sameSec && !isExt) {
                int64_t diff = static_cast<int64_t>(symOff) - static_cast<int64_t>(sec.bytes.size() + 1);
                if (!fitsImm8(diff)) {
                    addError("E4005", line, rops[0].column, rops[0].length,
                             m + " hedefi kisa atlama (rel8: -128..+127) araligini asti (mesafe: " + std::to_string(diff) + ").",
                             "Dongu govdesini kisaltin veya dec rcx + jnz hedef kullanin.");
                }
                emitU8(sec.bytes, static_cast<uint8_t>(diff & 0xFF));
            } else {
                addError("E4005", line, rops[0].column, rops[0].length,
                         m + " hedefi ayni bolumde tanimli olmali: '" + rops[0].label + "'");
                emitU8(sec.bytes, 0);
            }
        } else {
            emitU8(sec.bytes, 0);
        }
        return;
    }

    // JCXZ / JECXZ / JRCXZ
    if ((m == "jcxz" || m == "jecxz" || m == "jrcxz") && rops.size() == 1 && rops[0].kind == OperandKind::Label) {
        if (m == "jcxz" || m == "jecxz") emitU8(sec.bytes, 0x67);
        emitU8(sec.bytes, 0xE3);
        if (pass_ == 2) {
            uint64_t symOff = 0; bool sameSec = false, isExt = false;
            if (getSymbolOffset(rops[0].label, sec.name, symOff, sameSec, isExt) && sameSec && !isExt) {
                int64_t diff = static_cast<int64_t>(symOff) - static_cast<int64_t>(sec.bytes.size() + 1);
                if (!fitsImm8(diff)) {
                    addError("E4005", line, rops[0].column, rops[0].length,
                             m + " hedefi rel8 araligini asti (mesafe: " + std::to_string(diff) + ").",
                             "test rcx, rcx + jz hedef kullanin.");
                }
                emitU8(sec.bytes, static_cast<uint8_t>(diff & 0xFF));
            } else {
                addError("E4005", line, rops[0].column, rops[0].length,
                         m + " hedefi ayni bolumde tanimli olmali.");
                emitU8(sec.bytes, 0);
            }
        } else {
            emitU8(sec.bytes, 0);
        }
        return;
    }

    // Condition codes
    static const std::unordered_map<std::string, uint8_t> ccMap = {
        {"o", 0x0}, {"no", 0x1}, {"b", 0x2}, {"nae", 0x2}, {"c", 0x2},
        {"nb", 0x3}, {"ae", 0x3}, {"nc", 0x3}, {"z", 0x4}, {"e", 0x4},
        {"nz", 0x5}, {"ne", 0x5}, {"be", 0x6}, {"na", 0x6}, {"nbe", 0x7}, {"a", 0x7},
        {"s", 0x8}, {"ns", 0x9}, {"p", 0xA}, {"pe", 0xA}, {"np", 0xB}, {"po", 0xB},
        {"l", 0xC}, {"nge", 0xC}, {"nl", 0xD}, {"ge", 0xD}, {"le", 0xE}, {"ng", 0xE},
        {"nle", 0xF}, {"g", 0xF},
    };
    if (m.size() >= 2 && m[0] == 'j' && rops.size() == 1 && rops[0].kind == OperandKind::Label) {
        auto it = ccMap.find(m.substr(1));
        if (it != ccMap.end()) {
            emitU8(sec.bytes, 0x0F);
            emitU8(sec.bytes, static_cast<uint8_t>(0x80 + it->second));
            emitRel32Target(sec, rops[0].label, rops[0].labelOffset, line, rops[0].column, rops[0].length);
            return;
        }
    }
    if (m.size() >= 5 && m.substr(0, 4) == "cmov" && rops.size() == 2 && rops[0].kind == OperandKind::Register) {
        auto it = ccMap.find(m.substr(4));
        if (it != ccMap.end()) {
            bool w = (rops[0].reg.size == RegSize::Qword);
            bool sz16 = (rops[0].reg.size == RegSize::Word);
            emitModRMAndMem(sec, rops[0].reg.code, rops[1], line, w, sz16, 0x0F,
                            static_cast<uint8_t>(0x40 + it->second), true);
            return;
        }
    }
    if (m.size() >= 4 && m.substr(0, 3) == "set" && rops.size() == 1 &&
        (rops[0].kind == OperandKind::Register || rops[0].kind == OperandKind::Memory)) {
        auto it = ccMap.find(m.substr(3));
        if (it != ccMap.end()) {
            emitModRMAndMem(sec, 0, rops[0], line, false, false, 0x0F,
                            static_cast<uint8_t>(0x90 + it->second), true, 0, true);
            return;
        }
    }

    // LEA
    if (m == "lea" && rops.size() == 2 && rops[0].kind == OperandKind::Register && rops[1].kind == OperandKind::Memory) {
        bool w = (rops[0].reg.size == RegSize::Qword);
        bool sz16 = (rops[0].reg.size == RegSize::Word);
        emitModRMAndMem(sec, rops[0].reg.code, rops[1], line, w, sz16, 0x8D);
        return;
    }

    // MOV CR/DR
    if (m == "mov" && rops.size() == 2 && rops[0].kind == OperandKind::Register && rops[1].kind == OperandKind::Register) {
        if (rops[1].reg.isCr) { emitModRMAndMem(sec, rops[1].reg.code, rops[0], line, false, false, 0x0F, 0x20, true); return; }
        if (rops[0].reg.isCr) { emitModRMAndMem(sec, rops[0].reg.code, rops[1], line, false, false, 0x0F, 0x22, true); return; }
        if (rops[1].reg.isDr) { emitModRMAndMem(sec, rops[1].reg.code, rops[0], line, false, false, 0x0F, 0x21, true); return; }
        if (rops[0].reg.isDr) { emitModRMAndMem(sec, rops[0].reg.code, rops[1], line, false, false, 0x0F, 0x23, true); return; }
    }

    // MOV
    if (m == "mov" && rops.size() == 2) {
        const auto& dst = rops[0];
        const auto& src = rops[1];
        RegSize sz = resolveOperandSize(dst, src);
        bool w = (sz == RegSize::Qword);
        bool sz16 = (sz == RegSize::Word);
        bool isByte = (sz == RegSize::Byte);

        if (dst.kind == OperandKind::Register && src.kind == OperandKind::Register) {
            bool needByteRex = isByte && (isRexOnlyByteReg(dst.reg) || isRexOnlyByteReg(src.reg));
            uint8_t rex = makeRex(w, (src.reg.code & 8) != 0, false, (dst.reg.code & 8) != 0);
            if (!validateRexAndHighByte(rex, needByteRex, &dst, &src, line)) return;
            emitModRMAndMem(sec, src.reg.code, dst, line, w, sz16, isByte ? 0x88 : 0x89, 0, false, 0, isByte);
            return;
        }
        if (dst.kind == OperandKind::Memory && src.kind == OperandKind::Register) {
            emitModRMAndMem(sec, src.reg.code, dst, line, w, sz16, isByte ? 0x88 : 0x89, 0, false, 0, isByte);
            return;
        }
        if (dst.kind == OperandKind::Register && src.kind == OperandKind::Memory) {
            emitModRMAndMem(sec, dst.reg.code, src, line, w, sz16, isByte ? 0x8A : 0x8B, 0, false, 0, isByte);
            return;
        }
        if (dst.kind == OperandKind::Register && src.kind == OperandKind::Immediate) {
            validateImmFits(src.imm, sz, src, line);
            if (isByte) {
                uint8_t rex = makeRex(false, false, false, (dst.reg.code & 8) != 0);
                if (rex != 0x40 || (!dst.reg.isHighByte && dst.reg.code >= 4)) emitU8(sec.bytes, rex);
                emitU8(sec.bytes, static_cast<uint8_t>(0xB0 + (dst.reg.code & 7)));
                emitU8(sec.bytes, static_cast<uint8_t>(src.imm & 0xFF));
                return;
            }
            if (sz == RegSize::Word) {
                emitU8(sec.bytes, 0x66);
                if (dst.reg.code & 8) emitU8(sec.bytes, makeRex(false, false, false, true));
                emitU8(sec.bytes, static_cast<uint8_t>(0xB8 + (dst.reg.code & 7)));
                emitU16(sec.bytes, static_cast<uint16_t>(src.imm & 0xFFFF));
                return;
            }
            if (sz == RegSize::Dword) {
                if (dst.reg.code & 8) emitU8(sec.bytes, makeRex(false, false, false, true));
                emitU8(sec.bytes, static_cast<uint8_t>(0xB8 + (dst.reg.code & 7)));
                emitU32(sec.bytes, static_cast<uint32_t>(src.imm));
                return;
            }
            if (src.imm >= 0 && src.imm <= 0xFFFFFFFFLL) {
                if (dst.reg.code & 8) emitU8(sec.bytes, makeRex(false, false, false, true));
                emitU8(sec.bytes, static_cast<uint8_t>(0xB8 + (dst.reg.code & 7)));
                emitU32(sec.bytes, static_cast<uint32_t>(src.imm));
            } else if (fitsImm32(src.imm)) {
                emitModRMAndMem(sec, 0, dst, line, true, false, 0xC7);
                emitU32(sec.bytes, static_cast<uint32_t>(src.imm));
            } else {
                emitU8(sec.bytes, makeRex(true, false, false, (dst.reg.code & 8) != 0));
                emitU8(sec.bytes, static_cast<uint8_t>(0xB8 + (dst.reg.code & 7)));
                emitU64(sec.bytes, static_cast<uint64_t>(src.imm));
            }
            return;
        }
        if (dst.kind == OperandKind::Register && src.kind == OperandKind::Label) {
            emitU8(sec.bytes, makeRex(true, false, false, (dst.reg.code & 8) != 0));
            emitU8(sec.bytes, static_cast<uint8_t>(0xB8 + (dst.reg.code & 7)));
            uint32_t patchOff = static_cast<uint32_t>(sec.bytes.size());
            std::string fullName = resolveLocalLabel(src.label);
            if (pass_ == 2) {
                if (!result_.findSymbol(fullName)) {
                    std::vector<std::string> syms;
                    for (const auto& s : result_.symbols) syms.push_back(s.name);
                    std::string close = DiagnosticEngine::findClosest(fullName, syms);
                    std::string hint = close.empty() ? "Etiketi tanimlayin veya extern/import ile bildirin."
                                                     : "Bunu mu demek istediniz: '" + close + "'?";
                    addError("E4003", line, src.column, src.length,
                             "Tanimsiz etiket/sembol: '" + fullName + "'", hint);
                }
                sec.relocs.push_back({patchOff, fullName, Relocation::Type::Addr64, src.labelOffset});
            }
            emitU64(sec.bytes, 0);
            return;
        }
        if (dst.kind == OperandKind::Memory && src.kind == OperandKind::Immediate) {
            int immBytes = isByte ? 1 : (sz16 ? 2 : 4);
            emitModRMAndMem(sec, 0, dst, line, w, sz16, isByte ? 0xC6 : 0xC7, 0, false, immBytes, isByte);
            emitImm(sec.bytes, src.imm, immBytes);
            return;
        }
    }

    auto emitGpr38 = [&](uint8_t pfx, uint8_t op3, uint8_t regCode, const Operand& rmOp, bool forceW, bool sz16 = false) {
        if (pfx != 0) emitU8(sec.bytes, pfx);
        if (sz16) emitU8(sec.bytes, 0x66);
        bool r = (regCode & 8) != 0;
        bool x = (rmOp.kind == OperandKind::Memory && rmOp.mem.hasIndex && (rmOp.mem.index.code & 8) != 0);
        bool b = (rmOp.kind == OperandKind::Register && (rmOp.reg.code & 8) != 0) ||
                 (rmOp.kind == OperandKind::Memory && rmOp.mem.hasBase && !rmOp.mem.ripRelative && (rmOp.mem.base.code & 8) != 0);
        uint8_t rex = makeRex(forceW, r, x, b);
        if (rex != 0x40) emitU8(sec.bytes, rex);
        emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, 0x38); emitU8(sec.bytes, op3);
        emitMemTail(sec, regCode, rmOp, line);
    };

    // MOVBE / MOVNTI / MOVDIRI / MOVDIR64B
    if (m == "movbe" && rops.size() == 2) {
        if (rops[0].kind == OperandKind::Register && rops[1].kind == OperandKind::Memory) {
            emitGpr38(0, 0xF0, rops[0].reg.code, rops[1], rops[0].reg.size == RegSize::Qword, rops[0].reg.size == RegSize::Word);
            return;
        }
        if (rops[0].kind == OperandKind::Memory && rops[1].kind == OperandKind::Register) {
            emitGpr38(0, 0xF1, rops[1].reg.code, rops[0], rops[1].reg.size == RegSize::Qword, rops[1].reg.size == RegSize::Word);
            return;
        }
    }
    if (m == "movnti" && rops.size() == 2 && rops[0].kind == OperandKind::Memory && rops[1].kind == OperandKind::Register) {
        emitModRMAndMem(sec, rops[1].reg.code, rops[0], line, rops[1].reg.size == RegSize::Qword, false, 0x0F, 0xC3, true);
        return;
    }
    if (m == "movdiri" && rops.size() == 2 && rops[0].kind == OperandKind::Memory && rops[1].kind == OperandKind::Register) {
        emitGpr38(0, 0xF9, rops[1].reg.code, rops[0], rops[1].reg.size == RegSize::Qword);
        return;
    }
    if (m == "movdir64b" && rops.size() == 2 && rops[0].kind == OperandKind::Register && rops[1].kind == OperandKind::Memory) {
        emitGpr38(0x66, 0xF8, rops[0].reg.code, rops[1], false);
        return;
    }

    // Standard ALU group
    struct AluInfo { uint8_t regRm; uint8_t rmReg; uint8_t ext; };
    static const std::unordered_map<std::string, AluInfo> aluMap = {
        {"add", {0x03, 0x01, 0}}, {"or",  {0x0B, 0x09, 1}}, {"adc", {0x13, 0x11, 2}}, {"sbb", {0x1B, 0x19, 3}},
        {"and", {0x23, 0x21, 4}}, {"sub", {0x2B, 0x29, 5}}, {"xor", {0x33, 0x31, 6}}, {"cmp", {0x3B, 0x39, 7}},
    };
    auto aluIt = aluMap.find(m);
    if (aluIt != aluMap.end() && rops.size() == 2) {
        const auto& dst = rops[0];
        const auto& src = rops[1];
        const AluInfo& info = aluIt->second;
        RegSize sz = resolveOperandSize(dst, src);
        bool w = (sz == RegSize::Qword);
        bool sz16 = (sz == RegSize::Word);
        bool isByte = (sz == RegSize::Byte);

        if ((dst.kind == OperandKind::Register || dst.kind == OperandKind::Memory) && src.kind == OperandKind::Register) {
            emitModRMAndMem(sec, src.reg.code, dst, line, w, sz16, isByte ? static_cast<uint8_t>(info.rmReg - 1) : info.rmReg, 0, false, 0, isByte);
            return;
        }
        if (dst.kind == OperandKind::Register && src.kind == OperandKind::Memory) {
            emitModRMAndMem(sec, dst.reg.code, src, line, w, sz16, isByte ? static_cast<uint8_t>(info.regRm - 1) : info.regRm, 0, false, 0, isByte);
            return;
        }
        if ((dst.kind == OperandKind::Register || dst.kind == OperandKind::Memory) && src.kind == OperandKind::Immediate) {
            if (isByte) {
                emitModRMAndMem(sec, info.ext, dst, line, false, false, 0x80, 0, false, 1, true);
                emitU8(sec.bytes, static_cast<uint8_t>(src.imm & 0xFF));
            } else if (fitsImm8(src.imm)) {
                emitModRMAndMem(sec, info.ext, dst, line, w, sz16, 0x83, 0, false, 1);
                emitU8(sec.bytes, static_cast<uint8_t>(src.imm & 0xFF));
            } else if (w && !fitsImm32(src.imm) && dst.kind == OperandKind::Register) {
                if (dst.reg.code == 4) {
                    addError("E4002", line, dst.column, dst.length,
                             "'rsp' yazmacina 64-bit sabit ile dogrudan ALU islemi guvenli degil.",
                             "Once baska bir yazmaca yukleyin (ornegin: mov r11, imm64; " + m + " rsp, r11).");
                    return;
                }
                uint8_t scratch = (dst.reg.code == 11) ? 10 : 11;
                emitU8(sec.bytes, makeRex(false, false, false, true));
                emitU8(sec.bytes, static_cast<uint8_t>(0x50 + (scratch & 7)));
                emitU8(sec.bytes, makeRex(true, false, false, true));
                emitU8(sec.bytes, static_cast<uint8_t>(0xB8 + (scratch & 7)));
                emitU64(sec.bytes, static_cast<uint64_t>(src.imm));
                emitModRMAndMem(sec, scratch, dst, line, true, false, info.rmReg);
                emitU8(sec.bytes, makeRex(false, false, false, true));
                emitU8(sec.bytes, static_cast<uint8_t>(0x58 + (scratch & 7)));
            } else {
                int immBytes = sz16 ? 2 : 4;
                emitModRMAndMem(sec, info.ext, dst, line, w, sz16, 0x81, 0, false, immBytes);
                emitImm(sec.bytes, src.imm, immBytes);
            }
            return;
        }
    }

    // ADCX / ADOX
    if ((m == "adcx" || m == "adox") && rops.size() == 2 && rops[0].kind == OperandKind::Register) {
        emitU8(sec.bytes, (m == "adcx") ? 0x66 : 0xF3);
        bool w = (rops[0].reg.size == RegSize::Qword);
        uint8_t rex = makeRex(w, (rops[0].reg.code & 8) != 0,
                              rops[1].kind == OperandKind::Memory && rops[1].mem.hasIndex && (rops[1].mem.index.code & 8) != 0,
                              (rops[1].kind == OperandKind::Register && (rops[1].reg.code & 8) != 0) ||
                              (rops[1].kind == OperandKind::Memory && rops[1].mem.hasBase && !rops[1].mem.ripRelative && (rops[1].mem.base.code & 8) != 0));
        if (rex != 0x40) emitU8(sec.bytes, rex);
        emitU8(sec.bytes, 0x0F);
        emitU8(sec.bytes, 0x38);
        emitU8(sec.bytes, 0xF6);
        emitMemTail(sec, rops[0].reg.code, rops[1], line);
        return;
    }

    // TEST
    if (m == "test" && rops.size() == 2) {
        RegSize sz = resolveOperandSize(rops[0], rops[1]);
        bool w = (sz == RegSize::Qword);
        bool sz16 = (sz == RegSize::Word);
        bool isByte = (sz == RegSize::Byte);
        if ((rops[0].kind == OperandKind::Register || rops[0].kind == OperandKind::Memory) && rops[1].kind == OperandKind::Register) {
            emitModRMAndMem(sec, rops[1].reg.code, rops[0], line, w, sz16, isByte ? 0x84 : 0x85, 0, false, 0, isByte);
            return;
        }
        if ((rops[0].kind == OperandKind::Register || rops[0].kind == OperandKind::Memory) && rops[1].kind == OperandKind::Immediate) {
            int immBytes = isByte ? 1 : (sz16 ? 2 : 4);
            emitModRMAndMem(sec, 0, rops[0], line, w, sz16, isByte ? 0xF6 : 0xF7, 0, false, immBytes, isByte);
            emitImm(sec.bytes, rops[1].imm, immBytes);
            return;
        }
    }

    // Bit scan / test
    if ((m == "bsf" || m == "bsr") && rops.size() == 2 && rops[0].kind == OperandKind::Register) {
        emitModRMAndMem(sec, rops[0].reg.code, rops[1], line, rops[0].reg.size == RegSize::Qword,
                        rops[0].reg.size == RegSize::Word, 0x0F, (m == "bsf") ? 0xBC : 0xBD, true);
        return;
    }
    static const std::unordered_map<std::string, std::pair<uint8_t, uint8_t>> btMap = {
        {"bt", {0xA3, 4}}, {"bts", {0xAB, 5}}, {"btr", {0xB3, 6}}, {"btc", {0xBB, 7}},
    };
    auto btIt = btMap.find(m);
    if (btIt != btMap.end() && rops.size() == 2) {
        RegSize sz = resolveOperandSize(rops[0], rops[1]);
        bool w = (sz == RegSize::Qword);
        bool sz16 = (sz == RegSize::Word);
        if (rops[1].kind == OperandKind::Register) {
            emitModRMAndMem(sec, rops[1].reg.code, rops[0], line, w, sz16, 0x0F, btIt->second.first, true);
            return;
        }
        if (rops[1].kind == OperandKind::Immediate) {
            emitModRMAndMem(sec, btIt->second.second, rops[0], line, w, sz16, 0x0F, 0xBA, true, 1);
            emitU8(sec.bytes, static_cast<uint8_t>(rops[1].imm & 0xFF));
            return;
        }
    }

    // 1-op ALU
    if (rops.size() == 1 && (rops[0].kind == OperandKind::Register || rops[0].kind == OperandKind::Memory)) {
        const auto& op = rops[0];
        RegSize sz = (op.kind == OperandKind::Register) ? op.reg.size :
                     (op.sizeOverride != RegSize::None ? op.sizeOverride : RegSize::Qword);
        bool w = (sz == RegSize::Qword);
        bool sz16 = (sz == RegSize::Word);
        bool isByte = (sz == RegSize::Byte);
        if (m == "inc")  { emitModRMAndMem(sec, 0, op, line, w, sz16, isByte ? 0xFE : 0xFF, 0, false, 0, isByte); return; }
        if (m == "dec")  { emitModRMAndMem(sec, 1, op, line, w, sz16, isByte ? 0xFE : 0xFF, 0, false, 0, isByte); return; }
        if (m == "not")  { emitModRMAndMem(sec, 2, op, line, w, sz16, isByte ? 0xF6 : 0xF7, 0, false, 0, isByte); return; }
        if (m == "neg")  { emitModRMAndMem(sec, 3, op, line, w, sz16, isByte ? 0xF6 : 0xF7, 0, false, 0, isByte); return; }
        if (m == "mul")  { emitModRMAndMem(sec, 4, op, line, w, sz16, isByte ? 0xF6 : 0xF7, 0, false, 0, isByte); return; }
        if (m == "imul") { emitModRMAndMem(sec, 5, op, line, w, sz16, isByte ? 0xF6 : 0xF7, 0, false, 0, isByte); return; }
        if (m == "div")  { emitModRMAndMem(sec, 6, op, line, w, sz16, isByte ? 0xF6 : 0xF7, 0, false, 0, isByte); return; }
        if (m == "idiv") { emitModRMAndMem(sec, 7, op, line, w, sz16, isByte ? 0xF6 : 0xF7, 0, false, 0, isByte); return; }
    }

    // IMUL 2-op & 3-op
    if (m == "imul" && rops.size() == 2 && rops[0].kind == OperandKind::Register) {
        bool w = (rops[0].reg.size == RegSize::Qword);
        bool sz16 = (rops[0].reg.size == RegSize::Word);
        if (rops[1].kind == OperandKind::Register || rops[1].kind == OperandKind::Memory) {
            emitModRMAndMem(sec, rops[0].reg.code, rops[1], line, w, sz16, 0x0F, 0xAF, true);
            return;
        }
        if (rops[1].kind == OperandKind::Immediate) {
            if (fitsImm8(rops[1].imm)) {
                emitModRMAndMem(sec, rops[0].reg.code, rops[0], line, w, sz16, 0x6B, 0, false, 1);
                emitU8(sec.bytes, static_cast<uint8_t>(rops[1].imm & 0xFF));
            } else {
                int immBytes = sz16 ? 2 : 4;
                emitModRMAndMem(sec, rops[0].reg.code, rops[0], line, w, sz16, 0x69, 0, false, immBytes);
                emitImm(sec.bytes, rops[1].imm, immBytes);
            }
            return;
        }
    }
    if (m == "imul" && rops.size() == 3 && rops[0].kind == OperandKind::Register && rops[2].kind == OperandKind::Immediate) {
        bool w = (rops[0].reg.size == RegSize::Qword);
        bool sz16 = (rops[0].reg.size == RegSize::Word);
        if (fitsImm8(rops[2].imm)) {
            emitModRMAndMem(sec, rops[0].reg.code, rops[1], line, w, sz16, 0x6B, 0, false, 1);
            emitU8(sec.bytes, static_cast<uint8_t>(rops[2].imm & 0xFF));
        } else {
            int immBytes = sz16 ? 2 : 4;
            emitModRMAndMem(sec, rops[0].reg.code, rops[1], line, w, sz16, 0x69, 0, false, immBytes);
            emitImm(sec.bytes, rops[2].imm, immBytes);
        }
        return;
    }

    // Shifts & rotates
    static const std::unordered_map<std::string, uint8_t> shiftMap = {
        {"rol", 0}, {"ror", 1}, {"rcl", 2}, {"rcr", 3}, {"shl", 4}, {"sal", 4}, {"shr", 5}, {"sar", 7}
    };
    auto shIt = shiftMap.find(m);
    if (shIt != shiftMap.end() && rops.size() == 2) {
        RegSize sz = (rops[0].kind == OperandKind::Register) ? rops[0].reg.size :
                     (rops[0].sizeOverride != RegSize::None ? rops[0].sizeOverride : RegSize::Qword);
        bool w = (sz == RegSize::Qword);
        bool sz16 = (sz == RegSize::Word);
        bool isByte = (sz == RegSize::Byte);
        if (rops[1].kind == OperandKind::Immediate) {
            if (rops[1].imm == 1) emitModRMAndMem(sec, shIt->second, rops[0], line, w, sz16, isByte ? 0xD0 : 0xD1, 0, false, 0, isByte);
            else {
                emitModRMAndMem(sec, shIt->second, rops[0], line, w, sz16, isByte ? 0xC0 : 0xC1, 0, false, 1, isByte);
                emitU8(sec.bytes, static_cast<uint8_t>(rops[1].imm & 0xFF));
            }
            return;
        }
        if (rops[1].kind == OperandKind::Register && rops[1].reg.name == "cl") {
            emitModRMAndMem(sec, shIt->second, rops[0], line, w, sz16, isByte ? 0xD2 : 0xD3, 0, false, 0, isByte);
            return;
        }
    }

    // SHLD / SHRD
    if ((m == "shld" || m == "shrd") && rops.size() == 3 && rops[1].kind == OperandKind::Register) {
        bool w = (rops[1].reg.size == RegSize::Qword);
        bool sz16 = (rops[1].reg.size == RegSize::Word);
        uint8_t base = (m == "shld") ? 0xA4 : 0xAC;
        if (rops[2].kind == OperandKind::Immediate) {
            emitModRMAndMem(sec, rops[1].reg.code, rops[0], line, w, sz16, 0x0F, base, true, 1);
            emitU8(sec.bytes, static_cast<uint8_t>(rops[2].imm & 0xFF));
            return;
        }
        if (rops[2].kind == OperandKind::Register && rops[2].reg.name == "cl") {
            emitModRMAndMem(sec, rops[1].reg.code, rops[0], line, w, sz16, 0x0F, static_cast<uint8_t>(base + 1), true);
            return;
        }
    }

    // MOVZX / MOVSX / MOVSXD
    if ((m == "movzx" || m == "movsx") && rops.size() == 2 && rops[0].kind == OperandKind::Register) {
        RegSize srcSz = (rops[1].kind == OperandKind::Register) ? rops[1].reg.size : rops[1].sizeOverride;
        bool w = (rops[0].reg.size == RegSize::Qword);
        bool sz16 = (rops[0].reg.size == RegSize::Word);
        uint8_t op2 = (m == "movzx") ? ((srcSz == RegSize::Word) ? 0xB7 : 0xB6)
                                     : ((srcSz == RegSize::Word) ? 0xBF : 0xBE);
        emitModRMAndMem(sec, rops[0].reg.code, rops[1], line, w, sz16, 0x0F, op2, true);
        return;
    }
    if (m == "movsxd" && rops.size() == 2 && rops[0].kind == OperandKind::Register) {
        emitModRMAndMem(sec, rops[0].reg.code, rops[1], line, true, false, 0x63);
        return;
    }

    // XCHG / XADD / CMPXCHG / CMPXCHG8B / CMPXCHG16B
    if (m == "xchg" && rops.size() == 2 && rops[0].kind == OperandKind::Register) {
        RegSize sz = rops[0].reg.size;
        emitModRMAndMem(sec, rops[0].reg.code, rops[1], line, sz == RegSize::Qword, sz == RegSize::Word, sz == RegSize::Byte ? 0x86 : 0x87, 0, false, 0, sz == RegSize::Byte);
        return;
    }
    if (m == "xadd" && rops.size() == 2 && rops[1].kind == OperandKind::Register) {
        RegSize sz = rops[1].reg.size;
        emitModRMAndMem(sec, rops[1].reg.code, rops[0], line, sz == RegSize::Qword, sz == RegSize::Word, 0x0F, sz == RegSize::Byte ? 0xC0 : 0xC1, true, 0, sz == RegSize::Byte);
        return;
    }
    if (m == "cmpxchg" && rops.size() == 2 && rops[1].kind == OperandKind::Register) {
        RegSize sz = rops[1].reg.size;
        emitModRMAndMem(sec, rops[1].reg.code, rops[0], line, sz == RegSize::Qword, sz == RegSize::Word, 0x0F, sz == RegSize::Byte ? 0xB0 : 0xB1, true, 0, sz == RegSize::Byte);
        return;
    }
    if ((m == "cmpxchg8b" || m == "cmpxchg16b") && rops.size() == 1 && rops[0].kind == OperandKind::Memory) {
        emitModRMAndMem(sec, 1, rops[0], line, m == "cmpxchg16b", false, 0x0F, 0xC7, true);
        return;
    }

    // POPCNT / TZCNT / LZCNT
    if ((m == "popcnt" || m == "tzcnt" || m == "lzcnt") && rops.size() == 2 && rops[0].kind == OperandKind::Register) {
        bool w = (rops[0].reg.size == RegSize::Qword);
        bool sz16 = (rops[0].reg.size == RegSize::Word);
        uint8_t op2 = (m == "popcnt") ? 0xB8 : (m == "tzcnt" ? 0xBC : 0xBD);
        if (sz16) emitU8(sec.bytes, 0x66);
        emitU8(sec.bytes, 0xF3);
        emitModRMAndMem(sec, rops[0].reg.code, rops[1], line, w, false, 0x0F, op2, true);
        return;
    }

    // ENTER
    if (m == "enter" && rops.size() == 2 && rops[0].kind == OperandKind::Immediate && rops[1].kind == OperandKind::Immediate) {
        emitU8(sec.bytes, 0xC8);
        emitU16(sec.bytes, static_cast<uint16_t>(rops[0].imm & 0xFFFF));
        emitU8(sec.bytes, static_cast<uint8_t>(rops[1].imm & 0xFF));
        return;
    }

    // BMI1 & BMI2 (VEX-encoded GPR instructions)
    if (m == "andn" && rops.size() == 3 && rops[0].kind == OperandKind::Register && rops[1].kind == OperandKind::Register) {
        emitVex3(sec, 2, 0, rops[0].reg.size == RegSize::Qword, false, rops[0].reg.code, rops[1].reg.code, rops[2], 0xF2, line);
        return;
    }
    if (m == "bextr" && rops.size() == 3 && rops[0].kind == OperandKind::Register && rops[2].kind == OperandKind::Register) {
        emitVex3(sec, 2, 0, rops[0].reg.size == RegSize::Qword, false, rops[0].reg.code, rops[2].reg.code, rops[1], 0xF7, line);
        return;
    }
    if ((m == "blsi" || m == "blsmsk" || m == "blsr") && rops.size() == 2 && rops[0].kind == OperandKind::Register) {
        uint8_t ext = (m == "blsi") ? 3 : (m == "blsmsk" ? 2 : 1);
        emitVex3(sec, 2, 0, rops[0].reg.size == RegSize::Qword, false, ext, rops[0].reg.code, rops[1], 0xF3, line);
        return;
    }
    if (m == "bzhi" && rops.size() == 3 && rops[0].kind == OperandKind::Register && rops[2].kind == OperandKind::Register) {
        emitVex3(sec, 2, 0, rops[0].reg.size == RegSize::Qword, false, rops[0].reg.code, rops[2].reg.code, rops[1], 0xF5, line);
        return;
    }
    if ((m == "pdep" || m == "pext") && rops.size() == 3 && rops[0].kind == OperandKind::Register && rops[1].kind == OperandKind::Register) {
        emitVex3(sec, 2, (m == "pdep") ? 3 : 2, rops[0].reg.size == RegSize::Qword, false, rops[0].reg.code, rops[1].reg.code, rops[2], 0xF5, line);
        return;
    }
    if (m == "mulx" && rops.size() == 3 && rops[0].kind == OperandKind::Register && rops[1].kind == OperandKind::Register) {
        emitVex3(sec, 2, 3, rops[0].reg.size == RegSize::Qword, false, rops[0].reg.code, rops[1].reg.code, rops[2], 0xF6, line);
        return;
    }
    if ((m == "shlx" || m == "sarx" || m == "shrx") && rops.size() == 3 && rops[0].kind == OperandKind::Register && rops[2].kind == OperandKind::Register) {
        uint8_t pp = (m == "shlx") ? 1 : (m == "sarx" ? 2 : 3);
        emitVex3(sec, 2, pp, rops[0].reg.size == RegSize::Qword, false, rops[0].reg.code, rops[2].reg.code, rops[1], 0xF7, line);
        return;
    }
    if (m == "rorx" && rops.size() == 3 && rops[0].kind == OperandKind::Register && rops[2].kind == OperandKind::Immediate) {
        emitVex3(sec, 3, 3, rops[0].reg.size == RegSize::Qword, false, rops[0].reg.code, 0, rops[1], 0xF0, line, 1);
        emitU8(sec.bytes, static_cast<uint8_t>(rops[2].imm & 0xFF));
        return;
    }

    // System, FSGSBASE, Cache, XSAVE, CET, Entropy
    if ((m == "rdrand" || m == "rdseed") && rops.size() == 1 && rops[0].kind == OperandKind::Register) {
        emitModRMAndMem(sec, (m == "rdrand") ? 6 : 7, rops[0], line, rops[0].reg.size == RegSize::Qword, rops[0].reg.size == RegSize::Word, 0x0F, 0xC7, true);
        return;
    }
    if ((m == "rdfsbase" || m == "rdgsbase" || m == "wrfsbase" || m == "wrgsbase") && rops.size() == 1 && rops[0].kind == OperandKind::Register) {
        uint8_t ext = (m == "rdfsbase") ? 0 : (m == "rdgsbase" ? 1 : (m == "wrfsbase" ? 2 : 3));
        emitU8(sec.bytes, 0xF3);
        emitModRMAndMem(sec, ext, rops[0], line, rops[0].reg.size == RegSize::Qword, false, 0x0F, 0xAE, true);
        return;
    }
    if (rops.size() == 1 && rops[0].kind == OperandKind::Memory) {
        if (m == "lgdt")       { emitModRMAndMem(sec, 2, rops[0], line, false, false, 0x0F, 0x01, true); return; }
        if (m == "lidt")       { emitModRMAndMem(sec, 3, rops[0], line, false, false, 0x0F, 0x01, true); return; }
        if (m == "sgdt")       { emitModRMAndMem(sec, 0, rops[0], line, false, false, 0x0F, 0x01, true); return; }
        if (m == "sidt")       { emitModRMAndMem(sec, 1, rops[0], line, false, false, 0x0F, 0x01, true); return; }
        if (m == "invlpg")     { emitModRMAndMem(sec, 7, rops[0], line, false, false, 0x0F, 0x01, true); return; }
        if (m == "clflush")    { emitModRMAndMem(sec, 7, rops[0], line, false, false, 0x0F, 0xAE, true); return; }
        if (m == "clflushopt") { emitU8(sec.bytes, 0x66); emitModRMAndMem(sec, 7, rops[0], line, false, false, 0x0F, 0xAE, true); return; }
        if (m == "clwb")       { emitU8(sec.bytes, 0x66); emitModRMAndMem(sec, 6, rops[0], line, false, false, 0x0F, 0xAE, true); return; }
        if (m == "cldemote")   { emitModRMAndMem(sec, 0, rops[0], line, false, false, 0x0F, 0x1C, true); return; }
        if (m == "prefetchnta"){ emitModRMAndMem(sec, 0, rops[0], line, false, false, 0x0F, 0x18, true); return; }
        if (m == "prefetcht0") { emitModRMAndMem(sec, 1, rops[0], line, false, false, 0x0F, 0x18, true); return; }
        if (m == "prefetcht1") { emitModRMAndMem(sec, 2, rops[0], line, false, false, 0x0F, 0x18, true); return; }
        if (m == "prefetcht2") { emitModRMAndMem(sec, 3, rops[0], line, false, false, 0x0F, 0x18, true); return; }
        if (m == "prefetchw")  { emitModRMAndMem(sec, 1, rops[0], line, false, false, 0x0F, 0x0D, true); return; }
        if (m == "fxsave")     { emitModRMAndMem(sec, 0, rops[0], line, false, false, 0x0F, 0xAE, true); return; }
        if (m == "fxrstor")    { emitModRMAndMem(sec, 1, rops[0], line, false, false, 0x0F, 0xAE, true); return; }
        if (m == "ldmxcsr")    { emitModRMAndMem(sec, 2, rops[0], line, false, false, 0x0F, 0xAE, true); return; }
        if (m == "stmxcsr")    { emitModRMAndMem(sec, 3, rops[0], line, false, false, 0x0F, 0xAE, true); return; }
        if (m == "xsave")      { emitModRMAndMem(sec, 4, rops[0], line, false, false, 0x0F, 0xAE, true); return; }
        if (m == "xrstor")     { emitModRMAndMem(sec, 5, rops[0], line, false, false, 0x0F, 0xAE, true); return; }
        if (m == "xsaveopt")   { emitModRMAndMem(sec, 6, rops[0], line, false, false, 0x0F, 0xAE, true); return; }
        if (m == "xsavec")     { emitModRMAndMem(sec, 4, rops[0], line, false, false, 0x0F, 0xC7, true); return; }
        if (m == "xsaves")     { emitModRMAndMem(sec, 5, rops[0], line, false, false, 0x0F, 0xC7, true); return; }
        if (m == "xrstors")    { emitModRMAndMem(sec, 3, rops[0], line, false, false, 0x0F, 0xC7, true); return; }
        if (m == "rstorssp")   { emitU8(sec.bytes, 0xF3); emitModRMAndMem(sec, 5, rops[0], line, false, false, 0x0F, 0x01, true); return; }
        if (m == "clrssbsy")   { emitU8(sec.bytes, 0xF3); emitModRMAndMem(sec, 6, rops[0], line, false, false, 0x0F, 0xAE, true); return; }
    }
    if (m == "sldt" && rops.size() == 1) { emitModRMAndMem(sec, 0, rops[0], line, false, false, 0x0F, 0x00, true); return; }
    if (m == "str"  && rops.size() == 1) { emitModRMAndMem(sec, 1, rops[0], line, false, false, 0x0F, 0x00, true); return; }
    if (m == "smsw" && rops.size() == 1) { emitModRMAndMem(sec, 4, rops[0], line, false, false, 0x0F, 0x01, true); return; }
    if (m == "lmsw" && rops.size() == 1) { emitModRMAndMem(sec, 6, rops[0], line, false, false, 0x0F, 0x01, true); return; }
    if ((m == "incsspd" || m == "incsspq") && rops.size() == 1 && rops[0].kind == OperandKind::Register) {
        emitU8(sec.bytes, 0xF3); emitModRMAndMem(sec, 5, rops[0], line, m == "incsspq", false, 0x0F, 0xAE, true); return;
    }
    if ((m == "rdsspd" || m == "rdsspq") && rops.size() == 1 && rops[0].kind == OperandKind::Register) {
        emitU8(sec.bytes, 0xF3); emitModRMAndMem(sec, 1, rops[0], line, m == "rdsspq", false, 0x0F, 0x1E, true); return;
    }
    if ((m == "wrssd" || m == "wrssq") && rops.size() == 2 && rops[0].kind == OperandKind::Memory && rops[1].kind == OperandKind::Register) {
        emitGpr38(0, 0xF6, rops[1].reg.code, rops[0], m == "wrssq"); return;
    }
    if ((m == "wrussd" || m == "wrussq") && rops.size() == 2 && rops[0].kind == OperandKind::Memory && rops[1].kind == OperandKind::Register) {
        emitGpr38(0x66, 0xF5, rops[1].reg.code, rops[0], m == "wrussq"); return;
    }

    // CRC32
    if (m == "crc32" && rops.size() == 2 && rops[0].kind == OperandKind::Register) {
        bool w = (rops[0].reg.size == RegSize::Qword);
        RegSize srcSz = (rops[1].kind == OperandKind::Register) ? rops[1].reg.size : rops[1].sizeOverride;
        bool sz16 = (srcSz == RegSize::Word);
        uint8_t op3 = (srcSz == RegSize::Byte) ? 0xF0 : 0xF1;
        emitU8(sec.bytes, 0xF2);
        if (sz16) emitU8(sec.bytes, 0x66);
        bool r = (rops[0].reg.code & 8) != 0;
        bool x = (rops[1].kind == OperandKind::Memory && rops[1].mem.hasIndex && (rops[1].mem.index.code & 8) != 0);
        bool b = (rops[1].kind == OperandKind::Register && (rops[1].reg.code & 8) != 0) ||
                 (rops[1].kind == OperandKind::Memory && rops[1].mem.hasBase && !rops[1].mem.ripRelative && (rops[1].mem.base.code & 8) != 0);
        uint8_t rex = makeRex(w, r, x, b);
        if (rex != 0x40 || (srcSz == RegSize::Byte && rops[1].kind == OperandKind::Register && !rops[1].reg.isHighByte && rops[1].reg.code >= 4)) {
            emitU8(sec.bytes, rex);
        }
        emitU8(sec.bytes, 0x0F);
        emitU8(sec.bytes, 0x38);
        emitU8(sec.bytes, op3);
        emitMemTail(sec, rops[0].reg.code, rops[1], line);
        return;
    }

    // x87 FPU with operands
    if (m == "fxch" && rops.size() == 1 && rops[0].kind == OperandKind::Register && rops[0].reg.isSt) {
        emitU8(sec.bytes, 0xD9); emitU8(sec.bytes, static_cast<uint8_t>(0xC8 + (rops[0].reg.code & 7))); return;
    }
    if (m == "fld" && rops.size() == 1 && rops[0].kind == OperandKind::Register && rops[0].reg.isSt) {
        emitU8(sec.bytes, 0xD9); emitU8(sec.bytes, static_cast<uint8_t>(0xC0 + (rops[0].reg.code & 7))); return;
    }
    if (m == "fst" && rops.size() == 1 && rops[0].kind == OperandKind::Register && rops[0].reg.isSt) {
        emitU8(sec.bytes, 0xDD); emitU8(sec.bytes, static_cast<uint8_t>(0xD0 + (rops[0].reg.code & 7))); return;
    }
    if (m == "fstp" && rops.size() == 1 && rops[0].kind == OperandKind::Register && rops[0].reg.isSt) {
        emitU8(sec.bytes, 0xDD); emitU8(sec.bytes, static_cast<uint8_t>(0xD8 + (rops[0].reg.code & 7))); return;
    }
    if ((m == "faddp" || m == "fsubp" || m == "fmulp" || m == "fdivp") &&
        rops.size() == 2 && rops[0].kind == OperandKind::Register && rops[1].kind == OperandKind::Register &&
        rops[0].reg.isSt && rops[1].reg.isSt) {
        uint8_t base = (m == "faddp") ? 0xC0 : (m == "fmulp" ? 0xC8 : (m == "fsubp" ? 0xE8 : 0xF8));
        emitU8(sec.bytes, 0xDE); emitU8(sec.bytes, static_cast<uint8_t>(base + (rops[0].reg.code & 7))); return;
    }
    if (m == "fsub" && rops.size() == 2 && rops[0].kind == OperandKind::Register && rops[1].kind == OperandKind::Register &&
        rops[0].reg.isSt && rops[1].reg.isSt) {
        if (rops[0].reg.code == 0) { emitU8(sec.bytes, 0xD8); emitU8(sec.bytes, static_cast<uint8_t>(0xE0 + (rops[1].reg.code & 7))); }
        else { emitU8(sec.bytes, 0xDC); emitU8(sec.bytes, static_cast<uint8_t>(0xE8 + (rops[0].reg.code & 7))); }
        return;
    }
    if (m == "fild" && rops.size() == 1 && rops[0].kind == OperandKind::Memory) {
        bool is64 = (rops[0].sizeOverride == RegSize::Qword);
        bool is16 = (rops[0].sizeOverride == RegSize::Word);
        emitModRMAndMem(sec, is64 ? 5 : 0, rops[0], line, false, false, is64 ? 0xDF : (is16 ? 0xDF : 0xDB));
        return;
    }
    if (m == "fidiv" && rops.size() == 1 && rops[0].kind == OperandKind::Memory) {
        bool is16 = (rops[0].sizeOverride == RegSize::Word);
        emitModRMAndMem(sec, 6, rops[0], line, false, false, is16 ? 0xDE : 0xDA);
        return;
    }
    if ((m == "fld" || m == "fst" || m == "fstp" || m == "fadd" || m == "fsub" || m == "fmul" || m == "fdiv") &&
        rops.size() == 1 && rops[0].kind == OperandKind::Memory) {
        bool is64 = (rops[0].sizeOverride == RegSize::Qword);
        uint8_t baseOp = is64 ? 0xDC : 0xD8, ext = 0;
        if (m == "fld") { baseOp = is64 ? 0xDD : 0xD9; ext = 0; }
        else if (m == "fst") { baseOp = is64 ? 0xDD : 0xD9; ext = 2; }
        else if (m == "fstp") { baseOp = is64 ? 0xDD : 0xD9; ext = 3; }
        else if (m == "fadd") ext = 0;
        else if (m == "fmul") ext = 1;
        else if (m == "fsub") ext = 4;
        else if (m == "fdiv") ext = 6;
        emitModRMAndMem(sec, ext, rops[0], line, false, false, baseOp);
        return;
    }

    // Legacy SSE / SSE2 / SSE3 / SSSE3 / SSE4.1 / SSE4.2 / AES / SHA helpers
    auto emitSse2 = [&](uint8_t prefix, uint8_t op2, uint8_t regCode, const Operand& rmOp, bool forceW = false, int trailingImm = 0) {
        if (prefix != 0) emitU8(sec.bytes, prefix);
        emitModRMAndMem(sec, regCode, rmOp, line, forceW, false, 0x0F, op2, true, trailingImm);
    };
    auto emitSse38 = [&](uint8_t prefix, uint8_t op3, uint8_t regCode, const Operand& rmOp, bool forceW = false, int trailingImm = 0) {
        if (prefix != 0) emitU8(sec.bytes, prefix);
        bool r = (regCode & 8) != 0;
        bool x = (rmOp.kind == OperandKind::Memory && rmOp.mem.hasIndex && (rmOp.mem.index.code & 8) != 0);
        bool b = (rmOp.kind == OperandKind::Register && (rmOp.reg.code & 8) != 0) ||
                 (rmOp.kind == OperandKind::Memory && rmOp.mem.hasBase && !rmOp.mem.ripRelative && (rmOp.mem.base.code & 8) != 0);
        uint8_t rex = makeRex(forceW, r, x, b);
        if (rex != 0x40) emitU8(sec.bytes, rex);
        emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, 0x38); emitU8(sec.bytes, op3);
        emitMemTail(sec, regCode, rmOp, line, trailingImm);
    };
    auto emitSse3A = [&](uint8_t prefix, uint8_t op3, uint8_t regCode, const Operand& rmOp, uint8_t imm, bool forceW = false) {
        if (prefix != 0) emitU8(sec.bytes, prefix);
        bool r = (regCode & 8) != 0;
        bool x = (rmOp.kind == OperandKind::Memory && rmOp.mem.hasIndex && (rmOp.mem.index.code & 8) != 0);
        bool b = (rmOp.kind == OperandKind::Register && (rmOp.reg.code & 8) != 0) ||
                 (rmOp.kind == OperandKind::Memory && rmOp.mem.hasBase && !rmOp.mem.ripRelative && (rmOp.mem.base.code & 8) != 0);
        uint8_t rex = makeRex(forceW, r, x, b);
        if (rex != 0x40) emitU8(sec.bytes, rex);
        emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, 0x3A); emitU8(sec.bytes, op3);
        emitMemTail(sec, regCode, rmOp, line, 1);
        emitU8(sec.bytes, imm);
    };

    // SSE two-way moves
    struct SseMoveInfo { uint8_t pfx; uint8_t loadOp; uint8_t storeOp; };
    static const std::unordered_map<std::string, SseMoveInfo> sseMoveMap = {
        {"movss", {0xF3, 0x10, 0x11}}, {"movsd", {0xF2, 0x10, 0x11}},
        {"movaps", {0x00, 0x28, 0x29}}, {"movapd", {0x66, 0x28, 0x29}},
        {"movups", {0x00, 0x10, 0x11}}, {"movupd", {0x66, 0x10, 0x11}},
        {"movdqa", {0x66, 0x6F, 0x7F}}, {"movdqu", {0xF3, 0x6F, 0x7F}},
        {"movhps", {0x00, 0x16, 0x17}}, {"movlps", {0x00, 0x12, 0x13}},
        {"movhpd", {0x66, 0x16, 0x17}}, {"movlpd", {0x66, 0x12, 0x13}},
    };
    auto smIt = sseMoveMap.find(m);
    if (smIt != sseMoveMap.end() && rops.size() == 2) {
        if (rops[0].kind == OperandKind::Register && rops[0].reg.isXmm) {
            emitSse2(smIt->second.pfx, smIt->second.loadOp, rops[0].reg.code, rops[1]); return;
        }
        if (rops[0].kind == OperandKind::Memory && rops[1].kind == OperandKind::Register && rops[1].reg.isXmm) {
            emitSse2(smIt->second.pfx, smIt->second.storeOp, rops[1].reg.code, rops[0]); return;
        }
    }
    if ((m == "movntps" || m == "movntpd" || m == "movntdq") && rops.size() == 2 &&
        rops[0].kind == OperandKind::Memory && rops[1].kind == OperandKind::Register && rops[1].reg.isXmm) {
        uint8_t pfx = (m == "movntps") ? 0x00 : 0x66;
        uint8_t op = (m == "movntdq") ? 0xE7 : 0x2B;
        emitSse2(pfx, op, rops[1].reg.code, rops[0]); return;
    }
    if (m == "movntdqa" && rops.size() == 2 && rops[0].kind == OperandKind::Register && rops[0].reg.isXmm) {
        emitSse38(0x66, 0x2A, rops[0].reg.code, rops[1]); return;
    }
    if ((m == "movmskps" || m == "movmskpd" || m == "pmovmskb") && rops.size() == 2 &&
        rops[0].kind == OperandKind::Register && rops[1].kind == OperandKind::Register && rops[1].reg.isXmm) {
        uint8_t pfx = (m == "movmskps") ? 0x00 : 0x66;
        uint8_t op = (m == "pmovmskb") ? 0xD7 : 0x50;
        emitSse2(pfx, op, rops[0].reg.code, rops[1]); return;
    }

    // MOVQ / MOVD
    if (m == "movq" && rops.size() == 2) {
        if (rops[0].kind == OperandKind::Register && rops[0].reg.isXmm && rops[1].kind == OperandKind::Register && rops[1].reg.isXmm) {
            emitSse2(0xF3, 0x7E, rops[0].reg.code, rops[1]); return;
        }
        if (rops[0].kind == OperandKind::Register && rops[0].reg.isXmm) {
            emitSse2(0x66, 0x6E, rops[0].reg.code, rops[1], true); return;
        }
        if (rops[1].kind == OperandKind::Register && rops[1].reg.isXmm) {
            emitSse2(0x66, 0x7E, rops[1].reg.code, rops[0], true); return;
        }
    }
    if (m == "movd" && rops.size() == 2) {
        if (rops[0].kind == OperandKind::Register && rops[0].reg.isXmm) {
            emitSse2(0x66, 0x6E, rops[0].reg.code, rops[1], false); return;
        }
        if (rops[1].kind == OperandKind::Register && rops[1].reg.isXmm) {
            emitSse2(0x66, 0x7E, rops[1].reg.code, rops[0], false); return;
        }
    }

    // SSE 2-byte 0F xx ops
    struct SseOpInfo { uint8_t pfx; uint8_t op2; };
    static const std::unordered_map<std::string, SseOpInfo> sseOpMap = {
        {"movhlps",{0x00,0x12}}, {"movlhps",{0x00,0x16}}, {"movshdup",{0xF3,0x16}}, {"movsldup",{0xF3,0x12}},
        {"movddup",{0xF2,0x12}}, {"lddqu",{0xF2,0xF0}},
        {"addsd",{0xF2,0x58}}, {"subsd",{0xF2,0x5C}}, {"mulsd",{0xF2,0x59}}, {"divsd",{0xF2,0x5E}},
        {"sqrtsd",{0xF2,0x51}}, {"minsd",{0xF2,0x5D}}, {"maxsd",{0xF2,0x5F}}, {"cvtsd2ss",{0xF2,0x5A}},
        {"addss",{0xF3,0x58}}, {"subss",{0xF3,0x5C}}, {"mulss",{0xF3,0x59}}, {"divss",{0xF3,0x5E}},
        {"sqrtss",{0xF3,0x51}}, {"minss",{0xF3,0x5D}}, {"maxss",{0xF3,0x5F}}, {"rcpss",{0xF3,0x53}},
        {"rsqrtss",{0xF3,0x52}}, {"cvtss2sd",{0xF3,0x5A}},
        {"addpd",{0x66,0x58}}, {"subpd",{0x66,0x5C}}, {"mulpd",{0x66,0x59}}, {"divpd",{0x66,0x5E}},
        {"sqrtpd",{0x66,0x51}}, {"minpd",{0x66,0x5D}}, {"maxpd",{0x66,0x5F}}, {"xorpd",{0x66,0x57}},
        {"andpd",{0x66,0x54}}, {"andnpd",{0x66,0x55}}, {"orpd",{0x66,0x56}}, {"comisd",{0x66,0x2F}},
        {"ucomisd",{0x66,0x2E}}, {"haddpd",{0x66,0x7C}}, {"hsubpd",{0x66,0x7D}}, {"addsubpd",{0x66,0xD0}},
        {"unpcklpd",{0x66,0x14}}, {"unpckhpd",{0x66,0x15}},
        {"addps",{0x00,0x58}}, {"subps",{0x00,0x5C}}, {"mulps",{0x00,0x59}}, {"divps",{0x00,0x5E}},
        {"sqrtps",{0x00,0x51}}, {"minps",{0x00,0x5D}}, {"maxps",{0x00,0x5F}}, {"rcpps",{0x00,0x53}},
        {"rsqrtps",{0x00,0x52}}, {"xorps",{0x00,0x57}}, {"andps",{0x00,0x54}}, {"andnps",{0x00,0x55}},
        {"orps",{0x00,0x56}}, {"comiss",{0x00,0x2F}}, {"ucomiss",{0x00,0x2E}}, {"haddps",{0xF2,0x7C}},
        {"hsubps",{0xF2,0x7D}}, {"addsubps",{0xF2,0xD0}}, {"unpcklps",{0x00,0x14}}, {"unpckhps",{0x00,0x15}},
        {"pxor",{0x66,0xEF}}, {"pand",{0x66,0xDB}}, {"pandn",{0x66,0xDF}}, {"por",{0x66,0xEB}},
        {"paddb",{0x66,0xFC}}, {"paddw",{0x66,0xFD}}, {"paddd",{0x66,0xFE}}, {"paddq",{0x66,0xD4}},
        {"psubb",{0x66,0xF8}}, {"psubw",{0x66,0xF9}}, {"psubd",{0x66,0xFA}}, {"psubq",{0x66,0xFB}},
        {"paddsb",{0x66,0xEC}}, {"paddsw",{0x66,0xED}}, {"psubsb",{0x66,0xE8}}, {"psubsw",{0x66,0xE9}},
        {"paddusb",{0x66,0xDC}}, {"paddusw",{0x66,0xDD}}, {"psubusb",{0x66,0xD8}}, {"psubusw",{0x66,0xD9}},
        {"pmullw",{0x66,0xD5}}, {"pmulhw",{0x66,0xE5}}, {"pmulhuw",{0x66,0xE4}}, {"pmuludq",{0x66,0xF4}},
        {"pmaddwd",{0x66,0xF5}}, {"pavgb",{0x66,0xE0}}, {"pavgw",{0x66,0xE3}}, {"psadbw",{0x66,0xF6}},
        {"pminub",{0x66,0xDA}}, {"pminsw",{0x66,0xEA}}, {"pmaxub",{0x66,0xDE}}, {"pmaxsw",{0x66,0xEE}},
        {"pcmpeqb",{0x66,0x74}}, {"pcmpeqw",{0x66,0x75}}, {"pcmpeqd",{0x66,0x76}},
        {"pcmpgtb",{0x66,0x64}}, {"pcmpgtw",{0x66,0x65}}, {"pcmpgtd",{0x66,0x66}},
        {"punpcklbw",{0x66,0x60}}, {"punpcklwd",{0x66,0x61}}, {"punpckldq",{0x66,0x62}}, {"punpcklqdq",{0x66,0x6C}},
        {"punpckhbw",{0x66,0x68}}, {"punpckhwd",{0x66,0x69}}, {"punpckhdq",{0x66,0x6A}}, {"punpckhqdq",{0x66,0x6D}},
        {"packsswb",{0x66,0x63}}, {"packssdw",{0x66,0x6B}}, {"packuswb",{0x66,0x67}},
        {"psllw",{0x66,0xF1}}, {"pslld",{0x66,0xF2}}, {"psllq",{0x66,0xF3}},
        {"psrlw",{0x66,0xD1}}, {"psrld",{0x66,0xD2}}, {"psrlq",{0x66,0xD3}},
        {"psraw",{0x66,0xE1}}, {"psrad",{0x66,0xE2}},
        {"cvtps2pd",{0x00,0x5A}}, {"cvtpd2ps",{0x66,0x5A}}, {"cvtps2dq",{0x66,0x5B}}, {"cvttps2dq",{0xF3,0x5B}},
        {"cvtpd2dq",{0xF2,0xE6}}, {"cvttpd2dq",{0x66,0xE6}}, {"cvtdq2ps",{0x00,0x5B}}, {"cvtdq2pd",{0xF3,0xE6}},
    };
    auto soIt = sseOpMap.find(m);
    if (soIt != sseOpMap.end() && rops.size() == 2 && rops[0].kind == OperandKind::Register && rops[0].reg.isXmm) {
        emitSse2(soIt->second.pfx, soIt->second.op2, rops[0].reg.code, rops[1]);
        return;
    }

    // SSE 0F 38 xx ops (SSSE3 / SSE4.1 / SSE4.2 / AES-NI / SHA)
    static const std::unordered_map<std::string, SseOpInfo> sse38Map = {
        {"pshufb",{0x66,0x00}}, {"phaddw",{0x66,0x01}}, {"phaddd",{0x66,0x02}}, {"phaddsw",{0x66,0x03}},
        {"pmaddubsw",{0x66,0x04}}, {"phsubw",{0x66,0x05}}, {"phsubd",{0x66,0x06}}, {"phsubsw",{0x66,0x07}},
        {"psignb",{0x66,0x08}}, {"psignw",{0x66,0x09}}, {"psignd",{0x66,0x0A}}, {"pmulhrsw",{0x66,0x0B}},
        {"pblendvb",{0x66,0x10}}, {"blendvps",{0x66,0x14}}, {"blendvpd",{0x66,0x15}}, {"ptest",{0x66,0x17}},
        {"pabsb",{0x66,0x1C}}, {"pabsw",{0x66,0x1D}}, {"pabsd",{0x66,0x1E}},
        {"pmovsxbw",{0x66,0x20}}, {"pmovsxbd",{0x66,0x21}}, {"pmovsxbq",{0x66,0x22}}, {"pmovsxwd",{0x66,0x23}},
        {"pmovsxwq",{0x66,0x24}}, {"pmovsxdq",{0x66,0x25}}, {"pmuldq",{0x66,0x28}}, {"pcmpeqq",{0x66,0x29}},
        {"packusdw",{0x66,0x2B}}, {"pmovzxbw",{0x66,0x30}}, {"pmovzxbd",{0x66,0x31}}, {"pmovzxbq",{0x66,0x32}},
        {"pmovzxwd",{0x66,0x33}}, {"pmovzxwq",{0x66,0x34}}, {"pmovzxdq",{0x66,0x35}}, {"pcmpgtq",{0x66,0x37}},
        {"pminsb",{0x66,0x38}}, {"pminsd",{0x66,0x39}}, {"pminuw",{0x66,0x3A}}, {"pminud",{0x66,0x3B}},
        {"pmaxsb",{0x66,0x3C}}, {"pmaxsd",{0x66,0x3D}}, {"pmaxuw",{0x66,0x3E}}, {"pmaxud",{0x66,0x3F}},
        {"pmulld",{0x66,0x40}}, {"phminposuw",{0x66,0x41}},
        {"aesimc",{0x66,0xDB}}, {"aesenc",{0x66,0xDC}}, {"aesenclast",{0x66,0xDD}},
        {"aesdec",{0x66,0xDE}}, {"aesdeclast",{0x66,0xDF}},
        {"sha1nexte",{0x00,0xC8}}, {"sha1msg1",{0x00,0xC9}}, {"sha1msg2",{0x00,0xCA}},
        {"sha256rnds2",{0x00,0xCB}}, {"sha256msg1",{0x00,0xCC}}, {"sha256msg2",{0x00,0xCD}},
    };
    auto s38It = sse38Map.find(m);
    if (s38It != sse38Map.end() && rops.size() == 2 && rops[0].kind == OperandKind::Register && rops[0].reg.isXmm) {
        emitSse38(s38It->second.pfx, s38It->second.op2, rops[0].reg.code, rops[1]);
        return;
    }

    // SSE 0F 3A xx imm8 ops
    static const std::unordered_map<std::string, SseOpInfo> sse3AMap = {
        {"roundps",{0x66,0x08}}, {"roundpd",{0x66,0x09}}, {"roundss",{0x66,0x0A}}, {"roundsd",{0x66,0x0B}},
        {"blendps",{0x66,0x0C}}, {"blendpd",{0x66,0x0D}}, {"pblendw",{0x66,0x0E}}, {"palignr",{0x66,0x0F}},
        {"dpps",{0x66,0x40}}, {"dppd",{0x66,0x41}}, {"mpsadbw",{0x66,0x42}}, {"pclmulqdq",{0x66,0x44}},
        {"pcmpestrm",{0x66,0x60}}, {"pcmpestri",{0x66,0x61}}, {"pcmpistrm",{0x66,0x62}}, {"pcmpistri",{0x66,0x63}},
        {"aeskeygenassist",{0x66,0xDF}}, {"sha1rnds4",{0x00,0xCC}},
    };
    auto s3AIt = sse3AMap.find(m);
    if (s3AIt != sse3AMap.end() && rops.size() == 3 && rops[0].kind == OperandKind::Register && rops[0].reg.isXmm && rops[2].kind == OperandKind::Immediate) {
        emitSse3A(s3AIt->second.pfx, s3AIt->second.op2, rops[0].reg.code, rops[1], static_cast<uint8_t>(rops[2].imm & 0xFF));
        return;
    }

    // SSE imm8 ops: pshufd, pshuflw, pshufhw, shufps, shufpd, cmpps/pd/ss/sd
    if (rops.size() == 3 && rops[0].kind == OperandKind::Register && rops[0].reg.isXmm && rops[2].kind == OperandKind::Immediate) {
        uint8_t imm = static_cast<uint8_t>(rops[2].imm & 0xFF);
        if (m == "pshufd")  { emitSse2(0x66, 0x70, rops[0].reg.code, rops[1], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "pshuflw") { emitSse2(0xF2, 0x70, rops[0].reg.code, rops[1], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "pshufhw") { emitSse2(0xF3, 0x70, rops[0].reg.code, rops[1], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "shufps")  { emitSse2(0x00, 0xC6, rops[0].reg.code, rops[1], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "shufpd")  { emitSse2(0x66, 0xC6, rops[0].reg.code, rops[1], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "cmpps")   { emitSse2(0x00, 0xC2, rops[0].reg.code, rops[1], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "cmppd")   { emitSse2(0x66, 0xC2, rops[0].reg.code, rops[1], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "cmpss")   { emitSse2(0xF3, 0xC2, rops[0].reg.code, rops[1], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "cmpsd")   { emitSse2(0xF2, 0xC2, rops[0].reg.code, rops[1], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "pinsrb")  { emitSse3A(0x66, 0x20, rops[0].reg.code, rops[1], imm); return; }
        if (m == "pinsrw")  { emitSse2(0x66, 0xC4, rops[0].reg.code, rops[1], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "pinsrd")  { emitSse3A(0x66, 0x22, rops[0].reg.code, rops[1], imm); return; }
        if (m == "pinsrq")  { emitSse3A(0x66, 0x22, rops[0].reg.code, rops[1], imm, true); return; }
    }
    if (rops.size() == 3 && rops[1].kind == OperandKind::Register && rops[1].reg.isXmm && rops[2].kind == OperandKind::Immediate) {
        uint8_t imm = static_cast<uint8_t>(rops[2].imm & 0xFF);
        if (m == "pextrb") { emitSse3A(0x66, 0x14, rops[1].reg.code, rops[0], imm); return; }
        if (m == "pextrw") { emitSse3A(0x66, 0x15, rops[1].reg.code, rops[0], imm); return; }
        if (m == "pextrd") { emitSse3A(0x66, 0x16, rops[1].reg.code, rops[0], imm); return; }
        if (m == "pextrq") { emitSse3A(0x66, 0x16, rops[1].reg.code, rops[0], imm, true); return; }
    }

    // SSE immediate shifts
    if (rops.size() == 2 && rops[0].kind == OperandKind::Register && rops[0].reg.isXmm && rops[1].kind == OperandKind::Immediate) {
        uint8_t imm = static_cast<uint8_t>(rops[1].imm & 0xFF);
        if (m == "psllw")  { emitSse2(0x66, 0x71, 6, rops[0], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "psrlw")  { emitSse2(0x66, 0x71, 2, rops[0], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "psraw")  { emitSse2(0x66, 0x71, 4, rops[0], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "pslld")  { emitSse2(0x66, 0x72, 6, rops[0], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "psrld")  { emitSse2(0x66, 0x72, 2, rops[0], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "psrad")  { emitSse2(0x66, 0x72, 4, rops[0], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "psllq")  { emitSse2(0x66, 0x73, 6, rops[0], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "psrlq")  { emitSse2(0x66, 0x73, 2, rops[0], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "pslldq") { emitSse2(0x66, 0x73, 7, rops[0], false, 1); emitU8(sec.bytes, imm); return; }
        if (m == "psrldq") { emitSse2(0x66, 0x73, 3, rops[0], false, 1); emitU8(sec.bytes, imm); return; }
    }

    // SSE conversions with GPRs
    static const std::unordered_map<std::string, SseOpInfo> sseCvtMap = {
        {"cvtsi2sd",{0xF2,0x2A}}, {"cvtsi2ss",{0xF3,0x2A}},
        {"cvtsd2si",{0xF2,0x2D}}, {"cvtss2si",{0xF3,0x2D}},
        {"cvttsd2si",{0xF2,0x2C}}, {"cvttss2si",{0xF3,0x2C}},
    };
    auto cvIt = sseCvtMap.find(m);
    if (cvIt != sseCvtMap.end() && rops.size() == 2 && rops[0].kind == OperandKind::Register) {
        bool w = (m == "cvtsi2sd" || m == "cvtsi2ss")
                 ? ((rops[1].kind == OperandKind::Register && rops[1].reg.size == RegSize::Qword) || rops[1].sizeOverride == RegSize::Qword)
                 : (rops[0].reg.size == RegSize::Qword);
        emitSse2(cvIt->second.pfx, cvIt->second.op2, rops[0].reg.code, rops[1], w);
        return;
    }

    // AVX-512 Opmask instructions (k0..k7)
    auto emitK = [&](uint8_t pp, bool L, bool w, uint8_t dst, uint8_t vvvv, const Operand& rm, uint8_t opcode, int imm = -1) {
        emitVex3(sec, 1, pp, w, L, dst, vvvv, rm, opcode, line, imm >= 0 ? 1 : 0);
        if (imm >= 0) emitU8(sec.bytes, static_cast<uint8_t>(imm & 0xFF));
    };
    if (m.size() >= 4 && rops.size() >= 2 && rops[0].kind == OperandKind::Register && rops[0].reg.isMask) {
        if (rops.size() == 3 && rops[1].kind == OperandKind::Register && rops[1].reg.isMask) {
            if (m == "kandw")  { emitK(0, true,  false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x41); return; }
            if (m == "kandb")  { emitK(1, true,  false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x41); return; }
            if (m == "kandq")  { emitK(0, true,  true,  rops[0].reg.code, rops[1].reg.code, rops[2], 0x41); return; }
            if (m == "kandd")  { emitK(1, true,  true,  rops[0].reg.code, rops[1].reg.code, rops[2], 0x41); return; }
            if (m == "kandnw") { emitK(0, true,  false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x42); return; }
            if (m == "kandnb") { emitK(1, true,  false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x42); return; }
            if (m == "kandnq") { emitK(0, true,  true,  rops[0].reg.code, rops[1].reg.code, rops[2], 0x42); return; }
            if (m == "kandnd") { emitK(1, true,  true,  rops[0].reg.code, rops[1].reg.code, rops[2], 0x42); return; }
            if (m == "korw")   { emitK(0, true,  false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x45); return; }
            if (m == "korb")   { emitK(1, true,  false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x45); return; }
            if (m == "korq")   { emitK(0, true,  true,  rops[0].reg.code, rops[1].reg.code, rops[2], 0x45); return; }
            if (m == "kord")   { emitK(1, true,  true,  rops[0].reg.code, rops[1].reg.code, rops[2], 0x45); return; }
            if (m == "kxnorw") { emitK(0, true,  false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x46); return; }
            if (m == "kxnorb") { emitK(1, true,  false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x46); return; }
            if (m == "kxnorq") { emitK(0, true,  true,  rops[0].reg.code, rops[1].reg.code, rops[2], 0x46); return; }
            if (m == "kxnord") { emitK(1, true,  true,  rops[0].reg.code, rops[1].reg.code, rops[2], 0x46); return; }
            if (m == "kxorw")  { emitK(0, true,  false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x47); return; }
            if (m == "kxorb")  { emitK(1, true,  false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x47); return; }
            if (m == "kxorq")  { emitK(0, true,  true,  rops[0].reg.code, rops[1].reg.code, rops[2], 0x47); return; }
            if (m == "kxord")  { emitK(1, true,  true,  rops[0].reg.code, rops[1].reg.code, rops[2], 0x47); return; }
            if (m == "kaddw")  { emitK(0, true,  false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x4A); return; }
            if (m == "kaddb")  { emitK(1, true,  false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x4A); return; }
            if (m == "kaddq")  { emitK(0, true,  true,  rops[0].reg.code, rops[1].reg.code, rops[2], 0x4A); return; }
            if (m == "kaddd")  { emitK(1, true,  true,  rops[0].reg.code, rops[1].reg.code, rops[2], 0x4A); return; }
            if (m == "kunpckbw"){ emitK(1, true, false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x4B); return; }
            if (m == "kunpckwd"){ emitK(0, true, false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x4B); return; }
            if (m == "kunpckdq"){ emitK(0, true, true,  rops[0].reg.code, rops[1].reg.code, rops[2], 0x4B); return; }
        }
        if (rops.size() == 2) {
            if (m == "knotw") { emitK(0, false, false, rops[0].reg.code, 0, rops[1], 0x44); return; }
            if (m == "knotb") { emitK(1, false, false, rops[0].reg.code, 0, rops[1], 0x44); return; }
            if (m == "knotq") { emitK(0, false, true,  rops[0].reg.code, 0, rops[1], 0x44); return; }
            if (m == "knotd") { emitK(1, false, true,  rops[0].reg.code, 0, rops[1], 0x44); return; }
            if (m == "ktestw"){ emitK(0, false, false, rops[0].reg.code, 0, rops[1], 0x99); return; }
            if (m == "ktestb"){ emitK(1, false, false, rops[0].reg.code, 0, rops[1], 0x99); return; }
            if (m == "ktestq"){ emitK(0, false, true,  rops[0].reg.code, 0, rops[1], 0x99); return; }
            if (m == "ktestd"){ emitK(1, false, true,  rops[0].reg.code, 0, rops[1], 0x99); return; }
            if (m == "kortestw"){ emitK(0, false, false, rops[0].reg.code, 0, rops[1], 0x98); return; }
            if (m == "kortestb"){ emitK(1, false, false, rops[0].reg.code, 0, rops[1], 0x98); return; }
            if (m == "kortestq"){ emitK(0, false, true,  rops[0].reg.code, 0, rops[1], 0x98); return; }
            if (m == "kortestd"){ emitK(1, false, true,  rops[0].reg.code, 0, rops[1], 0x98); return; }
            if (m == "kmovw" || m == "kmovb" || m == "kmovq" || m == "kmovd") {
                uint8_t pp = (m == "kmovw") ? 0 : (m == "kmovb" ? 1 : (m == "kmovq" ? 3 : 3));
                bool w = (m == "kmovq" || m == "kmovb" ? false : (m == "kmovd" ? false : false));
                if (m == "kmovq") { pp = 3; w = true; }
                if (m == "kmovd") { pp = 3; w = false; }
                if (rops[1].kind == OperandKind::Register && !rops[1].reg.isMask) {
                    emitK(pp, false, w, rops[0].reg.code, 0, rops[1], 0x92);
                } else {
                    emitK((m == "kmovb" || m == "kmovd") ? 1 : 0, false, (m == "kmovd" || m == "kmovq"), rops[0].reg.code, 0, rops[1], 0x90);
                }
                return;
            }
        }
        if (rops.size() == 3 && rops[2].kind == OperandKind::Immediate) {
            uint8_t imm = static_cast<uint8_t>(rops[2].imm & 0xFF);
            if (m == "kshiftrb") { emitVex3(sec, 3, 1, false, false, rops[0].reg.code, 0, rops[1], 0x30, line, 1); emitU8(sec.bytes, imm); return; }
            if (m == "kshiftrw") { emitVex3(sec, 3, 1, true,  false, rops[0].reg.code, 0, rops[1], 0x30, line, 1); emitU8(sec.bytes, imm); return; }
            if (m == "kshiftrd") { emitVex3(sec, 3, 1, false, false, rops[0].reg.code, 0, rops[1], 0x31, line, 1); emitU8(sec.bytes, imm); return; }
            if (m == "kshiftrq") { emitVex3(sec, 3, 1, true,  false, rops[0].reg.code, 0, rops[1], 0x31, line, 1); emitU8(sec.bytes, imm); return; }
            if (m == "kshiftlb") { emitVex3(sec, 3, 1, false, false, rops[0].reg.code, 0, rops[1], 0x32, line, 1); emitU8(sec.bytes, imm); return; }
            if (m == "kshiftlw") { emitVex3(sec, 3, 1, true,  false, rops[0].reg.code, 0, rops[1], 0x32, line, 1); emitU8(sec.bytes, imm); return; }
            if (m == "kshiftld") { emitVex3(sec, 3, 1, false, false, rops[0].reg.code, 0, rops[1], 0x33, line, 1); emitU8(sec.bytes, imm); return; }
            if (m == "kshiftlq") { emitVex3(sec, 3, 1, true,  false, rops[0].reg.code, 0, rops[1], 0x33, line, 1); emitU8(sec.bytes, imm); return; }
        }
    }
    if ((m == "kmovw" || m == "kmovb" || m == "kmovq" || m == "kmovd") && rops.size() == 2 &&
        rops[1].kind == OperandKind::Register && rops[1].reg.isMask) {
        if (rops[0].kind == OperandKind::Register && !rops[0].reg.isMask) {
            emitK(3, false, m == "kmovq", rops[0].reg.code, 0, rops[1], 0x93);
            return;
        }
        emitK((m == "kmovb" || m == "kmovd") ? 1 : 0, false, (m == "kmovd" || m == "kmovq"), rops[1].reg.code, 0, rops[0], 0x91);
        return;
    }

    // AVX / AVX2 / AVX-512 2-op moves
    struct AvxMoveInfo { uint8_t mm; uint8_t pp; bool w; uint8_t loadOp; uint8_t storeOp; bool forceEvex; };
    static const std::unordered_map<std::string, AvxMoveInfo> avxMoveMap = {
        {"vmovaps",   {1, 0, false, 0x28, 0x29, false}},
        {"vmovapd",   {1, 1, true,  0x28, 0x29, false}},
        {"vmovups",   {1, 0, false, 0x10, 0x11, false}},
        {"vmovupd",   {1, 1, true,  0x10, 0x11, false}},
        {"vmovdqa",   {1, 1, false, 0x6F, 0x7F, false}},
        {"vmovdqu",   {1, 2, false, 0x6F, 0x7F, false}},
        {"vmovdqa32", {1, 1, false, 0x6F, 0x7F, true}},
        {"vmovdqa64", {1, 1, true,  0x6F, 0x7F, true}},
        {"vmovdqu8",  {1, 3, false, 0x6F, 0x7F, true}},
        {"vmovdqu16", {1, 3, true,  0x6F, 0x7F, true}},
        {"vmovdqu32", {1, 2, false, 0x6F, 0x7F, true}},
        {"vmovdqu64", {1, 2, true,  0x6F, 0x7F, true}},
        {"vmovss",    {1, 2, false, 0x10, 0x11, false}},
        {"vmovsd",    {1, 3, true,  0x10, 0x11, false}},
    };
    auto amIt = avxMoveMap.find(m);
    if (amIt != avxMoveMap.end() && rops.size() == 2) {
        const auto& info = amIt->second;
        bool useEvex = info.forceEvex || needsEvexForOperands(rops);
        if (rops[0].kind == OperandKind::Register && (rops[0].reg.isXmm || rops[0].reg.isYmm || rops[0].reg.isZmm)) {
            if (useEvex) {
                bool isScalar = (m == "vmovss" || m == "vmovsd");
                emitEvex(sec, info.mm, info.pp, info.w, evexLLFromOperands(rops, isScalar),
                         rops[0].reg.code, 0, rops[1], info.loadOp, rops[0].opmask, rops[0].zeroMask,
                         rops[1].broadcast || rops[1].sae, line);
            } else {
                emitVex3(sec, info.mm, info.pp, false, rops[0].reg.isYmm, rops[0].reg.code, 0, rops[1], info.loadOp, line);
            }
            return;
        }
        if (rops[0].kind == OperandKind::Memory && rops[1].kind == OperandKind::Register &&
            (rops[1].reg.isXmm || rops[1].reg.isYmm || rops[1].reg.isZmm)) {
            if (useEvex) {
                bool isScalar = (m == "vmovss" || m == "vmovsd");
                emitEvex(sec, info.mm, info.pp, info.w, evexLLFromOperands(rops, isScalar),
                         rops[1].reg.code, 0, rops[0], info.storeOp, rops[0].opmask, rops[0].zeroMask, false, line);
            } else {
                emitVex3(sec, info.mm, info.pp, false, rops[1].reg.isYmm, rops[1].reg.code, 0, rops[0], info.storeOp, line);
            }
            return;
        }
    }

    // VMOVD / VMOVQ
    if (m == "vmovd" && rops.size() == 2) {
        if (rops[0].kind == OperandKind::Register && rops[0].reg.isXmm) { emitVex3(sec, 1, 1, false, false, rops[0].reg.code, 0, rops[1], 0x6E, line); return; }
        if (rops[1].kind == OperandKind::Register && rops[1].reg.isXmm) { emitVex3(sec, 1, 1, false, false, rops[1].reg.code, 0, rops[0], 0x7E, line); return; }
    }
    if (m == "vmovq" && rops.size() == 2) {
        if (rops[0].kind == OperandKind::Register && rops[0].reg.isXmm && rops[1].kind == OperandKind::Register && rops[1].reg.isXmm) {
            emitVex3(sec, 1, 2, false, false, rops[0].reg.code, 0, rops[1], 0x7E, line); return;
        }
        if (rops[0].kind == OperandKind::Register && rops[0].reg.isXmm) { emitVex3(sec, 1, 1, true, false, rops[0].reg.code, 0, rops[1], 0x6E, line); return; }
        if (rops[1].kind == OperandKind::Register && rops[1].reg.isXmm) { emitVex3(sec, 1, 1, true, false, rops[1].reg.code, 0, rops[0], 0x7E, line); return; }
    }

    // AVX / AVX2 / AVX-512 2-op unary & broadcast
    struct AvxUnaryInfo { uint8_t mm; uint8_t pp; bool w; uint8_t opcode; bool forceEvex; };
    static const std::unordered_map<std::string, AvxUnaryInfo> avxUnaryMap = {
        {"vsqrtps",{1,0,false,0x51,false}}, {"vsqrtpd",{1,1,true,0x51,false}},
        {"vrcpps",{1,0,false,0x53,false}},  {"vrsqrtps",{1,0,false,0x52,false}},
        {"vmovshdup",{1,2,false,0x16,false}},{"vmovsldup",{1,2,false,0x12,false}},
        {"vmovddup",{1,3,true,0x12,false}}, {"vlddqu",{1,3,false,0xF0,false}},
        {"vbroadcastss",{2,1,false,0x18,false}}, {"vbroadcastsd",{2,1,true,0x19,false}},
        {"vbroadcastf128",{2,1,false,0x1A,false}},{"vbroadcasti128",{2,1,false,0x5A,false}},
        {"vpbroadcastb",{2,1,false,0x78,false}}, {"vpbroadcastw",{2,1,false,0x79,false}},
        {"vpbroadcastd",{2,1,false,0x58,false}}, {"vpbroadcastq",{2,1,true,0x59,false}},
        {"vpabsb",{2,1,false,0x1C,false}}, {"vpabsw",{2,1,false,0x1D,false}},
        {"vpabsd",{2,1,false,0x1E,false}}, {"vpabsq",{2,1,true,0x1F,true}},
        {"vpmovsxbw",{2,1,false,0x20,false}}, {"vpmovsxbd",{2,1,false,0x21,false}}, {"vpmovsxbq",{2,1,false,0x22,false}},
        {"vpmovsxwd",{2,1,false,0x23,false}}, {"vpmovsxwq",{2,1,false,0x24,false}}, {"vpmovsxdq",{2,1,false,0x25,false}},
        {"vpmovzxbw",{2,1,false,0x30,false}}, {"vpmovzxbd",{2,1,false,0x31,false}}, {"vpmovzxbq",{2,1,false,0x32,false}},
        {"vpmovzxwd",{2,1,false,0x33,false}}, {"vpmovzxwq",{2,1,false,0x34,false}}, {"vpmovzxdq",{2,1,false,0x35,false}},
        {"vcvtps2pd",{1,0,false,0x5A,false}}, {"vcvtpd2ps",{1,1,true,0x5A,false}},
        {"vcvtps2dq",{1,1,false,0x5B,false}}, {"vcvttps2dq",{1,2,false,0x5B,false}},
        {"vcvtpd2dq",{1,3,true,0xE6,false}},  {"vcvttpd2dq",{1,1,true,0xE6,false}},
        {"vcvtdq2ps",{1,0,false,0x5B,false}}, {"vcvtdq2pd",{1,2,false,0xE6,false}},
        {"vcvtph2ps",{2,1,false,0x13,false}}, {"vaesimc",{2,1,false,0xDB,false}},
        {"vptest",{2,1,false,0x17,false}}, {"vcomiss",{1,0,false,0x2F,false}}, {"vcomisd",{1,1,true,0x2F,false}},
        {"vucomiss",{1,0,false,0x2E,false}}, {"vucomisd",{1,1,true,0x2E,false}},
    };
    auto auIt = avxUnaryMap.find(m);
    if (auIt != avxUnaryMap.end() && rops.size() == 2 && rops[0].kind == OperandKind::Register) {
        const auto& info = auIt->second;
        bool useEvex = info.forceEvex || needsEvexForOperands(rops);
        if (useEvex) {
            emitEvex(sec, info.mm, info.pp, info.w, evexLLFromOperands(rops, false),
                     rops[0].reg.code, 0, rops[1], info.opcode, rops[0].opmask, rops[0].zeroMask,
                     rops[1].broadcast || rops[1].sae, line);
        } else {
            bool L = rops[0].reg.isYmm || (m == "vbroadcastf128" || m == "vbroadcasti128");
            emitVex3(sec, info.mm, info.pp, info.w && (m == "vpbroadcastq"), L, rops[0].reg.code, 0, rops[1], info.opcode, line);
        }
        return;
    }

    // AVX / AVX2 / FMA3 / AVX-512 / VNNI 3-op instructions
    struct Avx3Info { uint8_t mm; uint8_t pp; bool w; uint8_t opcode; bool isScalar; bool forceEvex; };
    static const std::unordered_map<std::string, Avx3Info> avx3Map = {
        // Float / Double ALU
        {"vaddps",{1,0,false,0x58,false,false}}, {"vaddpd",{1,1,true,0x58,false,false}},
        {"vaddss",{1,2,false,0x58,true,false}},  {"vaddsd",{1,3,true,0x58,true,false}},
        {"vsubps",{1,0,false,0x5C,false,false}}, {"vsubpd",{1,1,true,0x5C,false,false}},
        {"vsubss",{1,2,false,0x5C,true,false}},  {"vsubsd",{1,3,true,0x5C,true,false}},
        {"vmulps",{1,0,false,0x59,false,false}}, {"vmulpd",{1,1,true,0x59,false,false}},
        {"vmulss",{1,2,false,0x59,true,false}},  {"vmulsd",{1,3,true,0x59,true,false}},
        {"vdivps",{1,0,false,0x5E,false,false}}, {"vdivpd",{1,1,true,0x5E,false,false}},
        {"vdivss",{1,2,false,0x5E,true,false}},  {"vdivsd",{1,3,true,0x5E,true,false}},
        {"vminps",{1,0,false,0x5D,false,false}}, {"vminpd",{1,1,true,0x5D,false,false}},
        {"vminss",{1,2,false,0x5D,true,false}},  {"vminsd",{1,3,true,0x5D,true,false}},
        {"vmaxps",{1,0,false,0x5F,false,false}}, {"vmaxpd",{1,1,true,0x5F,false,false}},
        {"vmaxss",{1,2,false,0x5F,true,false}},  {"vmaxsd",{1,3,true,0x5F,true,false}},
        {"vsqrtss",{1,2,false,0x51,true,false}}, {"vsqrtsd",{1,3,true,0x51,true,false}},
        {"vrcpss",{1,2,false,0x53,true,false}},  {"vrsqrtss",{1,2,false,0x52,true,false}},
        {"vhaddps",{1,3,false,0x7C,false,false}},{"vhaddpd",{1,1,true,0x7C,false,false}},
        {"vhsubps",{1,3,false,0x7D,false,false}},{"vhsubpd",{1,1,true,0x7D,false,false}},
        {"vaddsubps",{1,3,false,0xD0,false,false}},{"vaddsubpd",{1,1,true,0xD0,false,false}},
        {"vandps",{1,0,false,0x54,false,false}}, {"vandpd",{1,1,true,0x54,false,false}},
        {"vandnps",{1,0,false,0x55,false,false}},{"vandnpd",{1,1,true,0x55,false,false}},
        {"vorps",{1,0,false,0x56,false,false}},  {"vorpd",{1,1,true,0x56,false,false}},
        {"vxorps",{1,0,false,0x57,false,false}}, {"vxorpd",{1,1,true,0x57,false,false}},
        {"vunpcklps",{1,0,false,0x14,false,false}},{"vunpcklpd",{1,1,true,0x14,false,false}},
        {"vunpckhps",{1,0,false,0x15,false,false}},{"vunpckhpd",{1,1,true,0x15,false,false}},
        {"vmovhlps",{1,0,false,0x12,false,false}},{"vmovlhps",{1,0,false,0x16,false,false}},
        // Integer SIMD
        {"vpaddb",{1,1,false,0xFC,false,false}}, {"vpaddw",{1,1,false,0xFD,false,false}},
        {"vpaddd",{1,1,false,0xFE,false,false}}, {"vpaddq",{1,1,true,0xD4,false,false}},
        {"vpsubb",{1,1,false,0xF8,false,false}}, {"vpsubw",{1,1,false,0xF9,false,false}},
        {"vpsubd",{1,1,false,0xFA,false,false}}, {"vpsubq",{1,1,true,0xFB,false,false}},
        {"vpaddsb",{1,1,false,0xEC,false,false}},{"vpaddsw",{1,1,false,0xED,false,false}},
        {"vpsubsb",{1,1,false,0xE8,false,false}},{"vpsubsw",{1,1,false,0xE9,false,false}},
        {"vpaddusb",{1,1,false,0xDC,false,false}},{"vpaddusw",{1,1,false,0xDD,false,false}},
        {"vpsubusb",{1,1,false,0xD8,false,false}},{"vpsubusw",{1,1,false,0xD9,false,false}},
        {"vpmullw",{1,1,false,0xD5,false,false}},{"vpmulhw",{1,1,false,0xE5,false,false}},
        {"vpmulhuw",{1,1,false,0xE4,false,false}},{"vpmulhrsw",{2,1,false,0x0B,false,false}},
        {"vpmuludq",{1,1,true,0xF4,false,false}},{"vpmuldq",{2,1,true,0x28,false,false}},
        {"vpmulld",{2,1,false,0x40,false,false}},{"vpmullq",{2,1,true,0x40,false,true}},
        {"vpmaddwd",{1,1,false,0xF5,false,false}},{"vpmaddubsw",{2,1,false,0x04,false,false}},
        {"vpavgb",{1,1,false,0xE0,false,false}}, {"vpavgw",{1,1,false,0xE3,false,false}},
        {"vpsadbw",{1,1,false,0xF6,false,false}},
        {"vpsignb",{2,1,false,0x08,false,false}},{"vpsignw",{2,1,false,0x09,false,false}},{"vpsignd",{2,1,false,0x0A,false,false}},
        {"vphaddw",{2,1,false,0x01,false,false}},{"vphaddd",{2,1,false,0x02,false,false}},{"vphaddsw",{2,1,false,0x03,false,false}},
        {"vphsubw",{2,1,false,0x05,false,false}},{"vphsubd",{2,1,false,0x06,false,false}},{"vphsubsw",{2,1,false,0x07,false,false}},
        {"vpminub",{1,1,false,0xDA,false,false}},{"vpminuw",{2,1,false,0x3A,false,false}},{"vpminud",{2,1,false,0x3B,false,false}},
        {"vpminsb",{2,1,false,0x38,false,false}},{"vpminsw",{1,1,false,0xEA,false,false}},{"vpminsd",{2,1,false,0x39,false,false}},
        {"vpmaxub",{1,1,false,0xDE,false,false}},{"vpmaxuw",{2,1,false,0x3E,false,false}},{"vpmaxud",{2,1,false,0x3F,false,false}},
        {"vpmaxsb",{2,1,false,0x3C,false,false}},{"vpmaxsw",{1,1,false,0xEE,false,false}},{"vpmaxsd",{2,1,false,0x3D,false,false}},
        {"vpand",{1,1,false,0xDB,false,false}},  {"vpandd",{1,1,false,0xDB,false,true}}, {"vpandq",{1,1,true,0xDB,false,true}},
        {"vpandn",{1,1,false,0xDF,false,false}},
        {"vpor",{1,1,false,0xEB,false,false}},   {"vpord",{1,1,false,0xEB,false,true}},  {"vporq",{1,1,true,0xEB,false,true}},
        {"vpxor",{1,1,false,0xEF,false,false}},  {"vpxord",{1,1,false,0xEF,false,true}}, {"vpxorq",{1,1,true,0xEF,false,true}},
        {"vpcmpeqb",{1,1,false,0x74,false,false}},{"vpcmpeqw",{1,1,false,0x75,false,false}},
        {"vpcmpeqd",{1,1,false,0x76,false,false}},{"vpcmpeqq",{2,1,true,0x29,false,false}},
        {"vpcmpgtb",{1,1,false,0x64,false,false}},{"vpcmpgtw",{1,1,false,0x65,false,false}},
        {"vpcmpgtd",{1,1,false,0x66,false,false}},{"vpcmpgtq",{2,1,true,0x37,false,false}},
        {"vpshufb",{2,1,false,0x00,false,false}},
        {"vpunpcklbw",{1,1,false,0x60,false,false}},{"vpunpcklwd",{1,1,false,0x61,false,false}},
        {"vpunpckldq",{1,1,false,0x62,false,false}},{"vpunpcklqdq",{1,1,true,0x6C,false,false}},
        {"vpunpckhbw",{1,1,false,0x68,false,false}},{"vpunpckhwd",{1,1,false,0x69,false,false}},
        {"vpunpckhdq",{1,1,false,0x6A,false,false}},{"vpunpckhqdq",{1,1,true,0x6D,false,false}},
        {"vpacksswb",{1,1,false,0x63,false,false}},{"vpackssdw",{1,1,false,0x6B,false,false}},
        {"vpackuswb",{1,1,false,0x67,false,false}},{"vpackusdw",{2,1,false,0x2B,false,false}},
        {"vpermps",{2,1,false,0x16,false,false}},{"vpermd",{2,1,false,0x36,false,false}},
        {"vpsllvd",{2,1,false,0x47,false,false}},{"vpsllvq",{2,1,true,0x47,false,false}},
        {"vpsrlvd",{2,1,false,0x45,false,false}},{"vpsrlvq",{2,1,true,0x45,false,false}},
        {"vpsravd",{2,1,false,0x46,false,false}},
        // VAES
        {"vaesenc",{2,1,false,0xDC,false,false}},{"vaesenclast",{2,1,false,0xDD,false,false}},
        {"vaesdec",{2,1,false,0xDE,false,false}},{"vaesdeclast",{2,1,false,0xDF,false,false}},
        // FMA3
        {"vfmadd132ps",{2,1,false,0x98,false,false}},{"vfmadd213ps",{2,1,false,0xA8,false,false}},{"vfmadd231ps",{2,1,false,0xB8,false,false}},
        {"vfmadd132pd",{2,1,true,0x98,false,false}}, {"vfmadd213pd",{2,1,true,0xA8,false,false}}, {"vfmadd231pd",{2,1,true,0xB8,false,false}},
        {"vfmadd132ss",{2,1,false,0x99,true,false}}, {"vfmadd213ss",{2,1,false,0xA9,true,false}}, {"vfmadd231ss",{2,1,false,0xB9,true,false}},
        {"vfmadd132sd",{2,1,true,0x99,true,false}},  {"vfmadd213sd",{2,1,true,0xA9,true,false}},  {"vfmadd231sd",{2,1,true,0xB9,true,false}},
        {"vfmsub132ps",{2,1,false,0x9A,false,false}},{"vfmsub213ps",{2,1,false,0xAA,false,false}},{"vfmsub231ps",{2,1,false,0xBA,false,false}},
        {"vfmsub132pd",{2,1,true,0x9A,false,false}}, {"vfmsub213pd",{2,1,true,0xAA,false,false}}, {"vfmsub231pd",{2,1,true,0xBA,false,false}},
        {"vfmsub132ss",{2,1,false,0x9B,true,false}}, {"vfmsub213ss",{2,1,false,0xAB,true,false}}, {"vfmsub231ss",{2,1,false,0xBB,true,false}},
        {"vfmsub132sd",{2,1,true,0x9B,true,false}},  {"vfmsub213sd",{2,1,true,0xAB,true,false}},  {"vfmsub231sd",{2,1,true,0xBB,true,false}},
        {"vfnmadd132ps",{2,1,false,0x9C,false,false}},{"vfnmadd213ps",{2,1,false,0xAC,false,false}},{"vfnmadd231ps",{2,1,false,0xBC,false,false}},
        {"vfnmadd132pd",{2,1,true,0x9C,false,false}}, {"vfnmadd213pd",{2,1,true,0xAC,false,false}}, {"vfnmadd231pd",{2,1,true,0xBC,false,false}},
        {"vfnmadd132ss",{2,1,false,0x9D,true,false}}, {"vfnmadd213ss",{2,1,false,0xAD,true,false}}, {"vfnmadd231ss",{2,1,false,0xBD,true,false}},
        {"vfnmadd132sd",{2,1,true,0x9D,true,false}},  {"vfnmadd213sd",{2,1,true,0xAD,true,false}},  {"vfnmadd231sd",{2,1,true,0xBD,true,false}},
        {"vfnmsub132ps",{2,1,false,0x9E,false,false}},{"vfnmsub213ps",{2,1,false,0xAE,false,false}},{"vfnmsub231ps",{2,1,false,0xBE,false,false}},
        {"vfnmsub132pd",{2,1,true,0x9E,false,false}}, {"vfnmsub213pd",{2,1,true,0xAE,false,false}}, {"vfnmsub231pd",{2,1,true,0xBE,false,false}},
        {"vfnmsub132ss",{2,1,false,0x9F,true,false}}, {"vfnmsub213ss",{2,1,false,0xAF,true,false}}, {"vfnmsub231ss",{2,1,false,0xBF,true,false}},
        {"vfnmsub132sd",{2,1,true,0x9F,true,false}},  {"vfnmsub213sd",{2,1,true,0xAF,true,false}},  {"vfnmsub231sd",{2,1,true,0xBF,true,false}},
        {"vfmaddsub132ps",{2,1,false,0x96,false,false}},{"vfmaddsub213ps",{2,1,false,0xA6,false,false}},{"vfmaddsub231ps",{2,1,false,0xB6,false,false}},
        {"vfmaddsub132pd",{2,1,true,0x96,false,false}}, {"vfmaddsub213pd",{2,1,true,0xA6,false,false}}, {"vfmaddsub231pd",{2,1,true,0xB6,false,false}},
        {"vfmsubadd132ps",{2,1,false,0x97,false,false}},{"vfmsubadd213ps",{2,1,false,0xA7,false,false}},{"vfmsubadd231ps",{2,1,false,0xB7,false,false}},
        {"vfmsubadd132pd",{2,1,true,0x97,false,false}}, {"vfmsubadd213pd",{2,1,true,0xA7,false,false}}, {"vfmsubadd231pd",{2,1,true,0xB7,false,false}},
        // AVX-512 VNNI / AVX-VNNI (AI/ML matrix dot-product acceleration!)
        {"vpdpbusd",{2,1,false,0x50,false,false}},  {"vpdpbusds",{2,1,false,0x51,false,false}},
        {"vpdpwssd",{2,1,false,0x52,false,false}},  {"vpdpwssds",{2,1,false,0x53,false,false}},
    };
    auto ax3It = avx3Map.find(m);
    if (ax3It != avx3Map.end() && (rops.size() == 3 || rops.size() == 4) &&
        rops[0].kind == OperandKind::Register && rops[1].kind == OperandKind::Register) {
        const auto& info = ax3It->second;
        bool useEvex = info.forceEvex || needsEvexForOperands(rops);
        if (useEvex) {
            bool bBit = false;
            for (const auto& op : rops) {
                if (op.broadcast || op.sae || op.hasRounding) bBit = true;
            }
            emitEvex(sec, info.mm, info.pp, info.w, evexLLFromOperands(rops, info.isScalar),
                     rops[0].reg.code, rops[1].reg.code, rops[2], info.opcode,
                     rops[0].opmask, rops[0].zeroMask, bBit, line);
        } else {
            emitVex3(sec, info.mm, info.pp, info.w && (m.find("132") != std::string::npos || m.find("213") != std::string::npos || m.find("231") != std::string::npos || m == "vpsllvq" || m == "vpsrlvq" || m == "vpmuldq" || m == "vpcmpeqq" || m == "vpcmpgtq"),
                     rops[0].reg.isYmm, rops[0].reg.code, rops[1].reg.code, rops[2], info.opcode, line);
        }
        return;
    }

    // AVX / AVX2 imm8 3-op & 4-op
    if (rops.size() == 3 && rops[0].kind == OperandKind::Register && rops[2].kind == OperandKind::Immediate) {
        uint8_t imm = static_cast<uint8_t>(rops[2].imm & 0xFF);
        bool L = rops[0].reg.isYmm;
        if (m == "vpshufd")    { emitVex3(sec, 1, 1, false, L, rops[0].reg.code, 0, rops[1], 0x70, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpshuflw")   { emitVex3(sec, 1, 3, false, L, rops[0].reg.code, 0, rops[1], 0x70, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpshufhw")   { emitVex3(sec, 1, 2, false, L, rops[0].reg.code, 0, rops[1], 0x70, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpermq")     { emitVex3(sec, 3, 1, true,  true, rops[0].reg.code, 0, rops[1], 0x00, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpermpd")    { emitVex3(sec, 3, 1, true,  true, rops[0].reg.code, 0, rops[1], 0x01, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpermilps")  { emitVex3(sec, 3, 1, false, L, rops[0].reg.code, 0, rops[1], 0x04, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpermilpd")  { emitVex3(sec, 3, 1, false, L, rops[0].reg.code, 0, rops[1], 0x05, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vroundps")   { emitVex3(sec, 3, 1, false, L, rops[0].reg.code, 0, rops[1], 0x08, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vroundpd")   { emitVex3(sec, 3, 1, false, L, rops[0].reg.code, 0, rops[1], 0x09, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vaeskeygenassist") { emitVex3(sec, 3, 1, false, false, rops[0].reg.code, 0, rops[1], 0xDF, line, 1); emitU8(sec.bytes, imm); return; }
        // AVX immediate shifts
        if (m == "vpsllw")  { emitVex3(sec, 1, 1, false, rops[0].reg.isYmm, 6, rops[0].reg.code, rops[1], 0x71, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpsrlw")  { emitVex3(sec, 1, 1, false, rops[0].reg.isYmm, 2, rops[0].reg.code, rops[1], 0x71, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpsraw")  { emitVex3(sec, 1, 1, false, rops[0].reg.isYmm, 4, rops[0].reg.code, rops[1], 0x71, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpslld")  { emitVex3(sec, 1, 1, false, rops[0].reg.isYmm, 6, rops[0].reg.code, rops[1], 0x72, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpsrld")  { emitVex3(sec, 1, 1, false, rops[0].reg.isYmm, 2, rops[0].reg.code, rops[1], 0x72, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpsrad")  { emitVex3(sec, 1, 1, false, rops[0].reg.isYmm, 4, rops[0].reg.code, rops[1], 0x72, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpsllq")  { emitVex3(sec, 1, 1, false, rops[0].reg.isYmm, 6, rops[0].reg.code, rops[1], 0x73, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpsrlq")  { emitVex3(sec, 1, 1, false, rops[0].reg.isYmm, 2, rops[0].reg.code, rops[1], 0x73, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpslldq") { emitVex3(sec, 1, 1, false, rops[0].reg.isYmm, 7, rops[0].reg.code, rops[1], 0x73, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpsrldq") { emitVex3(sec, 1, 1, false, rops[0].reg.isYmm, 3, rops[0].reg.code, rops[1], 0x73, line, 1); emitU8(sec.bytes, imm); return; }
    }
    if (m == "vcvtps2ph" && rops.size() == 3 && rops[1].kind == OperandKind::Register && rops[2].kind == OperandKind::Immediate) {
        emitVex3(sec, 3, 1, false, rops[1].reg.isYmm, rops[1].reg.code, 0, rops[0], 0x1D, line, 1);
        emitU8(sec.bytes, static_cast<uint8_t>(rops[2].imm & 0xFF));
        return;
    }
    if (rops.size() == 4 && rops[0].kind == OperandKind::Register && rops[1].kind == OperandKind::Register && rops[3].kind == OperandKind::Immediate) {
        uint8_t imm = static_cast<uint8_t>(rops[3].imm & 0xFF);
        bool L = rops[0].reg.isYmm;
        if (m == "vperm2f128")   { emitVex3(sec, 3, 1, false, true, rops[0].reg.code, rops[1].reg.code, rops[2], 0x06, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vperm2i128")   { emitVex3(sec, 3, 1, false, true, rops[0].reg.code, rops[1].reg.code, rops[2], 0x46, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vinsertf128")  { emitVex3(sec, 3, 1, false, true, rops[0].reg.code, rops[1].reg.code, rops[2], 0x18, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vinserti128")  { emitVex3(sec, 3, 1, false, true, rops[0].reg.code, rops[1].reg.code, rops[2], 0x38, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vshufps")      { emitVex3(sec, 1, 0, false, L, rops[0].reg.code, rops[1].reg.code, rops[2], 0xC6, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vshufpd")      { emitVex3(sec, 1, 1, false, L, rops[0].reg.code, rops[1].reg.code, rops[2], 0xC6, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vcmpps")       { emitVex3(sec, 1, 0, false, L, rops[0].reg.code, rops[1].reg.code, rops[2], 0xC2, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vcmppd")       { emitVex3(sec, 1, 1, false, L, rops[0].reg.code, rops[1].reg.code, rops[2], 0xC2, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vcmpss")       { emitVex3(sec, 1, 2, false, false, rops[0].reg.code, rops[1].reg.code, rops[2], 0xC2, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vcmpsd")       { emitVex3(sec, 1, 3, false, false, rops[0].reg.code, rops[1].reg.code, rops[2], 0xC2, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vblendps")     { emitVex3(sec, 3, 1, false, L, rops[0].reg.code, rops[1].reg.code, rops[2], 0x0C, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vblendpd")     { emitVex3(sec, 3, 1, false, L, rops[0].reg.code, rops[1].reg.code, rops[2], 0x0D, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpblendw")     { emitVex3(sec, 3, 1, false, L, rops[0].reg.code, rops[1].reg.code, rops[2], 0x0E, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpblendd")     { emitVex3(sec, 3, 1, false, L, rops[0].reg.code, rops[1].reg.code, rops[2], 0x02, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpalignr")     { emitVex3(sec, 3, 1, false, L, rops[0].reg.code, rops[1].reg.code, rops[2], 0x0F, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vdpps")        { emitVex3(sec, 3, 1, false, L, rops[0].reg.code, rops[1].reg.code, rops[2], 0x40, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vdppd")        { emitVex3(sec, 3, 1, false, false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x41, line, 1); emitU8(sec.bytes, imm); return; }
        if (m == "vpclmulqdq")   { emitVex3(sec, 3, 1, false, false, rops[0].reg.code, rops[1].reg.code, rops[2], 0x44, line, 1); emitU8(sec.bytes, imm); return; }
    }
    if ((m == "vextractf128" || m == "vextracti128") && rops.size() == 3 && rops[1].kind == OperandKind::Register && rops[2].kind == OperandKind::Immediate) {
        emitVex3(sec, 3, 1, false, true, rops[1].reg.code, 0, rops[0], (m == "vextractf128") ? 0x19 : 0x39, line, 1);
        emitU8(sec.bytes, static_cast<uint8_t>(rops[2].imm & 0xFF));
        return;
    }

    // Intelligent error classification: unknown mnemonic vs wrong operand signature
    const auto& allM = supportedMnemonics();
    bool known = (std::find(allM.begin(), allM.end(), m) != allM.end());
    if (!known) {
        std::string close = DiagnosticEngine::findClosest(m, allM, 2);
        std::string hint = close.empty() ? "Desteklenen komutlar icin 'zasm --list-instructions' veya ZASM.txt dosyasina bakin."
                                         : "Bunu mu demek istediniz: '" + close + "'?";
        addError("E4001", line, col, mlen, "Bilinmeyen komut: '" + m + "'", hint);
    } else {
        std::string opDesc;
        for (size_t i = 0; i < rops.size(); ++i) {
            if (i > 0) opDesc += ", ";
            if (rops[i].kind == OperandKind::Register) opDesc += rops[i].reg.name;
            else if (rops[i].kind == OperandKind::Immediate) opDesc += "imm";
            else if (rops[i].kind == OperandKind::Memory) opDesc += "mem";
            else if (rops[i].kind == OperandKind::Label) opDesc += "label";
            else opDesc += "?";
        }
        addError("E4002", line, col, mlen,
                 "'" + m + "' komutu icin gecersiz islenen kombinasyonu (" + std::to_string(rops.size()) + " islenen: " + opDesc + ").",
                 "Yazmac boyutlarini ve islenen sirasini kontrol edin (ZASM.txt icindeki sozdizimine bakin).");
    }
}

void Encoder::processStatement(const Statement& stmt) {
    currentFile_ = stmt.file.empty() ? filePath_ : stmt.file;
    switch (stmt.kind) {
        case StatementKind::DirectiveSection:
            currentSection_ = stmt.sectionName;
            getOrCreateSection(currentSection_);
            break;
        case StatementKind::DirectiveBits:
            mode_ = static_cast<CpuMode>(static_cast<int>(stmt.value));
            break;
        case StatementKind::DirectiveOrg:
        case StatementKind::DirectiveAbsolute: {
            if (flatBin_) {
                SectionData& sec = getOrCreateSection(currentSection_);
                int64_t target = stmt.value;
                if (stmt.hasEquTokens) {
                    if (!evalTokens(stmt.equTokens, stmt.line, sec, target)) break;
                }
                if (target > 0 && target <= 0x10000000) {
                    if (sec.bytes.size() + sec.bssTail < static_cast<size_t>(target)) {
                        sec.bssTail = static_cast<uint32_t>(target - sec.bytes.size());
                    }
                }
            }
            break;
        }
        case StatementKind::DirectiveGlobal:
            for (const auto& n : stmt.names) {
                Symbol& sym = getOrCreateSymbol(n);
                sym.isGlobal = true;
                if (result_.entryPoint.empty() && (n == "_start" || n == "main")) result_.entryPoint = n;
            }
            break;
        case StatementKind::DirectiveExtern:
            for (const auto& n : stmt.names) {
                Symbol& sym = getOrCreateSymbol(n);
                sym.isExtern = true;
            }
            break;
        case StatementKind::DirectiveImport:
            for (const auto& fn : stmt.names) {
                Symbol& sym = getOrCreateSymbol(fn);
                sym.isExtern = true;
                sym.importDll = stmt.name;
            }
            break;
        case StatementKind::DirectiveEqu: {
            SectionData& sec = getOrCreateSection(currentSection_);
            Symbol& sym = getOrCreateSymbol(stmt.name);
            sym.isAbsolute = true;
            if (stmt.hasEquTokens || stmt.hasEquExpr) {
                int64_t val = 0;
                if (evalEquExpr(stmt, sec, val)) {
                    sym.offset = static_cast<uint64_t>(val);
                    sym.defined = true;
                }
            } else {
                sym.offset = static_cast<uint64_t>(stmt.value);
                sym.defined = true;
            }
            break;
        }
        case StatementKind::DirectiveTimes:
            if (stmt.value > 1000000) {
                addError("E4002", stmt.line, stmt.column, stmt.length,
                         "times tekrar sayisi cok buyuk (maksimum 1000000): " + std::to_string(stmt.value));
                break;
            }
            for (int64_t i = 0; i < stmt.value; ++i) {
                for (const auto& inner : stmt.innerStatements) processStatement(inner);
            }
            break;
        case StatementKind::Label: {
            SectionData& sec = getOrCreateSection(currentSection_);
            std::string fullName = stmt.name;
            if (!stmt.name.empty() && stmt.name[0] == '.') fullName = lastGlobalLabel_ + stmt.name;
            else lastGlobalLabel_ = stmt.name;
            if (pass_ == 1) {
                Symbol& sym = getOrCreateSymbol(fullName);
                if (sym.defined && !sym.isExtern && pass_ == 2) {
                    result_.errors.push_back("Satir " + std::to_string(stmt.line) + ": Tekrar tanimlanan etiket: " + fullName);
                    Diagnostic d;
                    d.severity = DiagSeverity::Error;
                    d.code = "E4004";
                    d.phase = "encoder";
                    d.file = filePath_;
                    d.line = stmt.line;
                    d.column = stmt.column;
                    d.length = stmt.length;
                    d.message = "Tekrar tanimlanan etiket: '" + fullName + "'";
                    d.suggestion = "Etiket adini degistirin veya yerel etiket (.alt_etiket) kullanin.";
                    result_.diagnostics.push_back(std::move(d));
                }
                sym.sectionName = currentSection_;
                sym.offset = logicalSize(sec);
                sym.defined = true;
            }
            break;
        }
        case StatementKind::DirectiveData:
            emitData(stmt, getOrCreateSection(currentSection_));
            break;
        case StatementKind::DirectiveReserve:
            emitReserve(stmt, getOrCreateSection(currentSection_));
            break;
        case StatementKind::DirectiveAlign:
            emitAlign(stmt, getOrCreateSection(currentSection_));
            break;
        case StatementKind::Instruction:
            emitInstruction(stmt, getOrCreateSection(currentSection_));
            break;
    }
}

void Encoder::runPass(const std::vector<Statement>& statements, int pass) {
    pass_ = pass;
    currentSection_ = ".text";
    lastGlobalLabel_.clear();
    mode_ = CpuMode::Bits64;
    getOrCreateSection(".text");
    if (pass == 2) {
        for (auto& s : result_.sections) {
            s.bytes.clear();
            s.bssSize = 0;
            s.bssTail = 0;
            s.relocs.clear();
        }
        result_.errors.clear();
        result_.diagnostics.clear();
        result_.listing.clear();
    }
    for (const auto& stmt : statements) {
        size_t beforeSize = 0;
        size_t beforeTail = 0;
        size_t beforeBss = 0;
        if (pass == 2) {
            if (auto* s = result_.findSection(currentSection_)) {
                beforeSize = s->bytes.size();
                beforeTail = s->bssTail;
                beforeBss = s->bssSize;
            }
        }
        processStatement(stmt);
        if (pass == 2) {
            if (auto* s = result_.findSection(currentSection_)) {
                size_t startOff = beforeSize + beforeTail + (flatBin_ ? 0 : beforeBss);
                size_t endOff = logicalSize(*s);
                if (endOff > startOff) {
                    ListingEntry le;
                    le.file = stmt.file.empty() ? filePath_ : stmt.file;
                    le.section = currentSection_;
                    le.line = stmt.line;
                    le.offset = startOff;
                    for (size_t k = beforeSize; k < s->bytes.size(); ++k) le.bytes.push_back(s->bytes[k]);
                    for (size_t k = le.bytes.size(); k < endOff - startOff; ++k) le.bytes.push_back(0);
                    result_.listing.push_back(std::move(le));
                }
            }
        }
    }
}

AssembleResult Encoder::assemble(const std::vector<Statement>& statements) {
    result_ = AssembleResult{};
    // Sembol ofsetleri sabitlenene (yakinsayana) kadar Pass 1'i tekrarla
    constexpr int kMaxRelaxPasses = 16;
    for (int iter = 0; iter < kMaxRelaxPasses; ++iter) {
        std::vector<std::pair<std::string, uint64_t>> prevOffsets;
        prevOffsets.reserve(result_.symbols.size());
        for (const auto& sym : result_.symbols) {
            prevOffsets.emplace_back(sym.name, sym.offset);
        }
        for (auto& s : result_.sections) {
            s.bytes.clear();
            s.bssSize = 0;
            s.bssTail = 0;
            s.relocs.clear();
        }
        result_.errors.clear();
        result_.diagnostics.clear();
        result_.listing.clear();

        runPass(statements, 1);

        if (iter > 0 && prevOffsets.size() == result_.symbols.size()) {
            bool converged = true;
            for (size_t i = 0; i < prevOffsets.size(); ++i) {
                if (prevOffsets[i].first != result_.symbols[i].name ||
                    prevOffsets[i].second != result_.symbols[i].offset) {
                    converged = false;
                    break;
                }
            }
            if (converged) break;
        }
    }
    runPass(statements, 2);
    result_.success = result_.errors.empty();
    return result_;
}

} // namespace zasm
