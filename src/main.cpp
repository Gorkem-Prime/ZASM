#include "bin_writer.h"
#include "coff_writer.h"
#include "diagnostics.h"
#include "elf_writer.h"
#include "encoder.h"
#include "lexer.h"
#include "parser.h"
#include "pe_writer.h"
#include "preprocessor.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#include <io.h>
#define ZASM_ISATTY _isatty
#define ZASM_FILENO _fileno
#else
#include <unistd.h>
#define ZASM_ISATTY isatty
#define ZASM_FILENO fileno
#endif

namespace fs = std::filesystem;

static std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

static bool readFile(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

static bool writeTextFile(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out << text;
    return true;
}

static bool parseLinePrefix(const std::string& raw, int& lineOut, std::string& msgOut) {
    if (raw.rfind("Satir ", 0) == 0) {
        size_t colon = raw.find(':');
        if (colon != std::string::npos) {
            std::string numStr = raw.substr(6, colon - 6);
            try {
                lineOut = std::stoi(numStr);
                msgOut = raw.substr(colon + 1);
                while (!msgOut.empty() && msgOut[0] == ' ') msgOut.erase(msgOut.begin());
                return true;
            } catch (...) {}
        }
    }
    lineOut = 0;
    msgOut = raw;
    return false;
}

static bool matchWildcard(const std::string& pattern, const std::string& text) {
    size_t p = 0, t = 0, star = std::string::npos, match = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' ||
            std::tolower(static_cast<unsigned char>(pattern[p])) == std::tolower(static_cast<unsigned char>(text[t])))) {
            p++; t++;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++; match = t;
        } else if (star != std::string::npos) {
            p = star + 1; t = ++match;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') p++;
    return p == pattern.size();
}

static std::vector<std::string> expandInputPattern(const std::string& arg) {
    if (arg.find('*') == std::string::npos && arg.find('?') == std::string::npos) return {arg};
    fs::path p(arg);
    fs::path dir = p.has_parent_path() ? p.parent_path() : fs::path(".");
    std::string pat = p.filename().string();
    std::vector<std::string> out;
    std::error_code ec;
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) return {arg};
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        if (matchWildcard(pat, entry.path().filename().string())) out.push_back(entry.path().string());
    }
    std::sort(out.begin(), out.end());
    if (out.empty()) out.push_back(arg);
    return out;
}

static bool linkModules(
    const std::vector<zasm::AssembleResult>& modules,
    zasm::AssembleResult& out,
    std::string& errorMsg) {

    out = zasm::AssembleResult{};
    out.success = true;
    std::unordered_map<std::string, size_t> outSecIdx;
    auto getOrAddSection = [&](const zasm::SectionData& src) -> zasm::SectionData& {
        auto it = outSecIdx.find(src.name);
        if (it != outSecIdx.end()) return out.sections[it->second];
        zasm::SectionData s;
        s.name = src.name;
        s.kind = src.kind;
        outSecIdx[src.name] = out.sections.size();
        out.sections.push_back(s);
        return out.sections.back();
    };
    auto align16 = [](uint32_t v) -> uint32_t { return (v + 15u) & ~15u; };

    std::vector<std::unordered_map<std::string, uint32_t>> secBases(modules.size());
    std::vector<std::unordered_map<std::string, std::string>> localRename(modules.size());
    std::unordered_set<std::string> globalDefined;
    std::unordered_map<std::string, std::string> externDllHint;
    std::vector<std::string> externOrder;
    std::unordered_set<std::string> externSeen;

    for (size_t m = 0; m < modules.size(); ++m) {
        const auto& mod = modules[m];
        if (out.entryPoint.empty() && !mod.entryPoint.empty()) out.entryPoint = mod.entryPoint;
        for (const auto& s : mod.sections) {
            auto& dst = getOrAddSection(s);
            if (dst.kind == zasm::SectionKind::Bss) {
                uint32_t base = align16(dst.bssSize);
                dst.bssSize = base + s.bssSize;
                secBases[m][s.name] = base;
            } else {
                uint32_t base = align16(static_cast<uint32_t>(dst.bytes.size()));
                uint8_t padByte = (dst.kind == zasm::SectionKind::Text) ? 0x90 : 0x00;
                dst.bytes.resize(base, padByte);
                dst.bytes.insert(dst.bytes.end(), s.bytes.begin(), s.bytes.end());
                secBases[m][s.name] = base;
            }
        }
        for (const auto& sym : mod.symbols) {
            if (sym.isAbsolute) continue;
            if (sym.defined && !sym.isExtern) {
                uint32_t secBase = 0;
                auto bit = secBases[m].find(sym.sectionName);
                if (bit != secBases[m].end()) secBase = bit->second;
                zasm::Symbol ns = sym;
                ns.offset = sym.offset + secBase;
                if (sym.isGlobal) {
                    if (globalDefined.count(sym.name)) {
                        errorMsg = "Coklu global sembol tanimi: '" + sym.name + "'";
                        return false;
                    }
                    globalDefined.insert(sym.name);
                } else {
                    std::string mangled = "__zasm_m" + std::to_string(m) + "_" + sym.name;
                    localRename[m][sym.name] = mangled;
                    ns.name = mangled;
                }
                out.symbols.push_back(ns);
            } else if (sym.isExtern || !sym.defined) {
                if (!sym.importDll.empty()) externDllHint[sym.name] = sym.importDll;
                if (!externSeen.count(sym.name)) {
                    externSeen.insert(sym.name);
                    externOrder.push_back(sym.name);
                }
            }
        }
    }
    for (const auto& name : externOrder) {
        if (globalDefined.count(name)) continue;
        zasm::Symbol es;
        es.name = name;
        es.defined = false;
        es.isExtern = true;
        auto it = externDllHint.find(name);
        if (it != externDllHint.end()) es.importDll = it->second;
        out.symbols.push_back(es);
    }
    for (size_t m = 0; m < modules.size(); ++m) {
        const auto& mod = modules[m];
        for (const auto& s : mod.sections) {
            if (s.relocs.empty()) continue;
            auto& dst = out.sections[outSecIdx[s.name]];
            uint32_t mySecBase = secBases[m][s.name];
            for (const auto& r : s.relocs) {
                zasm::Relocation nr = r;
                nr.offset = r.offset + mySecBase;
                auto lit = localRename[m].find(r.symbolName);
                if (lit != localRename[m].end()) nr.symbolName = lit->second;
                else if (!globalDefined.count(r.symbolName) && !externSeen.count(r.symbolName)) {
                    auto sit = secBases[m].find(r.symbolName);
                    if (sit != secBases[m].end()) nr.addend += sit->second;
                }
                dst.relocs.push_back(nr);
            }
        }
    }
    return true;
}

static void writeListingFile(const std::string& path, const zasm::AssembleResult& result,
                             const zasm::DiagnosticEngine& diag) {
    std::ofstream out(path, std::ios::binary);
    if (!out) return;
    std::unordered_map<std::string, uint64_t> secBase;
    uint64_t base = 0;
    for (const auto& s : result.sections) {
        secBase[s.name] = base;
        base += s.bytes.size();
    }
    for (const auto& e : result.listing) {
        auto sit = secBase.find(e.section);
        uint64_t off = e.offset + ((sit != secBase.end()) ? sit->second : 0);
        std::ostringstream hex;
        size_t n = std::min<size_t>(e.bytes.size(), 16);
        for (size_t i = 0; i < n; ++i) {
            if (i) hex << ' ';
            hex << std::uppercase << std::hex << std::setw(2) << std::setfill('0')
                << static_cast<int>(e.bytes[i]);
        }
        if (e.bytes.size() > 16) hex << "...";
        std::string src = diag.getLine(e.file, e.line);
        while (!src.empty() && (src.front() == ' ' || src.front() == '\t')) src.erase(src.begin());
        out << std::dec << std::setfill(' ') << std::right << std::setw(5) << e.line << " "
            << std::uppercase << std::hex << std::setw(8) << std::setfill('0') << off << " "
            << std::dec << std::setfill(' ') << std::left << std::setw(38) << hex.str()
            << " " << src << "\n";
    }
}

static void writeMapFile(const std::string& path, const zasm::AssembleResult& result) {
    std::ofstream out(path);
    if (!out) return;
    out << "ZASM v5.0 (Zero-dependency Assembler) Symbol & Section Map\n===========================================================\n\n[Sections]\n";
    for (const auto& s : result.sections) {
        size_t sz = (s.kind == zasm::SectionKind::Bss) ? s.bssSize : s.bytes.size();
        out << "  " << std::left << std::setw(12) << s.name
            << " Size=" << std::setw(8) << sz
            << " Relocs=" << s.relocs.size() << "\n";
    }
    out << "\n[Symbols]\n";
    for (const auto& sym : result.symbols) {
        out << "  " << std::left << std::setw(28) << sym.name;
        if (sym.isAbsolute) out << "EQU     " << sym.offset << "\n";
        else if (sym.isExtern) out << "EXTERN  " << (sym.importDll.empty() ? "(auto)" : sym.importDll) << "\n";
        else out << std::setw(10) << sym.sectionName << "+0x" << std::hex << sym.offset << std::dec
                 << (sym.isGlobal ? "  [GLOBAL]" : "") << "\n";
    }
}

static void dumpHex(const std::string& name, const std::vector<uint8_t>& bytes) {
    std::cout << "=== Hex Dump: " << name << " (" << bytes.size() << " bayt) ===\n";
    for (size_t i = 0; i < bytes.size(); i += 16) {
        std::cout << "  " << std::setw(6) << std::setfill('0') << std::hex << i << ": ";
        for (size_t j = 0; j < 16; ++j) {
            if (i + j < bytes.size()) std::cout << std::setw(2) << static_cast<int>(bytes[i + j]) << " ";
            else std::cout << "   ";
        }
        std::cout << " |";
        for (size_t j = 0; j < 16 && i + j < bytes.size(); ++j) {
            char c = static_cast<char>(bytes[i + j]);
            std::cout << (c >= 32 && c < 127 ? c : '.');
        }
        std::cout << "|\n";
    }
    std::cout << std::dec << std::setfill(' ');
}

static void printUsage(const char* prog) {
    std::cout << "ZASM v5.0 - Zero-dependency Assembler (x86-64 / AVX-512 / FMA3 / VNNI / BMI2)\n\n"
              << "Kullanim:\n"
              << "  " << prog << " <girdi.asm ...> [secenekler]\n\n"
              << "Secenekler:\n"
              << "  -f <format>          Cikti formati (varsayilan: uzantidan algilanir veya exe)\n"
              << "                       obj/coff, elf32/elf32-obj, elf64-obj/elfo, elf/elf64, exe, bin\n"
              << "  -o <dosya>           Cikti dosya yolu\n"
              << "  -e <sembol>          PE giris noktasi (varsayilan: _start, main veya WinMain)\n"
              << "  -s <console|gui>     PE alt sistemi: console (CUI) veya gui (GUI)\n"
              << "  -l <dosya>           NASM benzeri listing (.lst) dosyasi uret\n"
              << "  --map <dosya>        Sembol ve bolum haritasi (.map) uret\n"
              << "  --error-log <dosya>  Detayli hata/uyari logunu dosyaya kaydet\n"
              << "  --json-errors        Hata/uyari raporunu JSON formatinda yazdir\n"
              << "  --color <auto|always|never>  Hata ciktisinda renk modu\n"
              << "  --max-errors <N>     Maksimum gosterilecek hata sayisi (varsayilan: 50)\n"
              << "  --list-instructions  Desteklenen tum komutlari listele\n"
              << "  --dump-hex           Bolumlerin makine kodu hex dokumunu yazdir\n"
              << "  -O1                  Basit peephole optimizasyonu\n"
              << "  -v, --verbose        Bolum ve sembol ozetini yazdir\n"
              << "  -h, --help           Yardim mesajini goster\n";
}

static bool isStackPointer(const zasm::RegisterInfo& reg) {
    return !reg.isHighByte && !reg.isXmm && !reg.isYmm && !reg.isZmm &&
           (reg.size == zasm::RegSize::Qword || reg.size == zasm::RegSize::Dword || reg.size == zasm::RegSize::Word) &&
           reg.code == 4;
}

static bool isPureZeroImmediate(const zasm::Operand& op) {
    return op.kind == zasm::OperandKind::Immediate && !op.hasExpr && op.imm == 0;
}

static void optimizeStatements(std::vector<zasm::Statement>& stmts) {
    for (auto it = stmts.begin(); it != stmts.end(); ) {
        if (it->kind == zasm::StatementKind::Instruction) {
            if (it->name == "mov" && it->operands.size() == 2 &&
                it->operands[0].kind == zasm::OperandKind::Register &&
                !it->operands[0].reg.isXmm && !it->operands[0].reg.isYmm && !it->operands[0].reg.isZmm &&
                !it->operands[0].reg.isMask && !it->operands[0].reg.isCr && !it->operands[0].reg.isDr &&
                (it->operands[0].reg.size == zasm::RegSize::Qword || it->operands[0].reg.size == zasm::RegSize::Dword) &&
                isPureZeroImmediate(it->operands[1])) {
                it->name = "xor";
                it->operands[0].reg.size = zasm::RegSize::Dword;
                it->operands[1] = it->operands[0];
                ++it;
                continue;
            }
            if ((it->name == "add" || it->name == "sub") && it->operands.size() == 2 &&
                it->operands[0].kind == zasm::OperandKind::Register &&
                !isStackPointer(it->operands[0].reg) &&
                isPureZeroImmediate(it->operands[1])) {
                it = stmts.erase(it);
                continue;
            }
        }
        ++it;
    }
}

static void flushDiagnostics(const zasm::DiagnosticEngine& diag,
                             zasm::ColorMode colorMode,
                             bool jsonErrors,
                             const std::string& errorLogPath) {
    if (!errorLogPath.empty()) {
        writeTextFile(errorLogPath, diag.formatPlain());
    }
    if (jsonErrors) {
        std::cerr << diag.formatJson();
    } else if (!diag.diagnostics().empty()) {
        bool isTty = ZASM_ISATTY(ZASM_FILENO(stderr)) != 0;
        std::cerr << diag.formatAll(colorMode, isTty) << "\n";
    }
}

static bool assembleSingleFile(
    const std::string& inputPath,
    bool optO1,
    bool flatBin,
    const std::string& dumpSourcePath,
    zasm::DiagnosticEngine& diag,
    zasm::AssembleResult& outResult) {

    std::string rawSource;
    if (!readFile(inputPath, rawSource)) {
        diag.error("E1000", "io", inputPath, 0, 0, 1,
                   "Dosya okunamadi veya bulunamadi: '" + inputPath + "'",
                   "Dosya yolunu ve okuma izinlerini kontrol edin.");
        return false;
    }
    diag.setSource(inputPath, rawSource);

    // 1. Preprocessor
    zasm::Preprocessor pp;
    std::string source = pp.process(rawSource, inputPath);
    if (!dumpSourcePath.empty()) writeTextFile(dumpSourcePath, source);
    for (const auto& inc : pp.includedFiles()) {
        std::string incSrc;
        if (readFile(inc, incSrc)) diag.setSource(inc, incSrc);
    }
    for (const auto& w : pp.warnings()) {
        int ln = 0; std::string msg;
        parseLinePrefix(w, ln, msg);
        diag.warning("W1001", "preprocessor", inputPath, ln, 0, 1, msg);
    }
    if (!pp.errors().empty()) {
        for (const auto& e : pp.errors()) {
            int ln = 0; std::string msg;
            parseLinePrefix(e, ln, msg);
            std::string code = (msg.find("%include") != std::string::npos) ? "E1001" : "E1002";
            diag.error(code, "preprocessor", inputPath, ln, 0, 1, msg);
        }
        return false;
    }

    // If preprocessor changed line numbers or expanded macros, register processed source as fallback only when needed
    // 2. Lexer
    zasm::Lexer lexer(source, inputPath);
    auto tokens = lexer.tokenize();
    for (const auto& d : lexer.diagnostics()) diag.report(d);

    // 3. Parser
    zasm::Parser parser(tokens, inputPath);
    auto statements = parser.parse();
    for (const auto& d : parser.diagnostics()) diag.report(d);
    if (lexer.hasErrors() || !parser.errors().empty()) {
        return false;
    }

    // 4. Optional peephole optimizer
    if (optO1) optimizeStatements(statements);

    // 5. Two-pass Encoder
    zasm::Encoder encoder;
    encoder.setFilePath(inputPath);
    encoder.setFlatBin(flatBin);
    outResult = encoder.assemble(statements);
    for (const auto& d : outResult.diagnostics) diag.report(d);
    return outResult.success;
}

int main(int argc, char* argv[]) {
    auto startTime = std::chrono::steady_clock::now();

    if (argc < 2) {
        printUsage(argv[0]);
        return 1;
    }

    std::vector<std::string> inputPaths;
    std::string outputPath;
    std::string mapPath;
    std::string listPath;
    std::string dumpSourcePath;
    std::string errorLogPath;
    std::string format;
    std::string entryOverride;
    zasm::PeSubsystem subsystem = zasm::PeSubsystem::Console;
    zasm::ColorMode colorMode = zasm::ColorMode::Auto;
    size_t maxErrors = 50;
    bool verbose = false;
    bool showHex = false;
    bool optO1 = false;
    bool jsonErrors = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            printUsage(argv[0]);
            return 0;
        } else if (arg == "--list-instructions") {
            const auto& list = zasm::Encoder::supportedMnemonics();
            std::cout << "ZASM v5.0 (Zero-dependency Assembler) Desteklenen Komutlar (" << list.size() << "):\n";
            for (size_t k = 0; k < list.size(); ++k) {
                std::cout << list[k] << ((k + 1) % 8 == 0 ? "\n" : " ");
            }
            std::cout << "\n";
            return 0;
        } else if (arg == "-v" || arg == "--verbose") {
            verbose = true;
        } else if (arg == "--dump-hex") {
            showHex = true;
        } else if (arg == "--dump-source" && i + 1 < argc) {
            dumpSourcePath = argv[++i];
        } else if (arg == "-O1") {
            optO1 = true;
        } else if (arg == "--json-errors") {
            jsonErrors = true;
        } else if (arg == "-l" && i + 1 < argc) {
            listPath = argv[++i];
        } else if (arg == "--map" && i + 1 < argc) {
            mapPath = argv[++i];
        } else if (arg == "--error-log" && i + 1 < argc) {
            errorLogPath = argv[++i];
        } else if (arg == "--max-errors" && i + 1 < argc) {
            maxErrors = static_cast<size_t>(std::max(1, std::atoi(argv[++i])));
        } else if (arg == "--color" && i + 1 < argc) {
            std::string cm = toLower(argv[++i]);
            if (cm == "always") colorMode = zasm::ColorMode::Always;
            else if (cm == "never") colorMode = zasm::ColorMode::Never;
            else colorMode = zasm::ColorMode::Auto;
        } else if (arg == "-f" && i + 1 < argc) {
            format = toLower(argv[++i]);
        } else if (arg == "-o" && i + 1 < argc) {
            outputPath = argv[++i];
        } else if (arg == "-e" && i + 1 < argc) {
            entryOverride = argv[++i];
        } else if (arg == "-s" && i + 1 < argc) {
            std::string sub = toLower(argv[++i]);
            if (sub == "gui" || sub == "windows") subsystem = zasm::PeSubsystem::Gui;
            else if (sub == "console" || sub == "cui") subsystem = zasm::PeSubsystem::Console;
            else {
                std::cerr << "HATA: Gecersiz alt sistem '" << sub << "'. 'console' veya 'gui' kullanin.\n";
                return 1;
            }
        } else if (arg == "--map" || arg == "--error-log" || arg == "--max-errors" || arg == "--color" ||
                   arg == "--dump-source" || arg == "-l" ||
                   arg == "-f" || arg == "-o" || arg == "-e" || arg == "-s") {
            std::cerr << "HATA: '" << arg << "' secenegi bir deger bekliyor.\n";
            return 1;
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "HATA: Bilinmeyen secenek: '" << arg << "'. Yardim icin -h kullanin.\n";
            return 1;
        } else {
            auto expanded = expandInputPattern(arg);
            inputPaths.insert(inputPaths.end(), expanded.begin(), expanded.end());
        }
    }

    if (inputPaths.empty()) {
        std::cerr << "HATA: Girdi .asm dosyasi belirtilmedi. Yardim icin -h kullanin.\n";
        return 1;
    }
    if (format.empty()) {
        if (!outputPath.empty()) {
            std::string lo = toLower(outputPath);
            if (lo.size() >= 4 && lo.substr(lo.size() - 4) == ".obj") format = "obj";
            else if (lo.size() >= 2 && lo.substr(lo.size() - 2) == ".o") format = "elf64-obj";
            else if (lo.size() >= 4 && lo.substr(lo.size() - 4) == ".elf") format = "elf64";
            else if (lo.size() >= 4 && (lo.substr(lo.size() - 4) == ".bin" ||
                                        lo.substr(lo.size() - 4) == ".sys" ||
                                        lo.substr(lo.size() - 4) == ".com" ||
                                        lo.substr(lo.size() - 4) == ".img")) format = "bin";
            else format = "exe";
        } else format = "exe";
    }
    // Alias normalizasyonu
    if (format == "coff") format = "obj";
    else if (format == "elfo" || format == "elf64o" || format == "elf-obj") format = "elf64-obj";
    else if (format == "elf32" || format == "elf32o") format = "elf32-obj";

    if (format != "obj" && format != "exe" && format != "bin" &&
        format != "elf" && format != "elf64" &&
        format != "elf32-obj" && format != "elf64-obj") {
        std::cerr << "HATA: Gecersiz format '" << format << "'. 'obj', 'coff', 'elf32', 'elf32-obj', 'elf64-obj', 'elfo', 'elf', 'elf64', 'exe' veya 'bin' kullanin.\n";
        return 1;
    }
    if ((format == "obj" || format == "elf32-obj" || format == "elf64-obj" || format == "bin") && inputPaths.size() > 1) {
        std::cerr << "HATA: " << format << " ciktisi icin tek girdi dosyasi belirtin.\n";
        return 1;
    }
    if (outputPath.empty()) {
        std::string first = inputPaths.front();
        size_t dot = first.find_last_of('.');
        size_t slash = first.find_last_of("\\/");
        std::string base = (dot != std::string::npos && (slash == std::string::npos || dot > slash))
                               ? first.substr(0, dot) : first;
        std::string ext = (format == "obj") ? ".obj"
                        : (format == "elf32-obj" || format == "elf64-obj") ? ".o"
                        : (format == "bin") ? ".bin"
                        : (format == "elf" || format == "elf64") ? ".elf"
                        : ".exe";
        outputPath = base + ext;
    }
    bool flatBin = (format == "bin");

    zasm::DiagnosticEngine diag;
    diag.setMaxErrors(maxErrors);

    auto printSummary = [&](bool ok) {
        auto endTime = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(endTime - startTime).count();
        if (!jsonErrors) {
            std::cerr << (ok ? "Derleme tamamlandi: " : "Derleme basarisiz: ")
                      << diag.errorCount() << " hata, "
                      << diag.warningCount() << " uyari ("
                      << inputPaths.size() << " dosya, "
                      << std::fixed << std::setprecision(1) << ms << " ms)\n";
        }
    };

    zasm::AssembleResult finalResult;
    bool allOk = true;
    if (inputPaths.size() == 1) {
        allOk = assembleSingleFile(inputPaths[0], optO1, flatBin, dumpSourcePath, diag, finalResult);
    } else {
        std::vector<zasm::AssembleResult> modules;
        modules.reserve(inputPaths.size());
        for (const auto& path : inputPaths) {
            if (verbose) std::cout << "[DERLE] " << path << "\n";
            zasm::AssembleResult mod;
            if (!assembleSingleFile(path, optO1, flatBin, dumpSourcePath, diag, mod)) allOk = false;
            else modules.push_back(std::move(mod));
        }
        if (allOk) {
            std::string linkErr;
            if (!linkModules(modules, finalResult, linkErr)) {
                diag.error("E5001", "linker", "", 0, 0, 1, linkErr);
                allOk = false;
            }
        }
    }

    if (!allOk) {
        flushDiagnostics(diag, colorMode, jsonErrors, errorLogPath);
        printSummary(false);
        return 1;
    }

    if (verbose) {
        std::cout << "=== Bolumler ===\n";
        for (const auto& s : finalResult.sections) {
            size_t sz = (s.kind == zasm::SectionKind::Bss) ? s.bssSize : s.bytes.size();
            std::cout << "  " << s.name << " : " << sz << " bayt, " << s.relocs.size() << " relocation\n";
        }
        std::cout << "=== Semboller ===\n";
        for (const auto& sym : finalResult.symbols) {
            std::cout << "  " << sym.name;
            if (sym.isAbsolute) std::cout << " = " << sym.offset << " (EQU)";
            else if (sym.isExtern) std::cout << " (EXTERN" << (sym.importDll.empty() ? "" : " @ " + sym.importDll) << ")";
            else std::cout << " @ " << sym.sectionName << "+0x" << std::hex << sym.offset << std::dec;
            if (sym.isGlobal) std::cout << " [GLOBAL]";
            std::cout << "\n";
        }
    }

    if (showHex) {
        for (const auto& s : finalResult.sections) {
            if (!s.bytes.empty()) dumpHex(s.name, s.bytes);
        }
    }
    if (!mapPath.empty()) {
        writeMapFile(mapPath, finalResult);
        std::cout << "Harita dosyasi: " << mapPath << "\n";
    }
    if (!listPath.empty()) {
        writeListingFile(listPath, finalResult, diag);
        std::cout << "Listing dosyasi: " << listPath << "\n";
    }

    std::string writeErr;
    bool ok = (format == "obj")
              ? zasm::CoffWriter::write(outputPath, finalResult, writeErr)
              : (format == "elf64-obj")
              ? zasm::ElfWriter::writeObject64(outputPath, finalResult, writeErr)
              : (format == "elf32-obj")
              ? zasm::ElfWriter::writeObject32(outputPath, finalResult, writeErr)
              : (format == "bin")
              ? zasm::BinWriter::write(outputPath, finalResult, writeErr)
              : (format == "elf" || format == "elf64")
              ? zasm::ElfWriter::write(outputPath, finalResult, writeErr, entryOverride)
              : zasm::PeWriter::write(outputPath, finalResult, writeErr, subsystem, entryOverride);

    if (!ok) {
        diag.error("E5002", "writer", outputPath, 0, 0, 1, writeErr);
        flushDiagnostics(diag, colorMode, jsonErrors, errorLogPath);
        printSummary(false);
        return 1;
    }

    if (!diag.diagnostics().empty() || !errorLogPath.empty()) {
        flushDiagnostics(diag, colorMode, jsonErrors, errorLogPath);
    }
    printSummary(true);
    std::cout << "Basarili (" << format << "): " << outputPath << "\n";
    return 0;
}
