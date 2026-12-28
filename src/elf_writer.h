#pragma once

#include "ast.h"
#include <string>

namespace zasm {

class ElfWriter {
public:
    // Çalıştırılabilir ELF64 (ET_EXEC) çıktısı üretir.
    static bool write(
        const std::string& path,
        const AssembleResult& result,
        std::string& errorMsg,
        const std::string& entryOverride = ""
    );

    // Yeniden konumlandırılabilir ELF64 obje (ET_REL, .o) çıktısı üretir (gcc/ld/tcc uyumlu).
    static bool writeObject64(
        const std::string& path,
        const AssembleResult& result,
        std::string& errorMsg
    );

    // Yeniden konumlandırılabilir ELF32 obje (ET_REL, .o) çıktısı üretir (gcc -m32 / ld / tcc uyumlu).
    static bool writeObject32(
        const std::string& path,
        const AssembleResult& result,
        std::string& errorMsg
    );
};

} // namespace zasm
