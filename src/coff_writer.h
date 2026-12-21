#pragma once

#include "ast.h"
#include <string>

namespace zasm {

class CoffWriter {
public:
    static bool write(const std::string& path, const AssembleResult& result, std::string& errorMsg);
};

} // namespace zasm
