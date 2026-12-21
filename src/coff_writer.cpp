#include "coff_writer.h"
#include <cstring>
#include <fstream>
#include <unordered_map>
#include <vector>

namespace zasm {

#pragma pack(push, 1)
struct CoffFileHeader {
    uint16_t machine;              // 0x8664 = AMD64
    uint16_t numberOfSections;
    uint32_t timeDateStamp;
    uint32_t pointerToSymbolTable;
    uint32_t numberOfSymbols;
    uint16_t sizeOfOptionalHeader; // 0 for object files
    uint16_t characteristics;
};

struct CoffSectionHeader {
    char name[8];
    uint32_t virtualSize;          // 0 for COFF obj
    uint32_t virtualAddress;       // 0 for COFF obj
    uint32_t sizeOfRawData;
    uint32_t pointerToRawData;
    uint32_t pointerToRelocations;
    uint32_t pointerToLinenumbers;
    uint16_t numberOfRelocations;
    uint16_t numberOfLinenumbers;
    uint32_t characteristics;
};

struct CoffRelocation {
    uint32_t virtualAddress;
    uint32_t symbolTableIndex;
    uint16_t type;
};

struct CoffSymbol {
    union {
        char shortName[8];
        struct {
            uint32_t zeroes;
            uint32_t offset;
        } longName;
    } name;
    uint32_t value;
    int16_t sectionNumber; // 1-based, 0 = undef, -1 = absolute
    uint16_t type;
    uint8_t storageClass;  // 2 = EXTERNAL, 3 = STATIC
    uint8_t numberOfAuxSymbols;
};
#pragma pack(pop)

// COFF section characteristics
static constexpr uint32_t SCN_CNT_CODE               = 0x00000020;
static constexpr uint32_t SCN_CNT_INITIALIZED_DATA   = 0x00000040;
static constexpr uint32_t SCN_CNT_UNINITIALIZED_DATA = 0x00000080;
static constexpr uint32_t SCN_ALIGN_16BYTES          = 0x00500000;
static constexpr uint32_t SCN_MEM_EXECUTE            = 0x20000000;
static constexpr uint32_t SCN_MEM_READ               = 0x40000000;
static constexpr uint32_t SCN_MEM_WRITE              = 0x80000000;

static constexpr uint8_t SYM_CLASS_EXTERNAL = 2;
static constexpr uint8_t SYM_CLASS_STATIC   = 3;

static uint32_t addStringToTable(std::vector<char>& strTable, const std::string& s) {
    if (strTable.empty()) {
        // Reserve 4-byte total size field
        strTable.resize(4, 0);
    }
    uint32_t offset = static_cast<uint32_t>(strTable.size());
    strTable.insert(strTable.end(), s.begin(), s.end());
    strTable.push_back('\0');
    return offset;
}

static void fillCoffName(char dest[8], const std::string& s) {
    std::memset(dest, 0, 8);
    size_t n = s.size() < 8 ? s.size() : 8;
    std::memcpy(dest, s.data(), n);
}

bool CoffWriter::write(const std::string& path, const AssembleResult& result, std::string& errorMsg) {
    // Filter out completely empty sections except .text
    std::vector<const SectionData*> activeSecs;
    std::unordered_map<std::string, int16_t> secNumberMap;

    for (const auto& s : result.sections) {
        bool hasContent = !s.bytes.empty() || s.bssSize > 0 || !s.relocs.empty();
        if (!hasContent && s.name != ".text") continue;
        activeSecs.push_back(&s);
        secNumberMap[s.name] = static_cast<int16_t>(activeSecs.size());
    }

    std::vector<CoffSymbol> coffSymbols;
    std::vector<char> strTable;
    strTable.resize(4, 0);
    std::unordered_map<std::string, uint32_t> symIndexMap;

    // Emit section symbols first (so relocations to section names work)
    for (size_t i = 0; i < activeSecs.size(); ++i) {
        const auto* sec = activeSecs[i];
        CoffSymbol sym{};
        fillCoffName(sym.name.shortName, sec->name);
        sym.value = 0;
        sym.sectionNumber = static_cast<int16_t>(i + 1);
        sym.type = 0;
        sym.storageClass = SYM_CLASS_STATIC;
        sym.numberOfAuxSymbols = 0;
        symIndexMap[sec->name] = static_cast<uint32_t>(coffSymbols.size());
        coffSymbols.push_back(sym);
    }

    // Emit user symbols
    for (const auto& s : result.symbols) {
        if (s.isAbsolute) continue;
        if (!s.defined && !s.isExtern) continue;

        CoffSymbol sym{};
        if (s.name.size() <= 8) {
            fillCoffName(sym.name.shortName, s.name);
        } else {
            sym.name.longName.zeroes = 0;
            sym.name.longName.offset = addStringToTable(strTable, s.name);
        }
        sym.value = static_cast<uint32_t>(s.offset);
        if (s.isExtern || !s.defined) {
            sym.sectionNumber = 0; // IMAGE_SYM_UNDEFINED
            sym.storageClass = SYM_CLASS_EXTERNAL;
        } else {
            auto it = secNumberMap.find(s.sectionName);
            if (it == secNumberMap.end()) {
                errorMsg = "COFF sembolu icin bolum bulunamadi: " + s.sectionName + " (" + s.name + ")";
                return false;
            }
            sym.sectionNumber = it->second;
            sym.storageClass = s.isGlobal ? SYM_CLASS_EXTERNAL : SYM_CLASS_STATIC;
        }
        // Mark functions in .text with type 0x20
        if (s.sectionName == ".text" && s.isGlobal) {
            sym.type = 0x20;
        }
        symIndexMap[s.name] = static_cast<uint32_t>(coffSymbols.size());
        coffSymbols.push_back(sym);
    }

    // Build section headers and compute file offsets
    std::vector<CoffSectionHeader> secHeaders(activeSecs.size());
    std::vector<std::vector<CoffRelocation>> secRelocs(activeSecs.size());

    uint32_t curOffset = static_cast<uint32_t>(sizeof(CoffFileHeader) + activeSecs.size() * sizeof(CoffSectionHeader));

    for (size_t i = 0; i < activeSecs.size(); ++i) {
        const auto* sec = activeSecs[i];
        CoffSectionHeader& sh = secHeaders[i];
        std::memset(&sh, 0, sizeof(sh));
        fillCoffName(sh.name, sec->name);

        if (sec->kind == SectionKind::Bss) {
            sh.sizeOfRawData = sec->bssSize;
            sh.pointerToRawData = 0;
            sh.characteristics = SCN_CNT_UNINITIALIZED_DATA | SCN_ALIGN_16BYTES | SCN_MEM_READ | SCN_MEM_WRITE;
        } else {
            sh.sizeOfRawData = static_cast<uint32_t>(sec->bytes.size());
            sh.pointerToRawData = sh.sizeOfRawData > 0 ? curOffset : 0;
            curOffset += sh.sizeOfRawData;
            if (sec->kind == SectionKind::Text) {
                sh.characteristics = SCN_CNT_CODE | SCN_ALIGN_16BYTES | SCN_MEM_EXECUTE | SCN_MEM_READ;
            } else if (sec->kind == SectionKind::Rdata) {
                sh.characteristics = SCN_CNT_INITIALIZED_DATA | SCN_ALIGN_16BYTES | SCN_MEM_READ;
            } else {
                sh.characteristics = SCN_CNT_INITIALIZED_DATA | SCN_ALIGN_16BYTES | SCN_MEM_READ | SCN_MEM_WRITE;
            }
        }

        // Convert relocations
        for (const auto& r : sec->relocs) {
            auto it = symIndexMap.find(r.symbolName);
            if (it == symIndexMap.end()) {
                errorMsg = "COFF relocation icin sembol bulunamadi: " + r.symbolName;
                return false;
            }
            CoffRelocation cr{};
            cr.virtualAddress = r.offset;
            cr.symbolTableIndex = it->second;
            cr.type = static_cast<uint16_t>(r.type);
            secRelocs[i].push_back(cr);
        }

        if (secRelocs[i].size() > 0xFFFF) {
            errorMsg = "COFF bolumunde 65535'ten fazla relocation desteklenmiyor: " + sec->name;
            return false;
        }
        sh.numberOfRelocations = static_cast<uint16_t>(secRelocs[i].size());
        if (sh.numberOfRelocations > 0) {
            sh.pointerToRelocations = curOffset;
            curOffset += static_cast<uint32_t>(secRelocs[i].size() * sizeof(CoffRelocation));
        }
    }

    CoffFileHeader fh{};
    fh.machine = 0x8664; // AMD64
    fh.numberOfSections = static_cast<uint16_t>(activeSecs.size());
    fh.timeDateStamp = 0;
    fh.pointerToSymbolTable = curOffset;
    fh.numberOfSymbols = static_cast<uint32_t>(coffSymbols.size());
    fh.sizeOfOptionalHeader = 0;
    fh.characteristics = 0;

    // Write string table total size
    uint32_t strTableSize = static_cast<uint32_t>(strTable.size());
    std::memcpy(strTable.data(), &strTableSize, 4);

    std::ofstream out(path, std::ios::binary);
    if (!out) {
        errorMsg = "Cikti dosyasi acilamadi: " + path;
        return false;
    }

    out.write(reinterpret_cast<const char*>(&fh), sizeof(fh));
    if (!secHeaders.empty()) {
        out.write(reinterpret_cast<const char*>(secHeaders.data()),
                  static_cast<std::streamsize>(secHeaders.size() * sizeof(CoffSectionHeader)));
    }

    for (size_t i = 0; i < activeSecs.size(); ++i) {
        const auto* sec = activeSecs[i];
        if (sec->kind != SectionKind::Bss && !sec->bytes.empty()) {
            std::vector<uint8_t> secBytes = sec->bytes;
            for (const auto& r : sec->relocs) {
                if (r.type == Relocation::Type::Rel32 ||
                    r.type == Relocation::Type::Addr32NB) {
                    if (r.offset + 4 <= secBytes.size()) {
                        int32_t addend32 = static_cast<int32_t>(r.addend);
                        std::memcpy(secBytes.data() + r.offset, &addend32, 4);
                    }
                } else if (r.type == Relocation::Type::Addr64) {
                    if (r.offset + 8 <= secBytes.size()) {
                        int64_t addend64 = r.addend;
                        std::memcpy(secBytes.data() + r.offset, &addend64, 8);
                    }
                }
            }
            out.write(reinterpret_cast<const char*>(secBytes.data()),
                      static_cast<std::streamsize>(secBytes.size()));
        }
        if (!secRelocs[i].empty()) {
            out.write(reinterpret_cast<const char*>(secRelocs[i].data()),
                      static_cast<std::streamsize>(secRelocs[i].size() * sizeof(CoffRelocation)));
        }
    }

    if (!coffSymbols.empty()) {
        out.write(reinterpret_cast<const char*>(coffSymbols.data()),
                  static_cast<std::streamsize>(coffSymbols.size() * sizeof(CoffSymbol)));
    }
    out.write(strTable.data(), static_cast<std::streamsize>(strTable.size()));

    return out.good();
}

} // namespace zasm
