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

// ============================================================================
// ELF Relocatable Object (ET_REL) ortak yardımcıları
// ============================================================================

#pragma pack(push, 1)
struct Elf64_Shdr {
    uint32_t sh_name;
    uint32_t sh_type;
    uint64_t sh_flags;
    uint64_t sh_addr;
    uint64_t sh_offset;
    uint64_t sh_size;
    uint32_t sh_link;
    uint32_t sh_info;
    uint64_t sh_addralign;
    uint64_t sh_entsize;
};

struct Elf64_Sym {
    uint32_t st_name;
    uint8_t  st_info;
    uint8_t  st_other;
    uint16_t st_shndx;
    uint64_t st_value;
    uint64_t st_size;
};

struct Elf64_Rela {
    uint64_t r_offset;
    uint64_t r_info;
    int64_t  r_addend;
};

struct Elf32_Ehdr {
    uint8_t  e_ident[16];
    uint16_t e_type;      // 1 = ET_REL
    uint16_t e_machine;   // 3 = EM_386
    uint32_t e_version;   // 1 = EV_CURRENT
    uint32_t e_entry;
    uint32_t e_phoff;
    uint32_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;    // 52
    uint16_t e_phentsize; // 0
    uint16_t e_phnum;
    uint16_t e_shentsize; // 40
    uint16_t e_shnum;
    uint16_t e_shstrndx;
};

struct Elf32_Shdr {
    uint32_t sh_name;
    uint32_t sh_type;
    uint32_t sh_flags;
    uint32_t sh_addr;
    uint32_t sh_offset;
    uint32_t sh_size;
    uint32_t sh_link;
    uint32_t sh_info;
    uint32_t sh_addralign;
    uint32_t sh_entsize;
};

struct Elf32_Sym {
    uint32_t st_name;
    uint32_t st_value;
    uint32_t st_size;
    uint8_t  st_info;
    uint8_t  st_other;
    uint16_t st_shndx;
};

struct Elf32_Rel {
    uint32_t r_offset;
    uint32_t r_info;
};
#pragma pack(pop)

// ELF sabitleri
static constexpr uint16_t ET_REL          = 1;
static constexpr uint16_t EM_386          = 3;
static constexpr uint16_t EM_X86_64       = 0x3E;

static constexpr uint32_t SHT_NULL        = 0;
static constexpr uint32_t SHT_PROGBITS    = 1;
static constexpr uint32_t SHT_SYMTAB      = 2;
static constexpr uint32_t SHT_STRTAB      = 3;
static constexpr uint32_t SHT_RELA        = 4;
static constexpr uint32_t SHT_NOBITS      = 8;
static constexpr uint32_t SHT_REL         = 9;

static constexpr uint64_t SHF_WRITE       = 0x1;
static constexpr uint64_t SHF_ALLOC       = 0x2;
static constexpr uint64_t SHF_EXECINSTR   = 0x4;

static constexpr uint16_t SHN_UNDEF       = 0;

static constexpr uint8_t  STB_LOCAL       = 0;
static constexpr uint8_t  STB_GLOBAL      = 1;
static constexpr uint8_t  STT_NOTYPE      = 0;
static constexpr uint8_t  STT_FUNC        = 2;
static constexpr uint8_t  STT_SECTION     = 3;

static constexpr uint32_t R_X86_64_64     = 1;
static constexpr uint32_t R_X86_64_PC32   = 2;
static constexpr uint32_t R_X86_64_32     = 10;

static constexpr uint32_t R_386_32        = 1;
static constexpr uint32_t R_386_PC32      = 2;

static uint8_t elfStInfo(uint8_t bind, uint8_t type) {
    return static_cast<uint8_t>((bind << 4) | (type & 0x0F));
}

static uint32_t addElfString(std::vector<char>& tab, const std::string& s) {
    if (tab.empty()) tab.push_back('\0');
    if (s.empty()) return 0;
    uint32_t off = static_cast<uint32_t>(tab.size());
    tab.insert(tab.end(), s.begin(), s.end());
    tab.push_back('\0');
    return off;
}

static uint64_t sectionFlagsFor(SectionKind kind) {
    if (kind == SectionKind::Text)  return SHF_ALLOC | SHF_EXECINSTR;
    if (kind == SectionKind::Rdata) return SHF_ALLOC;
    return SHF_ALLOC | SHF_WRITE; // Data & Bss
}

static std::vector<const SectionData*> collectActiveObjSections(
    const AssembleResult& result,
    std::unordered_map<std::string, uint16_t>& secShndxMap) {
    std::vector<const SectionData*> active;
    for (const auto& s : result.sections) {
        bool hasContent = !s.bytes.empty() || s.bssSize > 0 || !s.relocs.empty();
        if (!hasContent && s.name != ".text") continue;
        active.push_back(&s);
        // Index 0 is SHT_NULL, so active sections start at 1.
        secShndxMap[s.name] = static_cast<uint16_t>(active.size());
    }
    return active;
}

static void appendBlobAligned(std::vector<uint8_t>& image, const void* data, size_t size, size_t align, uint64_t& outOff) {
    uint64_t cur = alignUp64(image.size(), align);
    if (cur > image.size()) image.resize(static_cast<size_t>(cur), 0);
    outOff = cur;
    if (size > 0 && data != nullptr) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        image.insert(image.end(), bytes, bytes + size);
    }
}

// ============================================================================
// ELF64 Relocatable Object (.o, ET_REL, EM_X86_64)
// ============================================================================
bool ElfWriter::writeObject64(
    const std::string& path,
    const AssembleResult& result,
    std::string& errorMsg) {

    std::unordered_map<std::string, uint16_t> secShndxMap;
    auto activeSecs = collectActiveObjSections(result, secShndxMap);

    std::vector<char> shstrtab;
    shstrtab.push_back('\0');
    std::vector<char> strtab;
    strtab.push_back('\0');

    // Sembol tablosu: once STN_UNDEF, sonra tum STB_LOCAL, en son tum STB_GLOBAL
    std::vector<Elf64_Sym> symtab;
    std::unordered_map<std::string, uint32_t> symIndexMap;
    symtab.push_back(Elf64_Sym{}); // STN_UNDEF

    // 1. Bolum sembolleri (STB_LOCAL, STT_SECTION)
    for (size_t i = 0; i < activeSecs.size(); ++i) {
        Elf64_Sym sym{};
        sym.st_name  = 0;
        sym.st_info  = elfStInfo(STB_LOCAL, STT_SECTION);
        sym.st_other = 0;
        sym.st_shndx = static_cast<uint16_t>(i + 1);
        sym.st_value = 0;
        sym.st_size  = 0;
        symIndexMap[activeSecs[i]->name] = static_cast<uint32_t>(symtab.size());
        symtab.push_back(sym);
    }

    // 2. Yerel kullanici sembolleri (STB_LOCAL)
    for (const auto& s : result.symbols) {
        if (s.isAbsolute) continue;
        if (!s.defined || s.isExtern || s.isGlobal) continue;
        auto it = secShndxMap.find(s.sectionName);
        if (it == secShndxMap.end()) {
            errorMsg = "ELF64 obje sembolu icin bolum bulunamadi: " + s.sectionName + " (" + s.name + ")";
            return false;
        }
        Elf64_Sym sym{};
        sym.st_name  = addElfString(strtab, s.name);
        sym.st_info  = elfStInfo(STB_LOCAL, STT_NOTYPE);
        sym.st_other = 0;
        sym.st_shndx = it->second;
        sym.st_value = s.offset;
        sym.st_size  = 0;
        symIndexMap[s.name] = static_cast<uint32_t>(symtab.size());
        symtab.push_back(sym);
    }

    const uint32_t firstGlobalIndex = static_cast<uint32_t>(symtab.size());

    // 3. Global ve extern semboller (STB_GLOBAL)
    for (const auto& s : result.symbols) {
        if (s.isAbsolute) continue;
        if (!s.defined && !s.isExtern) continue;
        if (s.defined && !s.isExtern && !s.isGlobal) continue;

        Elf64_Sym sym{};
        sym.st_name = addElfString(strtab, s.name);
        sym.st_other = 0;
        if (s.isExtern || !s.defined) {
            sym.st_shndx = SHN_UNDEF;
            sym.st_value = 0;
            sym.st_info  = elfStInfo(STB_GLOBAL, STT_NOTYPE);
        } else {
            auto it = secShndxMap.find(s.sectionName);
            if (it == secShndxMap.end()) {
                errorMsg = "ELF64 obje sembolu icin bolum bulunamadi: " + s.sectionName + " (" + s.name + ")";
                return false;
            }
            sym.st_shndx = it->second;
            sym.st_value = s.offset;
            uint8_t stType = (s.sectionName == ".text") ? STT_FUNC : STT_NOTYPE;
            sym.st_info = elfStInfo(STB_GLOBAL, stType);
        }
        sym.st_size = 0;
        symIndexMap[s.name] = static_cast<uint32_t>(symtab.size());
        symtab.push_back(sym);
    }

    // 4. Dosya govdesini olustur (header sonrasinda bolum verileri, .rela.*, .symtab, .strtab, .shstrtab)
    std::vector<uint8_t> image(sizeof(Elf64_Ehdr), 0);
    std::vector<Elf64_Shdr> shdrs;
    shdrs.push_back(Elf64_Shdr{}); // SHT_NULL

    // Bolum header'lari ve ham veriler
    std::vector<std::vector<Elf64_Rela>> secRelas(activeSecs.size());
    for (size_t i = 0; i < activeSecs.size(); ++i) {
        const auto* sec = activeSecs[i];
        Elf64_Shdr sh{};
        sh.sh_name = addElfString(shstrtab, sec->name);
        sh.sh_flags = sectionFlagsFor(sec->kind);
        sh.sh_addr = 0;
        sh.sh_addralign = 16;
        sh.sh_entsize = 0;

        if (sec->kind == SectionKind::Bss) {
            sh.sh_type = SHT_NOBITS;
            sh.sh_offset = alignUp64(image.size(), 16);
            sh.sh_size = sec->bssSize;
        } else {
            sh.sh_type = SHT_PROGBITS;
            std::vector<uint8_t> secBytes = sec->bytes;
            // SHT_RELA kullandigimiz icin relocation alanlarini sifirla
            for (const auto& r : sec->relocs) {
                auto it = symIndexMap.find(r.symbolName);
                if (it == symIndexMap.end()) {
                    errorMsg = "ELF64 relocation icin sembol bulunamadi: " + r.symbolName;
                    return false;
                }
                Elf64_Rela rela{};
                rela.r_offset = r.offset;
                uint32_t rType = R_X86_64_PC32;
                if (r.type == Relocation::Type::Rel32) {
                    rType = R_X86_64_PC32;
                    rela.r_addend = r.addend - 4;
                    if (r.offset + 4 <= secBytes.size()) std::memset(secBytes.data() + r.offset, 0, 4);
                } else if (r.type == Relocation::Type::Addr64) {
                    rType = R_X86_64_64;
                    rela.r_addend = r.addend;
                    if (r.offset + 8 <= secBytes.size()) std::memset(secBytes.data() + r.offset, 0, 8);
                } else if (r.type == Relocation::Type::Addr32NB) {
                    rType = R_X86_64_32;
                    rela.r_addend = r.addend;
                    if (r.offset + 4 <= secBytes.size()) std::memset(secBytes.data() + r.offset, 0, 4);
                }
                rela.r_info = (static_cast<uint64_t>(it->second) << 32) | rType;
                secRelas[i].push_back(rela);
            }
            uint64_t off = 0;
            appendBlobAligned(image, secBytes.data(), secBytes.size(), 16, off);
            sh.sh_offset = off;
            sh.sh_size = secBytes.size();
        }
        shdrs.push_back(sh);
    }

    // .note.GNU-stack (non-executable stack bildirimi - ld uyarisini onler)
    {
        Elf64_Shdr sh{};
        sh.sh_name = addElfString(shstrtab, ".note.GNU-stack");
        sh.sh_type = SHT_PROGBITS;
        sh.sh_flags = 0;
        sh.sh_offset = image.size();
        sh.sh_size = 0;
        sh.sh_addralign = 1;
        shdrs.push_back(sh);
    }

    // .rela.<bolum> section header indekslerini onceden belirle
    const uint32_t symtabShndx = static_cast<uint32_t>(shdrs.size());
    // Yer tutucu: .symtab, .strtab, .shstrtab sonradan push edilecek
    uint32_t relaCount = 0;
    for (const auto& rv : secRelas) {
        if (!rv.empty()) ++relaCount;
    }
    const uint32_t finalSymtabShndx   = symtabShndx;
    const uint32_t finalStrtabShndx   = symtabShndx + 1;
    const uint32_t finalShstrtabShndx = symtabShndx + 2;
    (void)relaCount;

    // .symtab
    {
        uint64_t off = 0;
        appendBlobAligned(image, symtab.data(), symtab.size() * sizeof(Elf64_Sym), 8, off);
        Elf64_Shdr sh{};
        sh.sh_name = addElfString(shstrtab, ".symtab");
        sh.sh_type = SHT_SYMTAB;
        sh.sh_offset = off;
        sh.sh_size = symtab.size() * sizeof(Elf64_Sym);
        sh.sh_link = finalStrtabShndx;
        sh.sh_info = firstGlobalIndex;
        sh.sh_addralign = 8;
        sh.sh_entsize = sizeof(Elf64_Sym);
        shdrs.push_back(sh);
    }

    // .strtab
    {
        uint64_t off = 0;
        appendBlobAligned(image, strtab.data(), strtab.size(), 1, off);
        Elf64_Shdr sh{};
        sh.sh_name = addElfString(shstrtab, ".strtab");
        sh.sh_type = SHT_STRTAB;
        sh.sh_offset = off;
        sh.sh_size = strtab.size();
        sh.sh_addralign = 1;
        shdrs.push_back(sh);
    }

    // .rela.<section> bolumlerinin isimlerini shstrtab yazilmadan once ekle
    std::vector<uint32_t> relaNameOffs(activeSecs.size(), 0);
    for (size_t i = 0; i < activeSecs.size(); ++i) {
        if (!secRelas[i].empty()) {
            relaNameOffs[i] = addElfString(shstrtab, ".rela" + activeSecs[i]->name);
        }
    }
    const uint32_t shstrtabNameOff = addElfString(shstrtab, ".shstrtab");

    // .shstrtab
    {
        uint64_t off = 0;
        appendBlobAligned(image, shstrtab.data(), shstrtab.size(), 1, off);
        Elf64_Shdr sh{};
        sh.sh_name = shstrtabNameOff;
        sh.sh_type = SHT_STRTAB;
        sh.sh_offset = off;
        sh.sh_size = shstrtab.size();
        sh.sh_addralign = 1;
        shdrs.push_back(sh);
    }

    // .rela.<section>
    for (size_t i = 0; i < activeSecs.size(); ++i) {
        if (secRelas[i].empty()) continue;
        uint64_t off = 0;
        appendBlobAligned(image, secRelas[i].data(), secRelas[i].size() * sizeof(Elf64_Rela), 8, off);
        Elf64_Shdr sh{};
        sh.sh_name = relaNameOffs[i];
        sh.sh_type = SHT_RELA;
        sh.sh_offset = off;
        sh.sh_size = secRelas[i].size() * sizeof(Elf64_Rela);
        sh.sh_link = finalSymtabShndx;
        sh.sh_info = static_cast<uint32_t>(i + 1);
        sh.sh_addralign = 8;
        sh.sh_entsize = sizeof(Elf64_Rela);
        shdrs.push_back(sh);
    }

    // Section Header Table
    uint64_t shoff = 0;
    appendBlobAligned(image, shdrs.data(), shdrs.size() * sizeof(Elf64_Shdr), 8, shoff);

    // ELF64 Header
    Elf64_Ehdr eh{};
    eh.e_ident[0] = 0x7F; eh.e_ident[1] = 'E'; eh.e_ident[2] = 'L'; eh.e_ident[3] = 'F';
    eh.e_ident[4] = 2; // ELFCLASS64
    eh.e_ident[5] = 1; // ELFDATA2LSB
    eh.e_ident[6] = 1; // EV_CURRENT
    eh.e_type      = ET_REL;
    eh.e_machine   = EM_X86_64;
    eh.e_version   = 1;
    eh.e_entry     = 0;
    eh.e_phoff     = 0;
    eh.e_shoff     = shoff;
    eh.e_flags     = 0;
    eh.e_ehsize    = sizeof(Elf64_Ehdr);
    eh.e_phentsize = 0;
    eh.e_phnum     = 0;
    eh.e_shentsize = sizeof(Elf64_Shdr);
    eh.e_shnum     = static_cast<uint16_t>(shdrs.size());
    eh.e_shstrndx  = static_cast<uint16_t>(finalShstrtabShndx);
    std::memcpy(image.data(), &eh, sizeof(eh));

    std::ofstream out(path, std::ios::binary);
    if (!out) {
        errorMsg = "ELF64 obje dosyasi olusturulamadi: " + path;
        return false;
    }
    out.write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
    return out.good();
}

// ============================================================================
// ELF32 Relocatable Object (.o, ET_REL, EM_386)
// ============================================================================
bool ElfWriter::writeObject32(
    const std::string& path,
    const AssembleResult& result,
    std::string& errorMsg) {

    std::unordered_map<std::string, uint16_t> secShndxMap;
    auto activeSecs = collectActiveObjSections(result, secShndxMap);

    std::vector<char> shstrtab;
    shstrtab.push_back('\0');
    std::vector<char> strtab;
    strtab.push_back('\0');

    std::vector<Elf32_Sym> symtab;
    std::unordered_map<std::string, uint32_t> symIndexMap;
    symtab.push_back(Elf32_Sym{}); // STN_UNDEF

    // 1. Bolum sembolleri (STB_LOCAL, STT_SECTION)
    for (size_t i = 0; i < activeSecs.size(); ++i) {
        Elf32_Sym sym{};
        sym.st_name  = 0;
        sym.st_value = 0;
        sym.st_size  = 0;
        sym.st_info  = elfStInfo(STB_LOCAL, STT_SECTION);
        sym.st_other = 0;
        sym.st_shndx = static_cast<uint16_t>(i + 1);
        symIndexMap[activeSecs[i]->name] = static_cast<uint32_t>(symtab.size());
        symtab.push_back(sym);
    }

    // 2. Yerel kullanici sembolleri (STB_LOCAL)
    for (const auto& s : result.symbols) {
        if (s.isAbsolute) continue;
        if (!s.defined || s.isExtern || s.isGlobal) continue;
        auto it = secShndxMap.find(s.sectionName);
        if (it == secShndxMap.end()) {
            errorMsg = "ELF32 obje sembolu icin bolum bulunamadi: " + s.sectionName + " (" + s.name + ")";
            return false;
        }
        Elf32_Sym sym{};
        sym.st_name  = addElfString(strtab, s.name);
        sym.st_value = static_cast<uint32_t>(s.offset);
        sym.st_size  = 0;
        sym.st_info  = elfStInfo(STB_LOCAL, STT_NOTYPE);
        sym.st_other = 0;
        sym.st_shndx = it->second;
        symIndexMap[s.name] = static_cast<uint32_t>(symtab.size());
        symtab.push_back(sym);
    }

    const uint32_t firstGlobalIndex = static_cast<uint32_t>(symtab.size());

    // 3. Global ve extern semboller (STB_GLOBAL)
    for (const auto& s : result.symbols) {
        if (s.isAbsolute) continue;
        if (!s.defined && !s.isExtern) continue;
        if (s.defined && !s.isExtern && !s.isGlobal) continue;

        Elf32_Sym sym{};
        sym.st_name  = addElfString(strtab, s.name);
        sym.st_size  = 0;
        sym.st_other = 0;
        if (s.isExtern || !s.defined) {
            sym.st_value = 0;
            sym.st_shndx = SHN_UNDEF;
            sym.st_info  = elfStInfo(STB_GLOBAL, STT_NOTYPE);
        } else {
            auto it = secShndxMap.find(s.sectionName);
            if (it == secShndxMap.end()) {
                errorMsg = "ELF32 obje sembolu icin bolum bulunamadi: " + s.sectionName + " (" + s.name + ")";
                return false;
            }
            sym.st_value = static_cast<uint32_t>(s.offset);
            sym.st_shndx = it->second;
            uint8_t stType = (s.sectionName == ".text") ? STT_FUNC : STT_NOTYPE;
            sym.st_info = elfStInfo(STB_GLOBAL, stType);
        }
        symIndexMap[s.name] = static_cast<uint32_t>(symtab.size());
        symtab.push_back(sym);
    }

    // 4. Dosya govdesi (SHT_REL kullanilir; addend bolum baytlarina yazilir)
    std::vector<uint8_t> image(sizeof(Elf32_Ehdr), 0);
    std::vector<Elf32_Shdr> shdrs;
    shdrs.push_back(Elf32_Shdr{}); // SHT_NULL

    std::vector<std::vector<Elf32_Rel>> secRels(activeSecs.size());
    for (size_t i = 0; i < activeSecs.size(); ++i) {
        const auto* sec = activeSecs[i];
        Elf32_Shdr sh{};
        sh.sh_name = addElfString(shstrtab, sec->name);
        sh.sh_flags = static_cast<uint32_t>(sectionFlagsFor(sec->kind));
        sh.sh_addr = 0;
        sh.sh_addralign = 16;
        sh.sh_entsize = 0;

        if (sec->kind == SectionKind::Bss) {
            sh.sh_type = SHT_NOBITS;
            sh.sh_offset = static_cast<uint32_t>(alignUp64(image.size(), 16));
            sh.sh_size = sec->bssSize;
        } else {
            sh.sh_type = SHT_PROGBITS;
            std::vector<uint8_t> secBytes = sec->bytes;
            for (const auto& r : sec->relocs) {
                auto it = symIndexMap.find(r.symbolName);
                if (it == symIndexMap.end()) {
                    errorMsg = "ELF32 relocation icin sembol bulunamadi: " + r.symbolName;
                    return false;
                }
                uint32_t rType = R_386_PC32;
                int32_t implicitAddend = 0;
                if (r.type == Relocation::Type::Rel32) {
                    rType = R_386_PC32;
                    implicitAddend = static_cast<int32_t>(r.addend - 4);
                } else if (r.type == Relocation::Type::Addr32NB) {
                    rType = R_386_32;
                    implicitAddend = static_cast<int32_t>(r.addend);
                } else if (r.type == Relocation::Type::Addr64) {
                    errorMsg = "ELF32 obje formati 64-bit Addr64 relocation desteklemiyor: " + r.symbolName;
                    return false;
                }
                if (r.offset + 4 <= secBytes.size()) {
                    std::memcpy(secBytes.data() + r.offset, &implicitAddend, 4);
                }
                Elf32_Rel rel{};
                rel.r_offset = r.offset;
                rel.r_info = (it->second << 8) | (rType & 0xFF);
                secRels[i].push_back(rel);
            }
            uint64_t off = 0;
            appendBlobAligned(image, secBytes.data(), secBytes.size(), 16, off);
            sh.sh_offset = static_cast<uint32_t>(off);
            sh.sh_size = static_cast<uint32_t>(secBytes.size());
        }
        shdrs.push_back(sh);
    }

    // .note.GNU-stack
    {
        Elf32_Shdr sh{};
        sh.sh_name = addElfString(shstrtab, ".note.GNU-stack");
        sh.sh_type = SHT_PROGBITS;
        sh.sh_flags = 0;
        sh.sh_offset = static_cast<uint32_t>(image.size());
        sh.sh_size = 0;
        sh.sh_addralign = 1;
        shdrs.push_back(sh);
    }

    const uint32_t finalSymtabShndx   = static_cast<uint32_t>(shdrs.size());
    const uint32_t finalStrtabShndx   = finalSymtabShndx + 1;
    const uint32_t finalShstrtabShndx = finalSymtabShndx + 2;

    // .symtab
    {
        uint64_t off = 0;
        appendBlobAligned(image, symtab.data(), symtab.size() * sizeof(Elf32_Sym), 4, off);
        Elf32_Shdr sh{};
        sh.sh_name = addElfString(shstrtab, ".symtab");
        sh.sh_type = SHT_SYMTAB;
        sh.sh_offset = static_cast<uint32_t>(off);
        sh.sh_size = static_cast<uint32_t>(symtab.size() * sizeof(Elf32_Sym));
        sh.sh_link = finalStrtabShndx;
        sh.sh_info = firstGlobalIndex;
        sh.sh_addralign = 4;
        sh.sh_entsize = sizeof(Elf32_Sym);
        shdrs.push_back(sh);
    }

    // .strtab
    {
        uint64_t off = 0;
        appendBlobAligned(image, strtab.data(), strtab.size(), 1, off);
        Elf32_Shdr sh{};
        sh.sh_name = addElfString(shstrtab, ".strtab");
        sh.sh_type = SHT_STRTAB;
        sh.sh_offset = static_cast<uint32_t>(off);
        sh.sh_size = static_cast<uint32_t>(strtab.size());
        sh.sh_addralign = 1;
        shdrs.push_back(sh);
    }

    // .rel.<section> isimleri
    std::vector<uint32_t> relNameOffs(activeSecs.size(), 0);
    for (size_t i = 0; i < activeSecs.size(); ++i) {
        if (!secRels[i].empty()) {
            relNameOffs[i] = addElfString(shstrtab, ".rel" + activeSecs[i]->name);
        }
    }
    const uint32_t shstrtabNameOff = addElfString(shstrtab, ".shstrtab");

    // .shstrtab
    {
        uint64_t off = 0;
        appendBlobAligned(image, shstrtab.data(), shstrtab.size(), 1, off);
        Elf32_Shdr sh{};
        sh.sh_name = shstrtabNameOff;
        sh.sh_type = SHT_STRTAB;
        sh.sh_offset = static_cast<uint32_t>(off);
        sh.sh_size = static_cast<uint32_t>(shstrtab.size());
        sh.sh_addralign = 1;
        shdrs.push_back(sh);
    }

    // .rel.<section>
    for (size_t i = 0; i < activeSecs.size(); ++i) {
        if (secRels[i].empty()) continue;
        uint64_t off = 0;
        appendBlobAligned(image, secRels[i].data(), secRels[i].size() * sizeof(Elf32_Rel), 4, off);
        Elf32_Shdr sh{};
        sh.sh_name = relNameOffs[i];
        sh.sh_type = SHT_REL;
        sh.sh_offset = static_cast<uint32_t>(off);
        sh.sh_size = static_cast<uint32_t>(secRels[i].size() * sizeof(Elf32_Rel));
        sh.sh_link = finalSymtabShndx;
        sh.sh_info = static_cast<uint32_t>(i + 1);
        sh.sh_addralign = 4;
        sh.sh_entsize = sizeof(Elf32_Rel);
        shdrs.push_back(sh);
    }

    // Section Header Table
    uint64_t shoff = 0;
    appendBlobAligned(image, shdrs.data(), shdrs.size() * sizeof(Elf32_Shdr), 4, shoff);

    // ELF32 Header
    Elf32_Ehdr eh{};
    eh.e_ident[0] = 0x7F; eh.e_ident[1] = 'E'; eh.e_ident[2] = 'L'; eh.e_ident[3] = 'F';
    eh.e_ident[4] = 1; // ELFCLASS32
    eh.e_ident[5] = 1; // ELFDATA2LSB
    eh.e_ident[6] = 1; // EV_CURRENT
    eh.e_type      = ET_REL;
    eh.e_machine   = EM_386;
    eh.e_version   = 1;
    eh.e_entry     = 0;
    eh.e_phoff     = 0;
    eh.e_shoff     = static_cast<uint32_t>(shoff);
    eh.e_flags     = 0;
    eh.e_ehsize    = sizeof(Elf32_Ehdr);
    eh.e_phentsize = 0;
    eh.e_phnum     = 0;
    eh.e_shentsize = sizeof(Elf32_Shdr);
    eh.e_shnum     = static_cast<uint16_t>(shdrs.size());
    eh.e_shstrndx  = static_cast<uint16_t>(finalShstrtabShndx);
    std::memcpy(image.data(), &eh, sizeof(eh));

    std::ofstream out(path, std::ios::binary);
    if (!out) {
        errorMsg = "ELF32 obje dosyasi olusturulamadi: " + path;
        return false;
    }
    out.write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
    return out.good();
}

} // namespace zasm
