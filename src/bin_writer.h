#pragma once

#include "ast.h"
#include <string>

namespace zasm {

class BinWriter {
public:
    static bool write(const std::string& path, const AssembleResult& result, std::string& error);
};

} // namespace zasm
