#include "bin_writer.h"
#include <algorithm>
#include <cstdint>
#include <fstream>
#include <unordered_map>

namespace zasm {

bool BinWriter::write(const std::string& path, const AssembleResult& result, std::string& error) {
    std::vector<uint8_t> out;
    std::unordered_map<std::string, uint32_t> secBase;
    for (const auto& s : result.sections) {
        secBase[s.name] = static_cast<uint32_t>(out.size());
        out.insert(out.end(), s.bytes.begin(), s.bytes.end());
    }

    // Apply relocations (normally already resolved by the encoder in flat mode)
    for (const auto& s : result.sections) {
        uint32_t base = secBase.count(s.name) ? secBase[s.name] : 0;
        for (const auto& r : s.relocs) {
            uint32_t off = base + r.offset;
            const Symbol* sym = result.findSymbol(r.symbolName);
            int64_t target = (sym && sym->defined) ? static_cast<int64_t>(sym->offset) : 0;
            int64_t val = target + r.addend - static_cast<int64_t>(off);
            int width = (r.type == Relocation::Type::Addr64) ? 8 : 4;
            if (off + width > out.size()) {
                error = "Relocation disinda: " + r.symbolName;
                return false;
            }
            for (int i = 0; i < width; ++i)
                out[off + i] = static_cast<uint8_t>((static_cast<uint64_t>(val) >> (i * 8)) & 0xFF);
        }
    }

    std::ofstream fout(path, std::ios::binary);
    if (!fout) {
        error = "Cikti dosyasi yazilamadi: " + path;
        return false;
    }
    if (!out.empty()) fout.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
    if (!fout) {
        error = "Cikti dosyasina yazma hatasi: " + path;
        return false;
    }
    return true;
}

} // namespace zasm
