#include "elf_writer.h"
#include <cstring>
#include <fstream>
#include <unordered_map>
#include <vector>

namespace zasm {

static constexpr uint64_t ELF_BASE_VADDR = 0x400000ULL;
static constexpr uint64_t PAGE_ALIGN     = 0x1000ULL;

static uint64_t alignUp64(uint64_t v, uint64_t a) {
    return (v + a - 1) & ~(a - 1);
}

static void putU32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
    std::memcpy(&b[off], &v, 4);
}

static void putU64(std::vector<uint8_t>& b, size_t off, uint64_t v) {
    std::memcpy(&b[off], &v, 8);
}

#pragma pack(push, 1)
struct Elf64_Ehdr {
    uint8_t  e_ident[16];
    uint16_t e_type;      // 2 = ET_EXEC
    uint16_t e_machine;   // 0x3E = EM_X86_64
    uint32_t e_version;   // 1 = EV_CURRENT
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;    // 64
    uint16_t e_phentsize; // 56
    uint16_t e_phnum;
    uint16_t e_shentsize; // 64
    uint16_t e_shnum;
    uint16_t e_shstrndx;
};

struct Elf64_Phdr {
    uint32_t p_type;   // 1 = PT_LOAD
    uint32_t p_flags;  // PF_X=1, PF_W=2, PF_R=4
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
};
#pragma pack(pop)

bool ElfWriter::write(
    const std::string& path,
    const AssembleResult& result,
    std::string& errorMsg,
    const std::string& entryOverride) {

    std::vector<SectionData> textSecs, rwSecs, bssSecs;
    for (const auto& s : result.sections) {
        if (s.kind == SectionKind::Text || s.kind == SectionKind::Rdata) {
            textSecs.push_back(s);
        } else if (s.kind == SectionKind::Data) {
            rwSecs.push_back(s);
        } else if (s.kind == SectionKind::Bss) {
            bssSecs.push_back(s);
        }
    }
    if (textSecs.empty()) {
        errorMsg = "ELF64 cikti icin .text bolumu bulunamadi.";
        return false;
    }

    const bool hasRw = !rwSecs.empty() || !bssSecs.empty();
    const uint16_t phNum = hasRw ? 2 : 1;

    // 1. Segment yerleşimini hesapla (0x400000 tabanlı)
    std::unordered_map<std::string, uint64_t> secVaddr;

    const uint64_t rxFileOff = PAGE_ALIGN;
    const uint64_t rxVaddr   = ELF_BASE_VADDR + rxFileOff;
    uint64_t curOff   = rxFileOff;
    uint64_t curVaddr = rxVaddr;

    for (auto& s : textSecs) {
        curVaddr = alignUp64(curVaddr, 16);
        curOff   = alignUp64(curOff, 16);
        secVaddr[s.name] = curVaddr;
        curVaddr += s.bytes.size();
        curOff   += s.bytes.size();
    }
    const uint64_t rxSize = curVaddr - rxVaddr;

    // 2. İkinci PT_LOAD (RW: .data + .bss)
    const uint64_t rwFileOff = alignUp64(curOff, PAGE_ALIGN);
    const uint64_t rwVaddr   = ELF_BASE_VADDR + rwFileOff;
    uint64_t rwFileSz  = 0;
    uint64_t rwMemSz   = 0;

    if (hasRw) {
        uint64_t dOff = 0;
        for (auto& s : rwSecs) {
            dOff = alignUp64(dOff, 16);
            secVaddr[s.name] = rwVaddr + dOff;
            dOff += s.bytes.size();
        }
        rwFileSz = dOff;
        rwMemSz  = dOff;
        for (auto& s : bssSecs) {
            rwMemSz = alignUp64(rwMemSz, 16);
            secVaddr[s.name] = rwVaddr + rwMemSz;
            rwMemSz += s.bssSize;
        }
    }

    // 3. Sembol sanal adresi çözümleyici
    auto resolveVaddr = [&](const std::string& name, uint64_t& outVa) -> bool {
        const Symbol* sym = result.findSymbol(name);
        if (sym && sym->defined && !sym->isExtern && !sym->isAbsolute) {
            auto sit = secVaddr.find(sym->sectionName);
            if (sit == secVaddr.end()) return false;
            outVa = sit->second + sym->offset;
            return true;
        }
        auto it = secVaddr.find(name);
        if (it != secVaddr.end()) {
            outVa = it->second;
            return true;
        }
        return false;
    };

    // 4. Relocation'ları uygula (Rel32, Addr64, Addr32NB)
    auto applyRelocs = [&](std::vector<SectionData>& list) -> bool {
        for (auto& s : list) {
            uint64_t baseVa = secVaddr[s.name];
            for (const auto& r : s.relocs) {
                uint64_t symVa = 0;
                if (!resolveVaddr(r.symbolName, symVa)) {
                    errorMsg = "Cozumlenemeyen sembol (ELF64): " + r.symbolName;
                    return false;
                }
                uint64_t patchVa = baseVa + r.offset;
                if (r.type == Relocation::Type::Rel32) {
                    if (r.offset + 4 > s.bytes.size()) continue;
                    int64_t disp = (static_cast<int64_t>(symVa) + r.addend) - static_cast<int64_t>(patchVa + 4);
                    putU32(s.bytes, r.offset, static_cast<uint32_t>(static_cast<int32_t>(disp)));
                } else if (r.type == Relocation::Type::Addr64) {
                    if (r.offset + 8 > s.bytes.size()) continue;
                    putU64(s.bytes, r.offset, symVa + static_cast<uint64_t>(r.addend));
                } else if (r.type == Relocation::Type::Addr32NB) {
                    if (r.offset + 4 > s.bytes.size()) continue;
                    putU32(s.bytes, r.offset, static_cast<uint32_t>(symVa + r.addend - ELF_BASE_VADDR));
                }
            }
        }
        return true;
    };

    if (!applyRelocs(textSecs) || !applyRelocs(rwSecs)) return false;

    // 5. Entry point (e_entry): -e > _start > main > .text başlangıcı
    uint64_t entryVa = rxVaddr;
    std::string epName = !entryOverride.empty() ? entryOverride : result.entryPoint;
    if (!epName.empty()) {
        if (!resolveVaddr(epName, entryVa) && !entryOverride.empty()) {
            errorMsg = "Belirtilen ELF giris noktasi bulunamadi: " + entryOverride;
            return false;
        }
    } else if (!resolveVaddr("_start", entryVa)) {
        resolveVaddr("main", entryVa);
    }

    // 6. Dosya görüntüsünü oluştur
    const uint64_t totalFileSize = hasRw ? (rwFileOff + rwFileSz) : (rxFileOff + rxSize);
    std::vector<uint8_t> image(static_cast<size_t>(totalFileSize), 0);

    Elf64_Ehdr eh{};
    eh.e_ident[0] = 0x7F; eh.e_ident[1] = 'E'; eh.e_ident[2] = 'L'; eh.e_ident[3] = 'F';
    eh.e_ident[4] = 2; // ELFCLASS64
    eh.e_ident[5] = 1; // ELFDATA2LSB
    eh.e_ident[6] = 1; // EV_CURRENT
    eh.e_type      = 2;    // ET_EXEC
    eh.e_machine   = 0x3E; // EM_X86_64
    eh.e_version   = 1;
    eh.e_entry     = entryVa;
    eh.e_phoff     = sizeof(Elf64_Ehdr);
    eh.e_ehsize    = sizeof(Elf64_Ehdr);
    eh.e_phentsize = sizeof(Elf64_Phdr);
    eh.e_phnum     = phNum;
    std::memcpy(image.data(), &eh, sizeof(eh));

    Elf64_Phdr phRx{};
    phRx.p_type   = 1; // PT_LOAD
    phRx.p_flags  = 5; // PF_R | PF_X
    phRx.p_offset = 0;
    phRx.p_vaddr  = ELF_BASE_VADDR;
    phRx.p_paddr  = ELF_BASE_VADDR;
    phRx.p_filesz = rxFileOff + rxSize;
    phRx.p_memsz  = rxFileOff + rxSize;
    phRx.p_align  = PAGE_ALIGN;
    std::memcpy(image.data() + sizeof(Elf64_Ehdr), &phRx, sizeof(phRx));

    if (hasRw) {
        Elf64_Phdr phRw{};
        phRw.p_type   = 1; // PT_LOAD
        phRw.p_flags  = 6; // PF_R | PF_W
        phRw.p_offset = rwFileOff;
        phRw.p_vaddr  = rwVaddr;
        phRw.p_paddr  = rwVaddr;
        phRw.p_filesz = rwFileSz;
        phRw.p_memsz  = rwMemSz;
        phRw.p_align  = PAGE_ALIGN;
        std::memcpy(image.data() + sizeof(Elf64_Ehdr) + sizeof(Elf64_Phdr), &phRw, sizeof(phRw));
    }

    for (const auto& s : textSecs) {
        uint64_t off = secVaddr[s.name] - ELF_BASE_VADDR;
        if (!s.bytes.empty()) {
            std::memcpy(image.data() + off, s.bytes.data(), s.bytes.size());
        }
    }
    for (const auto& s : rwSecs) {
        uint64_t off = secVaddr[s.name] - ELF_BASE_VADDR;
        if (!s.bytes.empty()) {
            std::memcpy(image.data() + off, s.bytes.data(), s.bytes.size());
        }
    }

    std::ofstream out(path, std::ios::binary);
    if (!out) {
        errorMsg = "ELF64 dosyasi olusturulamadi: " + path;
        return false;
    }
    out.write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
    return out.good();
}

} // namespace zasm
