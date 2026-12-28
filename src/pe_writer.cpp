#include "pe_writer.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <map>
#include <unordered_map>
#include <vector>

namespace zasm {

static constexpr uint64_t IMAGE_BASE = 0x140000000ULL;
static constexpr uint32_t SECTION_ALIGN = 0x1000;
static constexpr uint32_t FILE_ALIGN = 0x200;

static uint32_t alignUp(uint32_t val, uint32_t align) {
    return (val + align - 1) & ~(align - 1);
}

static void putU16(std::vector<uint8_t>& b, size_t off, uint16_t v) {
    std::memcpy(&b[off], &v, 2);
}

static void putU32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
    std::memcpy(&b[off], &v, 4);
}

static void putU64(std::vector<uint8_t>& b, size_t off, uint64_t v) {
    std::memcpy(&b[off], &v, 8);
}

static std::string toLowerCopy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

static std::string guessImportDll(const std::string& funcName) {
    static const std::unordered_map<std::string, std::string> map = {
        // user32.dll
        {"MessageBoxA", "user32.dll"},
        {"MessageBoxW", "user32.dll"},
        {"wsprintfA", "user32.dll"},
        {"wsprintfW", "user32.dll"},
        {"GetAsyncKeyState", "user32.dll"},
        {"ShowWindow", "user32.dll"},
        {"CreateWindowExA", "user32.dll"},
        {"CreateWindowExW", "user32.dll"},
        {"DefWindowProcA", "user32.dll"},
        {"DefWindowProcW", "user32.dll"},
        {"RegisterClassExA", "user32.dll"},
        {"RegisterClassExW", "user32.dll"},
        {"GetMessageA", "user32.dll"},
        {"TranslateMessage", "user32.dll"},
        {"DispatchMessageA", "user32.dll"},
        {"PostQuitMessage", "user32.dll"},
        {"BeginPaint", "user32.dll"},
        {"EndPaint", "user32.dll"},
        {"DrawTextA", "user32.dll"},
        {"UpdateWindow", "user32.dll"},
        {"GetSystemMetrics", "user32.dll"},
        {"LoadCursorA", "user32.dll"},
        {"LoadCursorW", "user32.dll"},
        {"SetCursor", "user32.dll"},
        {"AdjustWindowRectEx", "user32.dll"},
        {"InvalidateRect", "user32.dll"},
        {"SetCapture", "user32.dll"},
        {"ReleaseCapture", "user32.dll"},
        {"SetTimer", "user32.dll"},
        {"KillTimer", "user32.dll"},
        {"GetClientRect", "user32.dll"},
        {"FillRect", "user32.dll"},
        // gdi32.dll
        {"CreateCompatibleDC", "gdi32.dll"},
        {"CreateCompatibleBitmap", "gdi32.dll"},
        {"SelectObject", "gdi32.dll"},
        {"DeleteObject", "gdi32.dll"},
        {"DeleteDC", "gdi32.dll"},
        {"BitBlt", "gdi32.dll"},
        {"CreateSolidBrush", "gdi32.dll"},
        {"CreatePen", "gdi32.dll"},
        {"GetStockObject", "gdi32.dll"},
        {"CreateFontA", "gdi32.dll"},
        {"CreateFontW", "gdi32.dll"},
        {"SetBkMode", "gdi32.dll"},
        {"SetTextColor", "gdi32.dll"},
        {"RoundRect", "gdi32.dll"},
        {"Ellipse", "gdi32.dll"},
        {"Polygon", "gdi32.dll"},
        {"MoveToEx", "gdi32.dll"},
        {"LineTo", "gdi32.dll"},
        // winmm.dll
        {"waveOutOpen", "winmm.dll"},
        {"waveOutPrepareHeader", "winmm.dll"},
        {"waveOutWrite", "winmm.dll"},
        {"waveOutUnprepareHeader", "winmm.dll"},
        {"waveOutPause", "winmm.dll"},
        {"waveOutRestart", "winmm.dll"},
        {"waveOutReset", "winmm.dll"},
        {"waveOutClose", "winmm.dll"},
        {"waveOutSetVolume", "winmm.dll"},
        // comdlg32.dll
        {"GetOpenFileNameA", "comdlg32.dll"},
        {"GetOpenFileNameW", "comdlg32.dll"},
        {"GetSaveFileNameA", "comdlg32.dll"},
        {"GetSaveFileNameW", "comdlg32.dll"},
        // shell32.dll
        {"DragAcceptFiles", "shell32.dll"},
        {"DragQueryFileA", "shell32.dll"},
        {"DragQueryFileW", "shell32.dll"},
        {"DragFinish", "shell32.dll"},
        {"ShellExecuteA", "shell32.dll"},
        {"ShellExecuteW", "shell32.dll"},
        // msvcrt.dll
        {"printf", "msvcrt.dll"},
        {"puts", "msvcrt.dll"},
        {"putchar", "msvcrt.dll"},
        {"getchar", "msvcrt.dll"},
        {"scanf", "msvcrt.dll"},
        {"malloc", "msvcrt.dll"},
        {"free", "msvcrt.dll"},
        {"calloc", "msvcrt.dll"},
        {"realloc", "msvcrt.dll"},
        {"strlen", "msvcrt.dll"},
        {"strcpy", "msvcrt.dll"},
        {"strcmp", "msvcrt.dll"},
        {"memcpy", "msvcrt.dll"},
        {"memset", "msvcrt.dll"},
        {"exit", "msvcrt.dll"},
        {"atoi", "msvcrt.dll"},
        {"atof", "msvcrt.dll"},
        {"fopen", "msvcrt.dll"},
        {"fclose", "msvcrt.dll"},
        {"fread", "msvcrt.dll"},
        {"fwrite", "msvcrt.dll"},
    };
    auto it = map.find(funcName);
    if (it != map.end()) return it->second;
    return "kernel32.dll";
}

static constexpr uint16_t IMAGE_REL_BASED_DIR64 = 10;

static std::vector<uint8_t> buildBaseRelocSection(const std::vector<uint32_t>& rvas) {
    if (rvas.empty()) return {};
    std::map<uint32_t, std::vector<uint16_t>> blocks;
    for (uint32_t rva : rvas) {
        uint32_t pageRva = rva & ~0xFFFu;
        uint16_t pageOff = static_cast<uint16_t>(rva & 0xFFFu);
        blocks[pageRva].push_back(static_cast<uint16_t>((IMAGE_REL_BASED_DIR64 << 12) | pageOff));
    }
    std::vector<uint8_t> relocBytes;
    for (auto& kv : blocks) {
        auto& entries = kv.second;
        if (entries.size() % 2 != 0) entries.push_back(0);
        uint32_t blockSize = static_cast<uint32_t>(8 + entries.size() * 2);
        size_t base = relocBytes.size();
        relocBytes.resize(base + blockSize, 0);
        putU32(relocBytes, base + 0, kv.first);
        putU32(relocBytes, base + 4, blockSize);
        for (size_t i = 0; i < entries.size(); ++i) {
            putU16(relocBytes, base + 8 + i * 2, entries[i]);
        }
    }
    return relocBytes;
}

#pragma pack(push, 1)
struct PeSectionHeader {
    char name[8];
    uint32_t virtualSize;
    uint32_t virtualAddress;
    uint32_t sizeOfRawData;
    uint32_t pointerToRawData;
    uint32_t pointerToRelocations;
    uint32_t pointerToLinenumbers;
    uint16_t numberOfRelocations;
    uint16_t numberOfLinenumbers;
    uint32_t characteristics;
};
#pragma pack(pop)

// Builds a multi-DLL .idata section
static void buildIdata(
    const std::map<std::string, std::vector<std::string>>& dllImports,
    uint32_t idataRva,
    std::vector<uint8_t>& idataBytes,
    std::unordered_map<std::string, uint32_t>& iatRvaMap,
    uint32_t& idataDescSize,
    uint32_t& iatDirOffset,
    uint32_t& iatDirSize) {
    if (dllImports.empty()) {
        idataDescSize = 0;
        iatDirOffset = 0;
        iatDirSize = 0;
        return;
    }

    const uint32_t numDlls = static_cast<uint32_t>(dllImports.size());
    idataDescSize = (numDlls + 1) * 20; // null-terminated IMAGE_IMPORT_DESCRIPTOR array

    uint32_t totalThunks = 0;
    for (const auto& kv : dllImports) {
        totalThunks += static_cast<uint32_t>(kv.second.size() + 1);
    }
    const uint32_t thunkRegionSize = totalThunks * 8;

    const uint32_t iltBase = idataDescSize;
    const uint32_t iatBase = iltBase + thunkRegionSize;
    iatDirOffset = iatBase;
    iatDirSize = thunkRegionSize;

    uint32_t strCursor = iatBase + thunkRegionSize;

    struct DllLayout {
        std::string dllName;
        uint32_t dllNameOff = 0;
        uint32_t iltOff = 0;
        uint32_t iatOff = 0;
        std::vector<std::pair<std::string, uint32_t>> funcs; // name, hintOff
    };

    std::vector<DllLayout> layouts;
    uint32_t thunkCursor = 0;

    for (const auto& kv : dllImports) {
        DllLayout dl;
        dl.dllName = kv.first;
        dl.iltOff = iltBase + thunkCursor * 8;
        dl.iatOff = iatBase + thunkCursor * 8;
        dl.dllNameOff = strCursor;
        strCursor += static_cast<uint32_t>(dl.dllName.size() + 1);
        if (strCursor % 2 != 0) strCursor++;

        for (const auto& fn : kv.second) {
            dl.funcs.push_back({fn, strCursor});
            strCursor += 2 + static_cast<uint32_t>(fn.size() + 1);
            if (strCursor % 2 != 0) strCursor++;
        }

        thunkCursor += static_cast<uint32_t>(kv.second.size() + 1);
        layouts.push_back(std::move(dl));
    }

    idataBytes.assign(strCursor, 0);

    for (size_t d = 0; d < layouts.size(); ++d) {
        const auto& dl = layouts[d];
        size_t descOff = d * 20;
        putU32(idataBytes, descOff + 0, idataRva + dl.iltOff);      // OriginalFirstThunk
        putU32(idataBytes, descOff + 4, 0);                         // TimeDateStamp
        putU32(idataBytes, descOff + 8, 0);                         // ForwarderChain
        putU32(idataBytes, descOff + 12, idataRva + dl.dllNameOff); // Name
        putU32(idataBytes, descOff + 16, idataRva + dl.iatOff);     // FirstThunk

        std::memcpy(&idataBytes[dl.dllNameOff], dl.dllName.c_str(), dl.dllName.size());

        for (size_t i = 0; i < dl.funcs.size(); ++i) {
            const std::string& fn = dl.funcs[i].first;
            uint32_t hintOff = dl.funcs[i].second;
            uint64_t entry = static_cast<uint64_t>(idataRva + hintOff);
            putU64(idataBytes, dl.iltOff + i * 8, entry);
            putU64(idataBytes, dl.iatOff + i * 8, entry);
            putU16(idataBytes, hintOff, 0);
            std::memcpy(&idataBytes[hintOff + 2], fn.c_str(), fn.size());
            iatRvaMap[fn] = idataRva + dl.iatOff + static_cast<uint32_t>(i * 8);
        }
    }
}

bool PeWriter::write(
    const std::string& path,
    const AssembleResult& result,
    std::string& errorMsg,
    PeSubsystem subsystem,
    const std::string& entryOverride) {

    std::vector<SectionData> secs;
    for (const auto& s : result.sections) {
        bool hasContent = !s.bytes.empty() || s.bssSize > 0 || !s.relocs.empty();
        if (!hasContent && s.name != ".text") continue;
        secs.push_back(s);
    }

    SectionData* textSec = nullptr;
    for (auto& s : secs) {
        if (s.kind == SectionKind::Text) { textSec = &s; break; }
    }
    if (!textSec) {
        errorMsg = "PE cikti icin .text bolumu bulunamadi.";
        return false;
    }

    // Group referenced extern symbols by DLL name
    std::map<std::string, std::vector<std::string>> dllImports;
    std::vector<std::string> allImports;

    auto addImport = [&](const Symbol& sym) {
        if (std::find(allImports.begin(), allImports.end(), sym.name) != allImports.end()) return;
        allImports.push_back(sym.name);
        std::string dll = sym.importDll.empty() ? guessImportDll(sym.name) : toLowerCopy(sym.importDll);
        if (dll.find('.') == std::string::npos) dll += ".dll";
        dllImports[dll].push_back(sym.name);
    };

    for (const auto& s : secs) {
        for (const auto& r : s.relocs) {
            const Symbol* sym = result.findSymbol(r.symbolName);
            if (sym && (sym->isExtern || !sym->defined)) {
                addImport(*sym);
            } else if (!sym && !result.findSection(r.symbolName)) {
                errorMsg = "Tanimsiz sembol: " + r.symbolName;
                return false;
            }
        }
    }

    // Generate 6-byte import thunks `jmp qword ptr [rip + iat]` at end of .text
    std::unordered_map<std::string, uint32_t> importThunkTextOffset;
    if (!allImports.empty()) {
        for (const auto& fn : allImports) {
            importThunkTextOffset[fn] = static_cast<uint32_t>(textSec->bytes.size());
            textSec->bytes.push_back(0xFF);
            textSec->bytes.push_back(0x25);
            textSec->bytes.push_back(0x00);
            textSec->bytes.push_back(0x00);
            textSec->bytes.push_back(0x00);
            textSec->bytes.push_back(0x00);
        }
    }

    bool hasReloc = false;
    for (const auto& s : secs) {
        for (const auto& r : s.relocs) {
            if (r.type == Relocation::Type::Addr64) { hasReloc = true; break; }
        }
        if (hasReloc) break;
    }

    const bool hasIdata = !dllImports.empty();
    const uint32_t numSections = static_cast<uint32_t>(secs.size() + (hasIdata ? 1 : 0) + (hasReloc ? 1 : 0));

    const uint32_t dosHeaderSize = 0x80;
    const uint32_t peSigSize = 4;
    const uint32_t coffHeaderSize = 20;
    const uint32_t optHeaderSize = 240;
    const uint32_t secHeadersOff = dosHeaderSize + peSigSize + coffHeaderSize + optHeaderSize;
    const uint32_t sizeOfHeaders = alignUp(secHeadersOff + numSections * 40, FILE_ALIGN);

    uint32_t curRva = SECTION_ALIGN;
    uint32_t curFileOff = sizeOfHeaders;

    std::unordered_map<std::string, uint32_t> secRvaMap;
    std::vector<PeSectionHeader> peSecHeaders(numSections);

    for (size_t i = 0; i < secs.size(); ++i) {
        auto& s = secs[i];
        s.virtualAddress = curRva;
        secRvaMap[s.name] = curRva;

        PeSectionHeader& sh = peSecHeaders[i];
        std::memset(&sh, 0, sizeof(sh));
        std::memcpy(sh.name, s.name.data(), std::min<size_t>(s.name.size(), 8));

        if (s.kind == SectionKind::Bss) {
            sh.virtualSize = s.bssSize;
            sh.virtualAddress = curRva;
            sh.sizeOfRawData = 0;
            sh.pointerToRawData = 0;
            sh.characteristics = 0xC0000080;
            curRva += alignUp(s.bssSize > 0 ? s.bssSize : 1, SECTION_ALIGN);
        } else {
            uint32_t vsz = static_cast<uint32_t>(s.bytes.size());
            uint32_t rsz = alignUp(vsz > 0 ? vsz : 1, FILE_ALIGN);
            sh.virtualSize = vsz;
            sh.virtualAddress = curRva;
            sh.sizeOfRawData = rsz;
            sh.pointerToRawData = curFileOff;
            if (s.kind == SectionKind::Text) sh.characteristics = 0x60000020;
            else if (s.kind == SectionKind::Rdata) sh.characteristics = 0x40000040;
            else sh.characteristics = 0xC0000040;
            curRva += alignUp(vsz > 0 ? vsz : 1, SECTION_ALIGN);
            curFileOff += rsz;
        }
    }

    std::vector<uint8_t> idataBytes;
    std::unordered_map<std::string, uint32_t> iatRvaMap;
    uint32_t idataRva = 0;
    uint32_t idataDescSize = 0;
    uint32_t iatDirOff = 0;
    uint32_t iatDirSize = 0;
    if (hasIdata) {
        idataRva = curRva;
        buildIdata(dllImports, idataRva, idataBytes, iatRvaMap, idataDescSize, iatDirOff, iatDirSize);
        uint32_t vsz = static_cast<uint32_t>(idataBytes.size());
        uint32_t rsz = alignUp(vsz, FILE_ALIGN);
        PeSectionHeader& sh = peSecHeaders[secs.size()];
        std::memset(&sh, 0, sizeof(sh));
        std::memcpy(sh.name, ".idata", 6);
        sh.virtualSize = vsz;
        sh.virtualAddress = curRva;
        sh.sizeOfRawData = rsz;
        sh.pointerToRawData = curFileOff;
        sh.characteristics = 0xC0000040;
        curRva += alignUp(vsz, SECTION_ALIGN);
        curFileOff += rsz;
    }

    // Patch import thunks
    for (const auto& kv : importThunkTextOffset) {
        uint32_t thunkOff = kv.second;
        uint32_t targetIatRva = iatRvaMap[kv.first];
        uint32_t nextRipRva = textSec->virtualAddress + thunkOff + 6;
        int32_t disp = static_cast<int32_t>(targetIatRva - nextRipRva);
        putU32(textSec->bytes, thunkOff + 2, static_cast<uint32_t>(disp));
    }

    // Resolve relocations (fail cleanly on unresolved symbol)
    auto resolveSymbolRva = [&](const std::string& name, uint32_t& outRva) -> bool {
        const Symbol* sym = result.findSymbol(name);
        if (sym && (sym->isExtern || !sym->defined)) {
            auto it = importThunkTextOffset.find(sym->name);
            if (it == importThunkTextOffset.end()) return false;
            outRva = textSec->virtualAddress + it->second;
            return true;
        }
        if (sym && sym->defined && !sym->isExtern && !sym->isAbsolute) {
            auto sit = secRvaMap.find(sym->sectionName);
            if (sit == secRvaMap.end()) return false;
            outRva = sit->second + static_cast<uint32_t>(sym->offset);
            return true;
        }
        auto it = secRvaMap.find(name);
        if (it != secRvaMap.end()) {
            outRva = it->second;
            return true;
        }
        return false;
    };

    std::vector<uint32_t> dir64RelocRvas;
    for (auto& s : secs) {
        for (const auto& r : s.relocs) {
            uint32_t symRva = 0;
            if (!resolveSymbolRva(r.symbolName, symRva)) {
                errorMsg = "Cozumlenemeyen sembol (PE relocation): " + r.symbolName;
                return false;
            }
            uint32_t patchRva = s.virtualAddress + r.offset;
            if (r.type == Relocation::Type::Rel32) {
                if (r.offset + 4 > s.bytes.size()) continue;
                int64_t diff = (static_cast<int64_t>(symRva) + r.addend) - static_cast<int64_t>(patchRva + 4);
                putU32(s.bytes, r.offset, static_cast<uint32_t>(static_cast<int32_t>(diff)));
            } else if (r.type == Relocation::Type::Addr64) {
                if (r.offset + 8 > s.bytes.size()) continue;
                uint64_t va = IMAGE_BASE + symRva + r.addend;
                putU64(s.bytes, r.offset, va);
                dir64RelocRvas.push_back(patchRva);
            } else if (r.type == Relocation::Type::Addr32NB) {
                if (r.offset + 4 > s.bytes.size()) continue;
                uint32_t val = static_cast<uint32_t>(symRva + r.addend);
                putU32(s.bytes, r.offset, val);
            }
        }
    }

    std::vector<uint8_t> relocBytes;
    uint32_t relocRva = 0;
    if (hasReloc) {
        relocRva = curRva;
        relocBytes = buildBaseRelocSection(dir64RelocRvas);
        uint32_t vsz = static_cast<uint32_t>(relocBytes.size());
        uint32_t rsz = alignUp(vsz > 0 ? vsz : 1, FILE_ALIGN);
        PeSectionHeader& sh = peSecHeaders.back();
        std::memset(&sh, 0, sizeof(sh));
        std::memcpy(sh.name, ".reloc", 6);
        sh.virtualSize = vsz;
        sh.virtualAddress = curRva;
        sh.sizeOfRawData = rsz;
        sh.pointerToRawData = curFileOff;
        sh.characteristics = 0x42000040; // READ | DISCARDABLE | INITIALIZED_DATA
        curRva += alignUp(vsz > 0 ? vsz : 1, SECTION_ALIGN);
        curFileOff += rsz;
    }

    const uint32_t sizeOfImage = curRva;

    // Determine entry point RVA
    uint32_t entryRva = textSec->virtualAddress;
    std::string epName = !entryOverride.empty() ? entryOverride : result.entryPoint;
    if (!epName.empty()) {
        const Symbol* ep = result.findSymbol(epName);
        if (ep && ep->defined && !ep->isExtern && !ep->isAbsolute) {
            auto sit = secRvaMap.find(ep->sectionName);
            if (sit != secRvaMap.end()) entryRva = sit->second + static_cast<uint32_t>(ep->offset);
        } else if (!entryOverride.empty()) {
            errorMsg = "Belirtilen giris noktasi (entry) bulunamadi: " + entryOverride;
            return false;
        }
    } else if (const Symbol* ep = result.findSymbol("_start")) {
        if (ep->defined && !ep->isExtern && !ep->isAbsolute) {
            auto sit = secRvaMap.find(ep->sectionName);
            if (sit != secRvaMap.end()) entryRva = sit->second + static_cast<uint32_t>(ep->offset);
        }
    } else if (const Symbol* ep = result.findSymbol("main")) {
        if (ep->defined && !ep->isExtern && !ep->isAbsolute) {
            auto sit = secRvaMap.find(ep->sectionName);
            if (sit != secRvaMap.end()) entryRva = sit->second + static_cast<uint32_t>(ep->offset);
        }
    } else if (const Symbol* ep = result.findSymbol("WinMain")) {
        if (ep->defined && !ep->isExtern && !ep->isAbsolute) {
            auto sit = secRvaMap.find(ep->sectionName);
            if (sit != secRvaMap.end()) entryRva = sit->second + static_cast<uint32_t>(ep->offset);
        }
    }

    std::vector<uint8_t> headers(sizeOfHeaders, 0);
    headers[0] = 'M';
    headers[1] = 'Z';
    putU32(headers, 0x3C, dosHeaderSize);

    size_t p = dosHeaderSize;
    headers[p] = 'P'; headers[p + 1] = 'E';
    p += 4;

    putU16(headers, p + 0, 0x8664);
    putU16(headers, p + 2, static_cast<uint16_t>(numSections));
    putU16(headers, p + 16, static_cast<uint16_t>(optHeaderSize));
    putU16(headers, p + 18, 0x0022);
    p += 20;

    putU16(headers, p + 0, 0x020B);
    headers[p + 2] = 14;
    putU32(headers, p + 4, alignUp(static_cast<uint32_t>(textSec->bytes.size()), FILE_ALIGN));
    putU32(headers, p + 16, entryRva);
    putU32(headers, p + 20, textSec->virtualAddress);
    putU64(headers, p + 24, IMAGE_BASE);
    putU32(headers, p + 32, SECTION_ALIGN);
    putU32(headers, p + 36, FILE_ALIGN);
    putU16(headers, p + 40, 6);
    putU16(headers, p + 48, 6);
    putU32(headers, p + 56, sizeOfImage);
    putU32(headers, p + 60, sizeOfHeaders);
    putU16(headers, p + 68, static_cast<uint16_t>(subsystem));
    putU16(headers, p + 70, 0x8160);
    putU64(headers, p + 72, 0x100000);
    putU64(headers, p + 80, 0x1000);
    putU64(headers, p + 88, 0x100000);
    putU64(headers, p + 96, 0x1000);
    putU32(headers, p + 108, 16);

    if (hasIdata) {
        putU32(headers, p + 112 + 1 * 8, idataRva);
        putU32(headers, p + 112 + 1 * 8 + 4, idataDescSize);
        putU32(headers, p + 112 + 12 * 8, idataRva + iatDirOff);
        putU32(headers, p + 112 + 12 * 8 + 4, iatDirSize);
    }
    if (hasReloc) {
        putU32(headers, p + 112 + 5 * 8, relocRva);
        putU32(headers, p + 112 + 5 * 8 + 4, static_cast<uint32_t>(relocBytes.size()));
    }
    p += optHeaderSize;

    std::memcpy(&headers[p], peSecHeaders.data(), peSecHeaders.size() * sizeof(PeSectionHeader));

    // Assemble full PE image in memory so we can compute a valid PE32+ CheckSum
    std::vector<uint8_t> image;
    image.reserve(curFileOff);
    image.insert(image.end(), headers.begin(), headers.end());

    for (size_t i = 0; i < secs.size(); ++i) {
        if (secs[i].kind == SectionKind::Bss) continue;
        uint32_t rsz = peSecHeaders[i].sizeOfRawData;
        size_t oldSz = image.size();
        image.resize(oldSz + rsz, 0);
        if (!secs[i].bytes.empty()) {
            std::memcpy(&image[oldSz], secs[i].bytes.data(), secs[i].bytes.size());
        }
    }

    if (hasIdata) {
        uint32_t rsz = peSecHeaders[secs.size()].sizeOfRawData;
        size_t oldSz = image.size();
        image.resize(oldSz + rsz, 0);
        std::memcpy(&image[oldSz], idataBytes.data(), idataBytes.size());
    }
    if (hasReloc) {
        uint32_t rsz = peSecHeaders.back().sizeOfRawData;
        size_t oldSz = image.size();
        image.resize(oldSz + rsz, 0);
        if (!relocBytes.empty()) {
            std::memcpy(&image[oldSz], relocBytes.data(), relocBytes.size());
        }
    }

    // Standard PE CheckSum calculation (16-bit folded sum + file size)
    const size_t checksumOff = dosHeaderSize + peSigSize + coffHeaderSize + 64;
    putU32(image, checksumOff, 0);
    uint64_t sum = 0;
    const size_t nBytes = image.size();
    for (size_t i = 0; i + 1 < nBytes; i += 2) {
        uint16_t word = static_cast<uint16_t>(image[i] | (image[i + 1] << 8));
        sum += word;
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    if (nBytes & 1) {
        sum += image.back();
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    sum = (sum & 0xFFFF) + (sum >> 16);
    uint32_t peChecksum = static_cast<uint32_t>(sum + nBytes);
    putU32(image, checksumOff, peChecksum);

    std::ofstream out(path, std::ios::binary);
    if (!out) {
        errorMsg = "EXE dosyasi olusturulamadi: " + path;
        return false;
    }
    out.write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
    return out.good();
}

} // namespace zasm
