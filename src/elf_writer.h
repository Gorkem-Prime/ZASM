#pragma once

#include "ast.h"
#include <string>

namespace zasm {

class ElfWriter {
public:
    static bool write(
        const std::string& path,
        const AssembleResult& result,
        std::string& errorMsg,
        const std::string& entryOverride = ""
    );
};

} // namespace zasm
