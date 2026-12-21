#pragma once

#include "ast.h"
#include <string>

namespace zasm {

enum class PeSubsystem : uint16_t {
    Console = 3, // IMAGE_SUBSYSTEM_WINDOWS_CUI
    Gui = 2      // IMAGE_SUBSYSTEM_WINDOWS_GUI
};

class PeWriter {
public:
    static bool write(
        const std::string& path,
        const AssembleResult& result,
        std::string& errorMsg,
        PeSubsystem subsystem = PeSubsystem::Console,
        const std::string& entryOverride = ""
    );
};

} // namespace zasm
