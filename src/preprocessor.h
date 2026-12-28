#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace zasm {

struct MacroDef {
    std::string name;
    int paramCount = 0;
    std::vector<std::string> body;
};

class Preprocessor {
public:
    Preprocessor();

    std::string process(const std::string& source, const std::string& filePath = "");
    const std::vector<std::string>& errors() const { return errors_; }
    const std::vector<std::string>& warnings() const { return warnings_; }
    const std::vector<std::string>& includedFiles() const { return includedFiles_; }

private:
    std::unordered_map<std::string, std::string> defines_;
    std::unordered_map<std::string, MacroDef> macros_;
    std::unordered_set<std::string> includeGuard_;
    std::vector<std::string> errors_;
    std::vector<std::string> warnings_;
    std::vector<std::string> includedFiles_;
    int macroCounter_ = 0;

    static std::string trim(const std::string& s);
    static std::string stripComment(const std::string& s);
    static std::string toLower(const std::string& s);
    static std::string dirName(const std::string& path);
    static std::vector<std::string> splitArgs(const std::string& s);
    static std::string replaceWord(const std::string& line, const std::string& word, const std::string& replacement);
    int64_t evalSimpleExpr(const std::string& expr);

    std::string applyDefines(const std::string& line) const;
    std::string processInternal(const std::string& source, const std::string& filePath, int depth);
};

} // namespace zasm
