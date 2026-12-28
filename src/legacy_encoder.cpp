#include "encoder.h"
#include <algorithm>
#include <unordered_map>

namespace zasm {

// ---------- Legacy (16/32-bit) helpers ----------

static bool isWordReg(const RegisterInfo& r) { return r.size == RegSize::Word; }
static bool isDwordReg(const RegisterInfo& r) { return r.size == RegSize::Dword; }
static bool isGpr(const RegisterInfo& r) {
    return r.size == RegSize::Byte || r.size == RegSize::Word || r.size == RegSize::Dword ||
           r.size == RegSize::Qword;
}

static bool memUsesAddr16(const Operand& op, CpuMode mode) {
    if (op.kind != OperandKind::Memory) return mode == CpuMode::Bits16;
    if (op.mem.hasBase && isWordReg(op.mem.base)) return true;
    if (op.mem.hasIndex && isWordReg(op.mem.index)) return true;
    if (op.mem.hasBase && isDwordReg(op.mem.base)) return false;
    if (op.mem.hasIndex && isDwordReg(op.mem.index)) return false;
    return mode == CpuMode::Bits16;
}

static int defaultOpSize(CpuMode mode) { return mode == CpuMode::Bits16 ? 2 : 4; }

static int sizeFromOverride(RegSize sz) {
    switch (sz) {
        case RegSize::Byte: return 1;
        case RegSize::Word: return 2;
        case RegSize::Dword: return 4;
        default: return 0;
    }
}

static int inferOpSize(const std::vector<Operand>& ops, CpuMode mode) {
    for (const auto& op : ops) {
        if (op.kind == OperandKind::Register && isGpr(op.reg)) {
            if (op.reg.size == RegSize::Byte) return 1;
            if (op.reg.size == RegSize::Word) return 2;
            if (op.reg.size == RegSize::Dword) return 4;
        }
    }
    for (const auto& op : ops) {
        int s = sizeFromOverride(op.sizeOverride);
        if (s) return s;
    }
    return defaultOpSize(mode);
}

void Encoder::emitLegacyPrefixes(SectionData& sec, const Operand& rmOp, int opSize,
                                 bool addr16, uint8_t segOverride) {
    uint8_t seg = segOverride;
    if (rmOp.kind == OperandKind::Memory && rmOp.mem.segPrefix != 0) seg = rmOp.mem.segPrefix;
    if (seg != 0) emitU8(sec.bytes, seg);
    bool needAddr67 = (mode_ == CpuMode::Bits16) ? !addr16 : (mode_ == CpuMode::Bits32 && addr16);
    if (needAddr67) emitU8(sec.bytes, 0x67);
    bool needOp66 = (mode_ == CpuMode::Bits16 && opSize == 4) ||
                    (mode_ == CpuMode::Bits32 && opSize == 2);
    if (needOp66) emitU8(sec.bytes, 0x66);
}

bool Encoder::legacyResolveImmediate(const Operand& op, int line, const SectionData& sec, int64_t& out) {
    if (op.kind == OperandKind::Immediate) {
        int64_t v = op.imm;
        if (op.hasExpr) {
            if (!evalTokens(op.exprTokens, line, sec, v)) return false;
        }
        out = v;
        return true;
    }
    if (op.kind == OperandKind::Label) {
        int64_t val = 0;
        if (resolveConstant(op.label, val)) {
            int64_t add = op.labelOffset;
            if (op.hasExpr) {
                if (!evalTokens(op.exprTokens, line, sec, add)) return false;
            }
            out = val + add;
            return true;
        }
        std::string full = resolveLocalLabel(op.label);
        const Symbol* sym = result_.findSymbol(full);
        if (sym && sym->defined && !sym->isExtern) {
            int64_t add = op.labelOffset;
            if (op.hasExpr) {
                if (!evalTokens(op.exprTokens, line, sec, add)) return false;
            }
            out = static_cast<int64_t>(sym->offset) + add;
            return true;
        }
        addError("E4003", line, op.column, op.length,
                 "Tanimsiz sabit/etiket: '" + full + "'");
        if (pass_ == 1) { out = 0; return true; }
        return false;
    }
    addError("E4002", line, op.column, op.length, "Sabit sayi bekleniyordu.");
    if (pass_ == 1) { out = 0; return true; }
    return false;
}

void Encoder::emitLegacyMemTail(SectionData& sec, uint8_t regField, const Operand& rmOp,
                                int line, int trailingImmBytes) {
    (void)trailingImmBytes;
    materialize(sec);
    const MemoryOperand& mem = rmOp.mem;
    bool ok = true;
    int64_t disp = resolveMemDisp(rmOp, line, sec, ok);
    if (!ok) disp = 0;

    if (memUsesAddr16(rmOp, mode_)) {
        int rm = -1;
        auto regCode = [](const RegisterInfo& r) -> int { return r.code; };
        bool hasB = mem.hasBase, hasI = mem.hasIndex;
        int b = hasB ? regCode(mem.base) : -1;
        int i = hasI ? regCode(mem.index) : -1;
        auto is16 = [](const RegisterInfo& r) { return r.size == RegSize::Word; };
        if (hasB && !is16(mem.base)) { addError("E4002", line, rmOp.column, rmOp.length, "16-bit adreslemede 16-bit yazmac bekleniyordu."); return; }
        if (hasI && !is16(mem.index)) { addError("E4002", line, rmOp.column, rmOp.length, "16-bit adreslemede 16-bit indeks yazmaci bekleniyordu."); return; }
        if (!hasB && !hasI) rm = 6;
        else if (hasB && !hasI) {
            if (b == 3) rm = 7;       // bx
            else if (b == 5) rm = 6;  // bp
            else if (b == 6) rm = 4;  // si
            else if (b == 7) rm = 5;  // di
        } else if (hasI && !hasB) {
            if (i == 6) rm = 4;       // si
            else if (i == 7) rm = 5;  // di
        } else {
            // base + index pair
            if (b == 3 && i == 6) rm = 0;       // bx+si
            else if (b == 3 && i == 7) rm = 1;  // bx+di
            else if (b == 5 && i == 6) rm = 2;  // bp+si
            else if (b == 5 && i == 7) rm = 3;  // bp+di
            else if (b == 6 && i == 3) rm = 0;
            else if (b == 7 && i == 3) rm = 1;
            else if (b == 6 && i == 5) rm = 2;
            else if (b == 7 && i == 5) rm = 3;
        }
        if (rm < 0) {
            addError("E4003", line, rmOp.column, rmOp.length, "Desteklenmeyen 16-bit bellek adreslemesi.");
            return;
        }
        uint8_t mod = 0;
        if (!hasB && !hasI) {
            mod = 0;
        } else if (rm == 6) {
            // [bp] icin mod=0, rm=6 [disp16] anlamina gelir; disp=0 olsa da [bp+0] (mod=1) kullan
            if (fitsImm8(disp)) mod = 1;
            else mod = 2;
        } else if (disp == 0) mod = 0;
        else if (fitsImm8(disp)) mod = 1;
        else mod = 2;
        emitU8(sec.bytes, makeModRM(mod, regField & 7, static_cast<uint8_t>(rm)));
        if (mod == 1) emitU8(sec.bytes, static_cast<uint8_t>(disp & 0xFF));
        else if (mod == 2 || (!hasB && !hasI && rm == 6)) emitU16(sec.bytes, static_cast<uint16_t>(disp));
        return;
    }

    // 32-bit addressing
    if (mem.hasIndex && (mem.index.code & 7) == 4 && mem.index.code < 8) {
        addError("E4002", line, rmOp.column, rmOp.length,
                 "esp indeks yazmaci olarak kullanilamaz.");
        return;
    }
    if (!mem.hasBase && !mem.hasIndex) {
        emitU8(sec.bytes, makeModRM(0, regField & 7, 5));
        emitU32(sec.bytes, static_cast<uint32_t>(disp));
        return;
    }
    bool needSIB = mem.hasIndex || (mem.hasBase && (mem.base.code & 7) == 4);
    bool baseIsBp = mem.hasBase && ((mem.base.code & 7) == 5);
    uint8_t mod = 0;
    if (disp == 0 && !baseIsBp) mod = 0;
    else if (fitsImm8(disp)) mod = 1;
    else mod = 2;
    if (needSIB) {
        uint8_t baseCode = mem.hasBase ? static_cast<uint8_t>(mem.base.code & 7) : 5;
        uint8_t idxCode = mem.hasIndex ? static_cast<uint8_t>(mem.index.code & 7) : 4;
        emitU8(sec.bytes, makeModRM(mod, regField & 7, 4));
        emitU8(sec.bytes, makeSIB(static_cast<uint8_t>(mem.scale), idxCode, baseCode));
    } else {
        emitU8(sec.bytes, makeModRM(mod, regField & 7, static_cast<uint8_t>(mem.base.code & 7)));
    }
    if (!mem.hasBase || mod == 2) emitU32(sec.bytes, static_cast<uint32_t>(disp));
    else if (mod == 1) emitU8(sec.bytes, static_cast<uint8_t>(disp & 0xFF));
}

static uint8_t segPushOpcode(const RegisterInfo& r) {
    switch (r.code) {
        case 0: return 0x06; // es
        case 1: return 0x0E; // cs
        case 2: return 0x16; // ss
        case 3: return 0x1E; // ds
        case 4: return 0x00; // fs -> 0x64 0x00
        default: return 0x00; // gs -> 0x65 0x00
    }
}
static uint8_t segPopOpcode(const RegisterInfo& r) {
    switch (r.code) {
        case 0: return 0x07;
        case 1: return 0x0F;
        case 2: return 0x17;
        case 3: return 0x1F;
        case 4: return 0x01;
        default: return 0x01;
    }
}

// ---------- Branches ----------

void Encoder::emitLegacyBranch(const Statement& stmt, SectionData& sec, const std::vector<Operand>& rops) {
    const std::string& m = stmt.name;
    materialize(sec);
    int line = stmt.line;

    const std::unordered_map<std::string, uint8_t> ccMap = {
        {"o",0},{"no",1},{"b",2},{"nae",2},{"c",2},{"nb",3},{"ae",3},{"nc",3},
        {"z",4},{"e",4},{"nz",5},{"ne",5},{"be",6},{"na",6},{"nbe",7},{"a",7},
        {"s",8},{"ns",9},{"p",0xA},{"pe",0xA},{"np",0xB},{"po",0xB},
        {"l",0xC},{"nge",0xC},{"nl",0xD},{"ge",0xD},{"le",0xE},{"ng",0xE},
        {"nle",0xF},{"g",0xF}
    };

    bool isCC = (m.size() >= 2 && m[0] == 'j' && ccMap.count(m.substr(1)) > 0);

    // RET / RETN / RETF
    if (m == "ret" || m == "retn" || m == "retf") {
        if (rops.empty()) {
            emitU8(sec.bytes, (m == "retf") ? 0xCB : 0xC3);
            return;
        }
        if (rops.size() == 1) {
            int64_t imm = 0;
            if (!legacyResolveImmediate(rops[0], line, sec, imm)) return;
            emitU8(sec.bytes, (m == "retf") ? 0xCA : 0xC2);
            emitU16(sec.bytes, static_cast<uint16_t>(imm));
            return;
        }
    }

    // IRET / IRETD / IRETW
    if (m == "iret" || m == "iretd" || m == "iretw") {
        if (m == "iretw" && mode_ == CpuMode::Bits32) emitU8(sec.bytes, 0x66);
        emitU8(sec.bytes, 0xCF);
        return;
    }

    // LOOP / LOOPE / LOOPNE
    if ((m == "loop" || m == "loope" || m == "loopz" || m == "loopne" || m == "loopnz") &&
        rops.size() == 1 && rops[0].kind == OperandKind::Label) {
        uint8_t op = (m == "loope" || m == "loopz") ? 0xE1 : ((m == "loopne" || m == "loopnz") ? 0xE0 : 0xE2);
        emitU8(sec.bytes, op);
        uint32_t patchOff = static_cast<uint32_t>(sec.bytes.size());
        if (pass_ == 2) {
            std::string full = resolveLocalLabel(rops[0].label);
            const Symbol* sym = result_.findSymbol(full);
            if (!sym || !sym->defined) {
                addError("E4003", line, rops[0].column, rops[0].length, "Tanimsiz etiket: '" + full + "'");
                emitU8(sec.bytes, 0);
                return;
            }
            int64_t add = rops[0].labelOffset;
            if (rops[0].hasExpr && !evalTokens(rops[0].exprTokens, line, sec, add)) return;
            int64_t diff = static_cast<int64_t>(sym->offset) + add - static_cast<int64_t>(patchOff + 1);
            (void)diff; // TEMP: range check disabled for byte-diff debugging
            emitU8(sec.bytes, static_cast<uint8_t>(diff));
        } else emitU8(sec.bytes, 0);
        return;
    }

    // JCXZ / JECXZ / JRCXZ
    if ((m == "jcxz" || m == "jecxz" || m == "jrcxz") && rops.size() == 1 && rops[0].kind == OperandKind::Label) {
        bool want16 = (m == "jcxz");
        if ((mode_ == CpuMode::Bits16 && !want16) || (mode_ == CpuMode::Bits32 && want16))
            emitU8(sec.bytes, 0x67);
        emitU8(sec.bytes, 0xE3);
        uint32_t patchOff = static_cast<uint32_t>(sec.bytes.size());
        if (pass_ == 2) {
            std::string full = resolveLocalLabel(rops[0].label);
            const Symbol* sym = result_.findSymbol(full);
            if (!sym || !sym->defined) {
                addError("E4003", line, rops[0].column, rops[0].length, "Tanimsiz etiket: '" + full + "'");
                emitU8(sec.bytes, 0);
                return;
            }
            int64_t diff = static_cast<int64_t>(sym->offset) - static_cast<int64_t>(patchOff + 1);
            (void)diff; // TEMP: range check disabled for byte-diff debugging
            emitU8(sec.bytes, static_cast<uint8_t>(diff));
        } else emitU8(sec.bytes, 0);
        return;
    }

    if ((m == "jmp" || m == "call" || isCC) && rops.size() == 1) {
        const Operand& op = rops[0];
        // Far jump/call: jmp KCODE:label or jmp far ...
        if (op.isFar || op.jumpHint == JumpHint::Far || stmt.name == "ljmp" || stmt.name == "lcall") {
            if (m == "jmp" || stmt.name == "ljmp") emitU8(sec.bytes, 0xEA);
            else emitU8(sec.bytes, 0x9A);
            int offWidth = (mode_ == CpuMode::Bits16) ? 2 : 4;
            int64_t offVal = 0;
            bool ok = (op.kind == OperandKind::Label)
                      ? legacyResolveImmediate(op, line, sec, offVal)
                      : legacyResolveImmediate(op, line, sec, offVal);
            if (!ok) { emitImm(sec.bytes, 0, offWidth + 2); return; }
            emitImm(sec.bytes, offVal, offWidth);
            int64_t segVal = 0;
            if (op.farSegIsLabel) {
                segVal = 0;
                const Symbol* s = result_.findSymbol(op.farSegLabel);
                if (s && s->defined) segVal = static_cast<int64_t>(s->offset);
                else {
                    int64_t cv = 0;
                    if (resolveConstant(op.farSegLabel, cv)) segVal = cv;
                    else addError("E4003", line, op.column, op.length, "Tanimsiz segment: '" + op.farSegLabel + "'");
                }
            } else segVal = op.farSegImm;
            emitU16(sec.bytes, static_cast<uint16_t>(segVal));
            return;
        }

        if (op.kind == OperandKind::Immediate) {
            int64_t instrStart = static_cast<int64_t>(sec.bytes.size());
            int64_t target = 0;
            bool hasTarget = legacyResolveImmediate(op, line, sec, target);
            bool isShort = (op.jumpHint == JumpHint::Short);
            if (!isShort && op.jumpHint != JumpHint::Near && (m == "jmp" || isCC) && hasTarget) {
                int64_t shortDiff = target - (instrStart + 2);
                if (fitsImm8(shortDiff)) isShort = true;
            }
            if (isCC) {
                if (isShort) emitU8(sec.bytes, static_cast<uint8_t>(0x70 + ccMap.at(m.substr(1))));
                else { emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, static_cast<uint8_t>(0x80 + ccMap.at(m.substr(1)))); }
            } else if (m == "jmp") emitU8(sec.bytes, isShort ? 0xEB : 0xE9);
            else emitU8(sec.bytes, 0xE8);
            int dispWidth = isShort ? 1 : ((mode_ == CpuMode::Bits16) ? 2 : 4);
            uint32_t patchOff = static_cast<uint32_t>(sec.bytes.size());
            if (pass_ == 2 && hasTarget) {
                int64_t diff = target - static_cast<int64_t>(patchOff + dispWidth);
                emitImm(sec.bytes, diff, dispWidth);
            } else emitImm(sec.bytes, 0, dispWidth);
            return;
        }

        if (op.kind == OperandKind::Label) {
            bool isShort = (op.jumpHint == JumpHint::Short);
            bool isNear = false;
            if (isCC) {
                if (isShort) emitU8(sec.bytes, static_cast<uint8_t>(0x70 + ccMap.at(m.substr(1))));
                else {
                    emitU8(sec.bytes, 0x0F);
                    emitU8(sec.bytes, static_cast<uint8_t>(0x80 + ccMap.at(m.substr(1))));
                }
            } else if (m == "jmp") {
                emitU8(sec.bytes, isShort ? 0xEB : 0xE9);
            } else emitU8(sec.bytes, 0xE8);

            int dispWidth = (isShort || isNear) ? 1 : ((mode_ == CpuMode::Bits16) ? 2 : 4);
            uint32_t patchOff = static_cast<uint32_t>(sec.bytes.size());
            if (pass_ == 2) {
                std::string full = resolveLocalLabel(op.label);
                const Symbol* sym = result_.findSymbol(full);
                if (!sym || !sym->defined) {
                    addError("E4003", line, op.column, op.length, "Tanimsiz etiket: '" + full + "'");
                    emitImm(sec.bytes, 0, dispWidth);
                    return;
                }
                int64_t add = op.labelOffset;
                if (op.hasExpr && !evalTokens(op.exprTokens, line, sec, add)) return;
                int64_t diff = static_cast<int64_t>(sym->offset) + add - static_cast<int64_t>(patchOff + dispWidth);
                (void)diff; // TEMP: range check disabled
                emitImm(sec.bytes, diff, dispWidth);
            } else emitImm(sec.bytes, 0, dispWidth);
            return;
        }

        if ((m == "jmp" || m == "call") && (op.kind == OperandKind::Register || op.kind == OperandKind::Memory)) {
            bool addr16 = (op.kind == OperandKind::Register) ? isWordReg(op.reg) : memUsesAddr16(op, mode_);
            emitLegacyPrefixes(sec, op, defaultOpSize(mode_), addr16);
            emitU8(sec.bytes, 0xFF);
            if (op.kind == OperandKind::Register) {
                emitU8(sec.bytes, makeModRM(3, (m == "jmp") ? 4 : 2, op.reg.code & 7));
            } else {
                emitLegacyMemTail(sec, (m == "jmp") ? 4 : 2, op, line);
            }
            return;
        }
    }
    addError("E4002", line, stmt.column, stmt.length, "Desteklenmeyen dal komutu: '" + m + "'");
}

// ---------- ALU / TEST ----------

void Encoder::emitLegacyAlu(const Statement& stmt, SectionData& sec, const std::vector<Operand>& rops) {
    materialize(sec);
    int line = stmt.line;
    static const std::unordered_map<std::string, int> aluOp = {
        {"add",0},{"or",1},{"adc",2},{"sbb",3},{"and",4},{"sub",5},{"xor",6},{"cmp",7}
    };
    auto it = aluOp.find(stmt.name);
    if (it == aluOp.end() || rops.size() != 2) {
        addError("E4002", line, stmt.column, stmt.length, "Desteklenmeyen ALU komutu: '" + stmt.name + "'");
        return;
    }
    int op = it->second;
    const Operand& dst = rops[0];
    const Operand& src = rops[1];
    int sz = inferOpSize(rops, mode_);
    bool isByte = (sz == 1);
    const Operand& memRef = (dst.kind == OperandKind::Memory) ? dst : ((src.kind == OperandKind::Memory) ? src : dst);
    emitLegacyPrefixes(sec, memRef, sz, memUsesAddr16(memRef, mode_));

    auto emitModRMReg = [&](uint8_t regField, const Operand& rm) {
        if (rm.kind == OperandKind::Register)
            emitU8(sec.bytes, makeModRM(3, regField & 7, rm.reg.code & 7));
        else emitLegacyMemTail(sec, regField, rm, line);
    };

    if (src.kind == OperandKind::Register || src.kind == OperandKind::Memory) {
        if (dst.kind == OperandKind::Register && src.kind == OperandKind::Register) {
            emitU8(sec.bytes, static_cast<uint8_t>((isByte ? 0x00 : 0x01) + op * 8));
            emitU8(sec.bytes, makeModRM(3, src.reg.code & 7, dst.reg.code & 7));
        } else if (dst.kind == OperandKind::Register && src.kind == OperandKind::Memory) {
            emitU8(sec.bytes, static_cast<uint8_t>((isByte ? 0x02 : 0x03) + op * 8));
            emitModRMReg(dst.reg.code, src);
        } else if (dst.kind == OperandKind::Memory && src.kind == OperandKind::Register) {
            emitU8(sec.bytes, static_cast<uint8_t>((isByte ? 0x00 : 0x01) + op * 8));
            emitModRMReg(src.reg.code, dst);
        } else {
            addError("E4002", line, stmt.column, stmt.length, "Gecersiz ALU islenenleri.");
        }
        return;
    }

    int64_t imm = 0;
    if (!legacyResolveImmediate(src, line, sec, imm)) return;
    // NASM accumulator short forms
    if (dst.kind == OperandKind::Register && (dst.reg.code & 7) == 0) {
        if (!isByte && fitsImm8(imm)) {
            emitU8(sec.bytes, 0x83);
            emitU8(sec.bytes, makeModRM(3, static_cast<uint8_t>(op), 0));
            emitU8(sec.bytes, static_cast<uint8_t>(imm));
        } else {
            emitU8(sec.bytes, static_cast<uint8_t>((isByte ? 0x04 : 0x05) + op * 8));
            emitImm(sec.bytes, imm, sz);
        }
        return;
    }
    if (dst.kind == OperandKind::Register || dst.kind == OperandKind::Memory) {
        bool useImm8 = fitsImm8(imm) && !isByte;
        if (useImm8) {
            emitU8(sec.bytes, 0x83);
            emitModRMReg(static_cast<uint8_t>(op), dst);
            emitU8(sec.bytes, static_cast<uint8_t>(imm));
        } else {
            emitU8(sec.bytes, isByte ? 0x80 : 0x81);
            emitModRMReg(static_cast<uint8_t>(op), dst);
            emitImm(sec.bytes, imm, sz);
        }
        return;
    }
    addError("E4002", line, stmt.column, stmt.length, "Gecersiz ALU islenenleri.");
}

// ---------- General legacy instruction encoder ----------

void Encoder::emitInstructionLegacy(const Statement& stmt, SectionData& sec) {
    materialize(sec);
    const std::string m = stmt.name;
    const auto& ops = stmt.operands;
    int line = stmt.line;
    int col = stmt.column;
    int mlen = stmt.length > 0 ? stmt.length : static_cast<int>(m.size());

    // Instruction prefixes (rep / lock / ...)
    if (!stmt.prefix.empty()) {
        if (stmt.prefix == "rep" || stmt.prefix == "repe" || stmt.prefix == "repz") emitU8(sec.bytes, 0xF3);
        else if (stmt.prefix == "repne" || stmt.prefix == "repnz") emitU8(sec.bytes, 0xF2);
        else if (stmt.prefix == "lock") emitU8(sec.bytes, 0xF0);
    }

    // Resolve equ constants and deferred expressions
    std::vector<Operand> rops = ops;
    for (auto& op : rops) {
        if (op.kind == OperandKind::Label && !op.hasExpr) {
            int64_t val = 0;
            if (resolveConstant(op.label, val)) {
                op.imm = val + op.labelOffset;
                op.kind = OperandKind::Immediate;
            }
        }
    }

    // Branches (handled separately)
    if (m == "ret" || m == "retn" || m == "retf" || m == "iret" || m == "iretd" || m == "iretw" ||
        m == "jmp" || m == "call" || m == "ljmp" || m == "lcall" || m == "loop" || m == "loope" ||
        m == "loopz" || m == "loopne" || m == "loopnz" || m == "jcxz" || m == "jecxz" || m == "jrcxz" ||
        (m.size() >= 2 && m[0] == 'j' && m != "jmp" &&
         (m == "ja" || m == "jae" || m == "jb" || m == "jbe" || m == "jc" || m == "jcxz" ||
          m == "je" || m == "jg" || m == "jge" || m == "jl" || m == "jle" || m == "jna" ||
          m == "jnae" || m == "jnb" || m == "jnbe" || m == "jnc" || m == "jne" || m == "jng" ||
          m == "jnge" || m == "jnl" || m == "jnle" || m == "jno" || m == "jnp" || m == "jns" ||
          m == "jnz" || m == "jo" || m == "jp" || m == "jpe" || m == "jpo" || m == "js" || m == "jz"))) {
        emitLegacyBranch(stmt, sec, rops);
        return;
    }

    // ALU two-operand
    if (m == "add" || m == "or" || m == "adc" || m == "sbb" || m == "and" ||
        m == "sub" || m == "xor" || m == "cmp") {
        emitLegacyAlu(stmt, sec, rops);
        return;
    }

    // Zero-operand fixed instructions
    {
        static const std::unordered_map<std::string, std::vector<uint8_t>> zeroOps = {
            {"nop",{0x90}}, {"hlt",{0xF4}}, {"int3",{0xCC}}, {"into",{0xCE}},
            {"clc",{0xF8}}, {"stc",{0xF9}}, {"cmc",{0xF5}}, {"cli",{0xFA}}, {"sti",{0xFB}},
            {"cld",{0xFC}}, {"std",{0xFD}}, {"lahf",{0x9F}}, {"sahf",{0x9E}}, {"salc",{0xD6}},
            {"cbw",{0x98}}, {"cwde",{0x98}}, {"cwd",{0x99}}, {"cdq",{0x99}},
            {"pushf",{0x9C}}, {"pushfd",{0x9C}}, {"popf",{0x9D}}, {"popfd",{0x9D}},
            {"pushad",{0x60}}, {"popad",{0x61}}, {"leave",{0xC9}}, {"xlat",{0xD7}}, {"xlatb",{0xD7}},
            {"aad",{0xD5,0x0A}}, {"aam",{0xD4,0x0A}}, {"fninit",{0xDB,0xE3}},
            {"finit",{0x9B,0xDB,0xE3}}, {"wbinvd",{0x0F,0x09}}, {"invd",{0x0F,0x08}},
            {"ud2",{0x0F,0x0B}}, {"cpuid",{0x0F,0xA2}}, {"rdtsc",{0x0F,0x31}},
            {"pause",{0xF3,0x90}}, {"emms",{0x0F,0x77}}
        };
        auto it = zeroOps.find(m);
        if (it != zeroOps.end() && rops.empty()) {
            for (uint8_t b : it->second) emitU8(sec.bytes, b);
            return;
        }
        // Mode-aware string variants (0x66 only when operand size differs from mode default)
        if (rops.empty() && m.size() >= 4 &&
            (m.substr(m.size() - 1) == "b" || m.substr(m.size() - 1) == "w" || m.substr(m.size() - 1) == "d")) {
            const std::unordered_map<std::string, uint8_t> strOp = {
                {"movs",0xA4},{"stos",0xAA},{"lods",0xAC},{"cmps",0xA6},{"scas",0xAE},
                {"ins",0x6C},{"outs",0x6E}
            };
            auto sit = strOp.find(m.substr(0, m.size() - 1));
            if (sit != strOp.end()) {
                int sz = (m.back() == 'b') ? 1 : (m.back() == 'w') ? 2 : 4;
                if ((mode_ == CpuMode::Bits16 && sz == 4) || (mode_ == CpuMode::Bits32 && sz == 2))
                    emitU8(sec.bytes, 0x66);
                emitU8(sec.bytes, static_cast<uint8_t>(sit->second + (sz == 1 ? 0 : 1)));
                return;
            }
        }
    }

    if (m == "int" && rops.size() == 1 && rops[0].kind == OperandKind::Immediate) {
        int64_t v = 0;
        if (!legacyResolveImmediate(rops[0], line, sec, v)) return;
        if (v == 3) emitU8(sec.bytes, 0xCC);
        else { emitU8(sec.bytes, 0xCD); emitU8(sec.bytes, static_cast<uint8_t>(v)); }
        return;
    }
    if (m == "aad" || m == "aam") {
        if (rops.empty()) { emitU8(sec.bytes, m == "aad" ? 0xD5 : 0xD4); emitU8(sec.bytes, 0x0A); return; }
        if (rops.size() == 1 && rops[0].kind == OperandKind::Immediate) {
            int64_t v = 0;
            if (legacyResolveImmediate(rops[0], line, sec, v)) {
                emitU8(sec.bytes, m == "aad" ? 0xD5 : 0xD4);
                emitU8(sec.bytes, static_cast<uint8_t>(v));
                return;
            }
        }
    }
    if (m == "enter" && rops.size() == 2) {
        int64_t a = 0, b = 0;
        if (legacyResolveImmediate(rops[0], line, sec, a) && legacyResolveImmediate(rops[1], line, sec, b)) {
            emitU8(sec.bytes, 0xC8); emitU16(sec.bytes, static_cast<uint16_t>(a));
            emitU8(sec.bytes, static_cast<uint8_t>(b));
            return;
        }
    }

    // IN / OUT
    if (m == "in" && rops.size() == 2 && rops[0].kind == OperandKind::Register) {
        int sz = (rops[0].reg.size == RegSize::Byte) ? 1 : (rops[0].reg.size == RegSize::Word ? 2 : 4);
        emitLegacyPrefixes(sec, rops[0], sz, mode_ == CpuMode::Bits16);
        if (rops[1].kind == OperandKind::Immediate || rops[1].kind == OperandKind::Label) {
            int64_t v = 0;
            if (!legacyResolveImmediate(rops[1], line, sec, v)) return;
            emitU8(sec.bytes, sz == 1 ? 0xE4 : 0xE5); emitU8(sec.bytes, static_cast<uint8_t>(v));
            return;
        }
        if (rops[1].kind == OperandKind::Register && rops[1].reg.name == "dx") {
            emitU8(sec.bytes, sz == 1 ? 0xEC : 0xED); return;
        }
    }
    if (m == "out" && rops.size() == 2 && rops[1].kind == OperandKind::Register) {
        int sz = (rops[1].reg.size == RegSize::Byte) ? 1 : (rops[1].reg.size == RegSize::Word ? 2 : 4);
        emitLegacyPrefixes(sec, rops[1], sz, mode_ == CpuMode::Bits16);
        if (rops[0].kind == OperandKind::Immediate || rops[0].kind == OperandKind::Label) {
            int64_t v = 0;
            if (!legacyResolveImmediate(rops[0], line, sec, v)) return;
            emitU8(sec.bytes, sz == 1 ? 0xE6 : 0xE7); emitU8(sec.bytes, static_cast<uint8_t>(v));
            return;
        }
        if (rops[0].kind == OperandKind::Register && rops[0].reg.name == "dx") {
            emitU8(sec.bytes, sz == 1 ? 0xEE : 0xEF); return;
        }
    }

    // PUSH / POP
    if (m == "push" && rops.size() == 1) {
        const Operand& op = rops[0];
        if (op.kind == OperandKind::Register && op.reg.size == RegSize::Segment) {
            if (op.reg.code == 4) { emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, 0xA0); } // fs
            else if (op.reg.code == 5) { emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, 0xA8); } // gs
            else emitU8(sec.bytes, segPushOpcode(op.reg));
            return;
        }
        if (op.kind == OperandKind::Register) {
            int sz = (op.reg.size == RegSize::Word) ? 2 : 4;
            if ((mode_ == CpuMode::Bits16 && sz == 4) || (mode_ == CpuMode::Bits32 && sz == 2))
                emitU8(sec.bytes, 0x66);
            emitU8(sec.bytes, static_cast<uint8_t>(0x50 + (op.reg.code & 7)));
            return;
        }
        if (op.kind == OperandKind::Immediate || op.kind == OperandKind::Label) {
            int64_t v = 0;
            if (!legacyResolveImmediate(op, line, sec, v)) return;
            if (fitsImm8(v) && op.sizeOverride != RegSize::Word && op.sizeOverride != RegSize::Dword) {
                emitU8(sec.bytes, 0x6A); emitU8(sec.bytes, static_cast<uint8_t>(v));
            } else {
                int sz = (op.sizeOverride == RegSize::Word) ? 2 :
                         (op.sizeOverride == RegSize::Dword) ? 4 : defaultOpSize(mode_);
                if ((mode_ == CpuMode::Bits16 && sz == 4) || (mode_ == CpuMode::Bits32 && sz == 2))
                    emitU8(sec.bytes, 0x66);
                emitU8(sec.bytes, 0x68); emitImm(sec.bytes, v, sz);
            }
            return;
        }
        if (op.kind == OperandKind::Memory) {
            int sz = (op.sizeOverride == RegSize::Word) ? 2 :
                     (op.sizeOverride == RegSize::Dword) ? 4 : defaultOpSize(mode_);
            emitLegacyPrefixes(sec, op, sz, memUsesAddr16(op, mode_));
            emitU8(sec.bytes, 0xFF);
            emitLegacyMemTail(sec, 6, op, line);
            return;
        }
    }
    if (m == "pop" && rops.size() == 1) {
        const Operand& op = rops[0];
        if (op.kind == OperandKind::Register && op.reg.size == RegSize::Segment) {
            if (op.reg.code == 4) { emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, 0xA1); } // fs
            else if (op.reg.code == 5) { emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, 0xA9); } // gs
            else emitU8(sec.bytes, segPopOpcode(op.reg));
            return;
        }
        if (op.kind == OperandKind::Register) {
            int sz = (op.reg.size == RegSize::Word) ? 2 : 4;
            if ((mode_ == CpuMode::Bits16 && sz == 4) || (mode_ == CpuMode::Bits32 && sz == 2))
                emitU8(sec.bytes, 0x66);
            emitU8(sec.bytes, static_cast<uint8_t>(0x58 + (op.reg.code & 7)));
            return;
        }
        if (op.kind == OperandKind::Memory) {
            int sz = (op.sizeOverride == RegSize::Word) ? 2 :
                     (op.sizeOverride == RegSize::Dword) ? 4 : defaultOpSize(mode_);
            emitLegacyPrefixes(sec, op, sz, memUsesAddr16(op, mode_));
            emitU8(sec.bytes, 0x8F);
            emitLegacyMemTail(sec, 0, op, line);
            return;
        }
    }

    // MOV
    if (m == "mov" && rops.size() == 2) {
        const Operand& dst = rops[0];
        const Operand& src = rops[1];
        // Control / debug registers (implicitly 32-bit, no 0x66 prefix)
        if (dst.kind == OperandKind::Register && src.kind == OperandKind::Register) {
            if (src.reg.isCr) { emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, 0x20);
                emitU8(sec.bytes, makeModRM(3, src.reg.code & 7, dst.reg.code & 7)); return; }
            if (dst.reg.isCr) { emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, 0x22);
                emitU8(sec.bytes, makeModRM(3, dst.reg.code & 7, src.reg.code & 7)); return; }
            if (src.reg.isDr) { emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, 0x21);
                emitU8(sec.bytes, makeModRM(3, src.reg.code & 7, dst.reg.code & 7)); return; }
            if (dst.reg.isDr) { emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, 0x23);
                emitU8(sec.bytes, makeModRM(3, dst.reg.code & 7, src.reg.code & 7)); return; }
        }
        // Segment register moves
        if (dst.kind == OperandKind::Register && dst.reg.size == RegSize::Segment &&
            (src.kind == OperandKind::Register || src.kind == OperandKind::Memory)) {
            emitLegacyPrefixes(sec, src, 1, memUsesAddr16(src, mode_));
            emitU8(sec.bytes, 0x8E);
            if (src.kind == OperandKind::Register) emitU8(sec.bytes, makeModRM(3, dst.reg.code & 7, src.reg.code & 7));
            else emitLegacyMemTail(sec, dst.reg.code, src, line);
            return;
        }
        if (src.kind == OperandKind::Register && src.reg.size == RegSize::Segment &&
            (dst.kind == OperandKind::Register || dst.kind == OperandKind::Memory)) {
            emitLegacyPrefixes(sec, dst, 1, memUsesAddr16(dst, mode_));
            emitU8(sec.bytes, 0x8C);
            if (dst.kind == OperandKind::Register) emitU8(sec.bytes, makeModRM(3, src.reg.code & 7, dst.reg.code & 7));
            else emitLegacyMemTail(sec, src.reg.code, dst, line);
            return;
        }

        int sz = inferOpSize(rops, mode_);
        bool isByte = (sz == 1);
        // NASM moffs optimization: MOV AL/AX/EAX <-> [absolute]
        auto isPureAbs = [](const Operand& o) {
            return o.kind == OperandKind::Memory && !o.mem.hasBase && !o.mem.hasIndex && !o.mem.ripRelative;
        };
        auto isAccum = [](const Operand& o, int size) {
            return o.kind == OperandKind::Register && (o.reg.code & 7) == 0 &&
                   ((size == 1 && o.reg.size == RegSize::Byte) ||
                    (size == 2 && o.reg.size == RegSize::Word) ||
                    (size == 4 && o.reg.size == RegSize::Dword));
        };
        if ((isPureAbs(src) && isAccum(dst, sz)) || (isPureAbs(dst) && isAccum(src, sz))) {
            const Operand& memOp = isPureAbs(src) ? src : dst;
            const Operand& regOp = isPureAbs(src) ? dst : src;
            bool addr16 = memUsesAddr16(memOp, mode_);
            int addrSize = addr16 ? 2 : 4;
            emitLegacyPrefixes(sec, memOp, sz, addr16);
            uint8_t opc = (sz == 1) ? (isPureAbs(src) ? 0xA0 : 0xA2) : (isPureAbs(src) ? 0xA1 : 0xA3);
            emitU8(sec.bytes, opc);
            bool ok = true;
            int64_t disp = resolveMemDisp(memOp, line, sec, ok);
            if (ok) emitImm(sec.bytes, disp, addrSize);
            (void)regOp;
            return;
        }
        const Operand& rmSrc = (dst.kind == OperandKind::Memory) ? dst : ((src.kind == OperandKind::Memory) ? src : dst);
        emitLegacyPrefixes(sec, rmSrc, sz, memUsesAddr16(rmSrc, mode_));

        if (src.kind == OperandKind::Register || src.kind == OperandKind::Memory) {
            if (dst.kind == OperandKind::Register && src.kind == OperandKind::Register) {
                emitU8(sec.bytes, isByte ? 0x88 : 0x89);
                emitU8(sec.bytes, makeModRM(3, src.reg.code & 7, dst.reg.code & 7));
            } else if (dst.kind == OperandKind::Register) {
                emitU8(sec.bytes, isByte ? 0x8A : 0x8B);
                emitLegacyMemTail(sec, dst.reg.code, src, line);
            } else if (dst.kind == OperandKind::Memory) {
                emitU8(sec.bytes, isByte ? 0x88 : 0x89);
                emitLegacyMemTail(sec, src.reg.code, dst, line);
            } else addError("E4002", line, col, mlen, "Gecersiz MOV islenenleri.");
            return;
        }

        int64_t imm = 0;
        if (!legacyResolveImmediate(src, line, sec, imm)) return;
        if (dst.kind == OperandKind::Register) {
            emitU8(sec.bytes, static_cast<uint8_t>((isByte ? 0xB0 : 0xB8) + (dst.reg.code & 7)));
            emitImm(sec.bytes, imm, sz);
        } else if (dst.kind == OperandKind::Memory) {
            emitU8(sec.bytes, isByte ? 0xC6 : 0xC7);
            emitLegacyMemTail(sec, 0, dst, line);
            emitImm(sec.bytes, imm, sz);
        } else addError("E4002", line, col, mlen, "Gecersiz MOV islenenleri.");
        return;
    }

    // TEST
    if (m == "test" && rops.size() == 2) {
        int sz = inferOpSize(rops, mode_);
        bool isByte = (sz == 1);
        const Operand& memRef = (rops[0].kind == OperandKind::Memory) ? rops[0] : rops[1];
        emitLegacyPrefixes(sec, memRef, sz, memUsesAddr16(memRef, mode_));
        if (rops[1].kind == OperandKind::Register || rops[1].kind == OperandKind::Memory) {
            const Operand& regOp = (rops[1].kind == OperandKind::Register) ? rops[1] : rops[0];
            const Operand& rmOp = (rops[1].kind == OperandKind::Register) ? rops[0] : rops[1];
            emitU8(sec.bytes, isByte ? 0x84 : 0x85);
            if (rmOp.kind == OperandKind::Register)
                emitU8(sec.bytes, makeModRM(3, regOp.reg.code & 7, rmOp.reg.code & 7));
            else emitLegacyMemTail(sec, regOp.reg.code, rmOp, line);
            return;
        }
        int64_t imm = 0;
        if (!legacyResolveImmediate(rops[1], line, sec, imm)) return;
        if (rops[0].kind == OperandKind::Register && (rops[0].reg.code & 7) == 0) {
            emitU8(sec.bytes, isByte ? 0xA8 : 0xA9);
            emitImm(sec.bytes, imm, sz);
            return;
        }
        emitU8(sec.bytes, isByte ? 0xF6 : 0xF7);
        if (rops[0].kind == OperandKind::Register)
            emitU8(sec.bytes, makeModRM(3, 0, rops[0].reg.code & 7));
        else emitLegacyMemTail(sec, 0, rops[0], line);
        emitImm(sec.bytes, imm, sz);
        return;
    }

    // INC / DEC / NEG / NOT / MUL / IMUL / DIV / IDIV
    {
        static const std::unordered_map<std::string, std::pair<int, uint8_t>> grp3 = {
            {"inc",{0,0xFE}}, {"dec",{1,0xFE}}, {"neg",{2,0xF6}}, {"not",{3,0xF6}},
            {"mul",{4,0xF6}}, {"imul",{5,0xF6}}, {"div",{6,0xF6}}, {"idiv",{7,0xF6}}
        };
        auto it = grp3.find(m);
        if (it != grp3.end() && rops.size() == 1) {
            int sz = inferOpSize(rops, mode_);
            bool isByte = (sz == 1);
            if ((m == "inc" || m == "dec") && rops[0].kind == OperandKind::Register && !isByte) {
                emitLegacyPrefixes(sec, rops[0], sz, memUsesAddr16(rops[0], mode_));
                emitU8(sec.bytes, static_cast<uint8_t>(0x40 + (m == "dec" ? 8 : 0) + (rops[0].reg.code & 7)));
                return;
            }
            uint8_t opc = isByte ? it->second.second : static_cast<uint8_t>(it->second.second + 1);
            emitLegacyPrefixes(sec, rops[0], sz, memUsesAddr16(rops[0], mode_));
            emitU8(sec.bytes, opc);
            if (rops[0].kind == OperandKind::Register)
                emitU8(sec.bytes, makeModRM(3, it->second.first, rops[0].reg.code & 7));
            else emitLegacyMemTail(sec, it->second.first, rops[0], line);
            return;
        }
    }

    // Shifts / rotates
    {
        static const std::unordered_map<std::string, int> shMap = {
            {"rol",0},{"ror",1},{"rcl",2},{"rcr",3},{"shl",4},{"sal",4},{"shr",5},{"sar",7}
        };
        auto it = shMap.find(m);
        if (it != shMap.end() && (rops.size() == 1 || rops.size() == 2)) {
            const Operand& dst = rops[0];
            int sz = inferOpSize(rops, mode_);
            bool isByte = (sz == 1);
            emitLegacyPrefixes(sec, dst, sz, memUsesAddr16(dst, mode_));
            uint8_t regField = static_cast<uint8_t>(it->second);
            if (rops.size() == 1) {
                emitU8(sec.bytes, isByte ? 0xD0 : 0xD1);
            } else if (rops[1].kind == OperandKind::Register && rops[1].reg.name == "cl") {
                emitU8(sec.bytes, isByte ? 0xD2 : 0xD3);
            } else {
                int64_t cnt = 0;
                if (!legacyResolveImmediate(rops[1], line, sec, cnt)) return;
                if (cnt == 1) {
                    emitU8(sec.bytes, isByte ? 0xD0 : 0xD1);
                    if (dst.kind == OperandKind::Register)
                        emitU8(sec.bytes, makeModRM(3, regField, dst.reg.code & 7));
                    else emitLegacyMemTail(sec, regField, dst, line);
                    return;
                }
                emitU8(sec.bytes, isByte ? 0xC0 : 0xC1);
                if (dst.kind == OperandKind::Register)
                    emitU8(sec.bytes, makeModRM(3, regField, dst.reg.code & 7));
                else emitLegacyMemTail(sec, regField, dst, line);
                emitU8(sec.bytes, static_cast<uint8_t>(cnt));
                return;
            }
            if (dst.kind == OperandKind::Register)
                emitU8(sec.bytes, makeModRM(3, regField, dst.reg.code & 7));
            else emitLegacyMemTail(sec, regField, dst, line);
            return;
        }
    }

    // MOVZX / MOVSX
    if ((m == "movzx" || m == "movsx") && rops.size() == 2 &&
        rops[0].kind == OperandKind::Register) {
        int dstSz = (rops[0].reg.size == RegSize::Word) ? 2 : 4;
        int ov = sizeFromOverride(rops[1].sizeOverride);
        int srcSz = (rops[1].kind == OperandKind::Register)
                    ? ((rops[1].reg.size == RegSize::Byte) ? 1 : 2)
                    : (ov ? ov : ((rops[0].reg.size == RegSize::Word) ? 1 : 2));
        emitLegacyPrefixes(sec, rops[1], dstSz, memUsesAddr16(rops[1], mode_));
        emitU8(sec.bytes, 0x0F);
        uint8_t opc = (m == "movzx") ? (srcSz == 1 ? 0xB6 : 0xB7) : (srcSz == 1 ? 0xBE : 0xBF);
        emitU8(sec.bytes, opc);
        if (rops[1].kind == OperandKind::Register)
            emitU8(sec.bytes, makeModRM(3, rops[0].reg.code & 7, rops[1].reg.code & 7));
        else emitLegacyMemTail(sec, rops[0].reg.code, rops[1], line);
        return;
    }

    // LEA
    if (m == "lea" && rops.size() == 2 && rops[0].kind == OperandKind::Register &&
        rops[1].kind == OperandKind::Memory) {
        int sz = (rops[0].reg.size == RegSize::Word) ? 2 : 4;
        emitLegacyPrefixes(sec, rops[1], sz, memUsesAddr16(rops[1], mode_));
        emitU8(sec.bytes, 0x8D);
        emitLegacyMemTail(sec, rops[0].reg.code, rops[1], line);
        return;
    }

    // XCHG
    if (m == "xchg" && rops.size() == 2) {
        int sz = inferOpSize(rops, mode_);
        bool isByte = (sz == 1);
        emitLegacyPrefixes(sec, rops[0], sz, memUsesAddr16(rops[0], mode_));
        if (rops[0].kind == OperandKind::Register && rops[1].kind == OperandKind::Register) {
            if (!isByte && rops[0].reg.code == 0) {
                emitU8(sec.bytes, static_cast<uint8_t>(0x90 + (rops[1].reg.code & 7)));
                return;
            }
            if (!isByte && rops[1].reg.code == 0) {
                emitU8(sec.bytes, static_cast<uint8_t>(0x90 + (rops[0].reg.code & 7)));
                return;
            }
            emitU8(sec.bytes, isByte ? 0x86 : 0x87);
            emitU8(sec.bytes, makeModRM(3, rops[0].reg.code & 7, rops[1].reg.code & 7));
        } else if (rops[0].kind == OperandKind::Memory && rops[1].kind == OperandKind::Register) {
            emitU8(sec.bytes, isByte ? 0x86 : 0x87);
            emitLegacyMemTail(sec, rops[1].reg.code, rops[0], line);
        } else if (rops[0].kind == OperandKind::Register && rops[1].kind == OperandKind::Memory) {
            emitU8(sec.bytes, isByte ? 0x86 : 0x87);
            emitLegacyMemTail(sec, rops[0].reg.code, rops[1], line);
        }
        return;
    }

    // Bit instructions: BT/BTS/BTR/BTC/BSF/BSR
    {
        static const std::unordered_map<std::string, std::pair<int, uint8_t>> bitGrp = {
            {"bt",{4,0xA3}}, {"bts",{5,0xAB}}, {"btr",{6,0xB3}}, {"btc",{7,0xBB}}
        };
        auto it = bitGrp.find(m);
        if (it != bitGrp.end() && rops.size() == 2) {
            int sz = inferOpSize(rops, mode_);
            emitLegacyPrefixes(sec, rops[0], sz, memUsesAddr16(rops[0], mode_));
            if (rops[1].kind == OperandKind::Immediate) {
                int64_t v = 0;
                if (!legacyResolveImmediate(rops[1], line, sec, v)) return;
                emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, 0xBA);
                if (rops[0].kind == OperandKind::Register)
                    emitU8(sec.bytes, makeModRM(3, it->second.first, rops[0].reg.code & 7));
                else emitLegacyMemTail(sec, it->second.first, rops[0], line);
                emitU8(sec.bytes, static_cast<uint8_t>(v));
            } else if (rops[1].kind == OperandKind::Register) {
                emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, it->second.second);
                if (rops[0].kind == OperandKind::Register)
                    emitU8(sec.bytes, makeModRM(3, rops[1].reg.code & 7, rops[0].reg.code & 7));
                else emitLegacyMemTail(sec, rops[1].reg.code, rops[0], line);
            }
            return;
        }
        if ((m == "bsf" || m == "bsr") && rops.size() == 2 &&
            rops[0].kind == OperandKind::Register) {
            int sz = inferOpSize(rops, mode_);
            emitLegacyPrefixes(sec, rops[1], sz, memUsesAddr16(rops[1], mode_));
            emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, m == "bsf" ? 0xBC : 0xBD);
            if (rops[1].kind == OperandKind::Register)
                emitU8(sec.bytes, makeModRM(3, rops[0].reg.code & 7, rops[1].reg.code & 7));
            else emitLegacyMemTail(sec, rops[0].reg.code, rops[1], line);
            return;
        }
    }

    // System / descriptor table instructions
    {
        static const std::unordered_map<std::string, uint8_t> sys01 = {
            {"sgdt",0}, {"sidt",1}, {"lgdt",2}, {"lidt",3}, {"smsw",4}, {"lmsw",6}
        };
        auto it = sys01.find(m);
        if (it != sys01.end() && rops.size() == 1 && rops[0].kind == OperandKind::Memory) {
            emitLegacyPrefixes(sec, rops[0], 1, memUsesAddr16(rops[0], mode_));
            emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, 0x01);
            emitLegacyMemTail(sec, it->second, rops[0], line);
            return;
        }
        static const std::unordered_map<std::string, uint8_t> sys00 = {
            {"sldt",0}, {"str",1}, {"lldt",2}, {"ltr",3}
        };
        auto it2 = sys00.find(m);
        if (it2 != sys00.end() && rops.size() == 1 &&
            (rops[0].kind == OperandKind::Register || rops[0].kind == OperandKind::Memory)) {
            emitLegacyPrefixes(sec, rops[0], 1, memUsesAddr16(rops[0], mode_));
            emitU8(sec.bytes, 0x0F); emitU8(sec.bytes, 0x00);
            if (rops[0].kind == OperandKind::Register)
                emitU8(sec.bytes, makeModRM(3, it2->second, rops[0].reg.code & 7));
            else emitLegacyMemTail(sec, it2->second, rops[0], line);
            return;
        }
    }

    // x87 state save/restore: fnsave / frstor / fsave / fstenv / fldenv
    if ((m == "fnsave" || m == "fsave" || m == "frstor" || m == "fstenv" || m == "fldenv") &&
        rops.size() == 1 && rops[0].kind == OperandKind::Memory) {
        static const std::unordered_map<std::string, uint8_t> fpuGrp = {
            {"fldenv", 0}, {"fstenv", 4}, {"frstor", 4}, {"fnstenv", 6}, {"fsave", 6}, {"fnsave", 6}
        };
        emitLegacyPrefixes(sec, rops[0], 1, memUsesAddr16(rops[0], mode_));
        emitU8(sec.bytes, 0xDD);
        emitLegacyMemTail(sec, (m == "fnsave" || m == "fsave" || m == "fstenv") ? 6 :
                          (m == "frstor") ? 4 : 0, rops[0], line);
        return;
    }

    if (m == "bswap" && rops.size() == 1 && rops[0].kind == OperandKind::Register) {
        if (mode_ == CpuMode::Bits16) emitU8(sec.bytes, 0x66);
        emitU8(sec.bytes, 0x0F);
        emitU8(sec.bytes, static_cast<uint8_t>(0xC8 + (rops[0].reg.code & 7)));
        return;
    }

    addError("E4001", line, col, mlen, "16/32-bit modda desteklenmeyen komut: '" + m + "'");
}

} // namespace zasm
