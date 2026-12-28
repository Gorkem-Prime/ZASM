#include "preprocessor.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace zasm {

Preprocessor::Preprocessor() = default;

std::string Preprocessor::trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) start++;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) end--;
    return s.substr(start, end - start);
}

std::string Preprocessor::stripComment(const std::string& s) {
    bool inSingle = false, inDouble = false;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '\\' && inDouble && i + 1 < s.size()) {
            i++;
            continue;
        }
        if (c == '\'' && !inDouble) inSingle = !inSingle;
        else if (c == '"' && !inSingle) inDouble = !inDouble;
        else if (c == ';' && !inSingle && !inDouble) {
            return s.substr(0, i);
        }
    }
    return s;
}

std::string Preprocessor::toLower(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string Preprocessor::dirName(const std::string& path) {
    size_t pos = path.find_last_of("\\/");
    if (pos == std::string::npos) return "";
    return path.substr(0, pos + 1);
}

std::vector<std::string> Preprocessor::splitArgs(const std::string& s) {
    std::vector<std::string> args;
    std::string cur;
    bool inQuote = false;
    char qChar = '\0';
    for (char c : s) {
        if ((c == '"' || c == '\'') && !inQuote) {
            inQuote = true; qChar = c; cur += c;
        } else if (inQuote && c == qChar) {
            inQuote = false; cur += c;
        } else if (c == ',' && !inQuote) {
            args.push_back(trim(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!trim(cur).empty()) args.push_back(trim(cur));
    return args;
}

std::string Preprocessor::replaceWord(const std::string& line, const std::string& word, const std::string& replacement) {
    if (word.empty()) return line;
    std::string out;
    bool inSingle = false, inDouble = false;
    size_t i = 0;
    while (i < line.size()) {
        char c = line[i];
        if (c == ';' && !inSingle && !inDouble) {
            out += line.substr(i);
            break;
        }
        if (c == '\'' && !inDouble) inSingle = !inSingle;
        else if (c == '"' && !inSingle) inDouble = !inDouble;

        if (!inSingle && !inDouble && i + word.size() <= line.size() &&
            line.compare(i, word.size(), word) == 0) {
            bool leftOk = (i == 0) || (!std::isalnum(static_cast<unsigned char>(line[i - 1])) && line[i - 1] != '_');
            bool rightOk = (i + word.size() == line.size()) ||
                           (!std::isalnum(static_cast<unsigned char>(line[i + word.size()])) && line[i + word.size()] != '_');
            if (leftOk && rightOk) {
                out += replacement;
                i += word.size();
                continue;
            }
        }
        out += c;
        i++;
    }
    return out;
}

std::string Preprocessor::applyDefines(const std::string& line) const {
    std::string out = line;
    for (int pass = 0; pass < 3; ++pass) {
        std::string prev = out;
        for (const auto& kv : defines_) {
            out = replaceWord(out, kv.first, kv.second);
        }
        if (out == prev) break;
    }
    return out;
}

int64_t Preprocessor::evalSimpleExpr(const std::string& rawExpr) {
    std::string expr = trim(applyDefines(rawExpr));
    if (expr.empty()) return 0;

    // Simple recursive-free parser for +, -, *, /, ==, !=, <, >, <=, >=
    auto parseInt = [](const std::string& t) -> int64_t {
        std::string s = trim(t);
        if (s.empty()) return 0;
        return std::strtoll(s.c_str(), nullptr, 0);
    };

    struct OpCheck { const char* op; };
    static const OpCheck cmpOps[] = {{"=="}, {"!="}, {"<="}, {">="}, {"<"}, {">"}};
    for (const auto& co : cmpOps) {
        size_t pos = expr.find(co.op);
        if (pos != std::string::npos) {
            std::string op = co.op;
            int64_t l = evalSimpleExpr(expr.substr(0, pos));
            int64_t r = evalSimpleExpr(expr.substr(pos + op.size()));
            if (op == "==") return l == r ? 1 : 0;
            if (op == "!=") return l != r ? 1 : 0;
            if (op == "<=") return l <= r ? 1 : 0;
            if (op == ">=") return l >= r ? 1 : 0;
            if (op == "<")  return l < r ? 1 : 0;
            if (op == ">")  return l > r ? 1 : 0;
        }
    }

    size_t plus = expr.rfind('+');
    if (plus != std::string::npos && plus > 0) {
        char prev = expr[plus - 1];
        if (prev != '+' && prev != '-' && prev != '*' && prev != '/' && prev != 'e' && prev != 'E') {
            return evalSimpleExpr(expr.substr(0, plus)) + evalSimpleExpr(expr.substr(plus + 1));
        }
    }
    size_t minus = expr.rfind('-');
    if (minus != std::string::npos && minus > 0) {
        char prev = expr[minus - 1];
        if (prev != '+' && prev != '-' && prev != '*' && prev != '/' && prev != 'e' && prev != 'E') {
            return evalSimpleExpr(expr.substr(0, minus)) - evalSimpleExpr(expr.substr(minus + 1));
        }
    }
    size_t mul = expr.rfind('*');
    if (mul != std::string::npos && mul > 0) {
        return evalSimpleExpr(expr.substr(0, mul)) * evalSimpleExpr(expr.substr(mul + 1));
    }
    size_t div = expr.rfind('/');
    if (div != std::string::npos && div > 0) {
        int64_t r = evalSimpleExpr(expr.substr(div + 1));
        if (r == 0) {
            warnings_.push_back("Preprocessor: Ifadede sifira bolme (0 donduruldu).");
            return 0;
        }
        return evalSimpleExpr(expr.substr(0, div)) / r;
    }

    return parseInt(expr);
}

std::string Preprocessor::processInternal(const std::string& source, const std::string& filePath, int depth) {
    if (depth > 16) {
        errors_.push_back("Preprocessor: Cok derin %include/%macro yuvalamasi.");
        return "";
    }

    std::istringstream iss(source);
    std::string rawLine;
    std::vector<std::string> lines;
    while (std::getline(iss, rawLine)) {
        if (!rawLine.empty() && rawLine.back() == '\r') rawLine.pop_back();
        lines.push_back(rawLine);
    }

    // NASM line continuation: a trailing '\' joins the next physical line
    std::vector<std::string> joined;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string cur = lines[i];
        while (!cur.empty() && cur.back() == '\\' && i + 1 < lines.size()) {
            cur.pop_back();
            ++i;
            cur += " " + trim(lines[i]);
        }
        joined.push_back(cur);
    }
    lines.swap(joined);

    std::ostringstream out;
    if (depth > 0) out << "#line 1 \"" << filePath << "\"\n";
    std::string structName;
    bool inStruct = false;
    int64_t structOffset = 0;
    struct CondFrame { bool parentActive; bool active; bool anyTaken; };
    std::vector<CondFrame> condStack;
    auto isActive = [&]() -> bool {
        return condStack.empty() || condStack.back().active;
    };

    for (size_t i = 0; i < lines.size(); ++i) {
        std::string trimmed = trim(lines[i]);

        // NASM struc / endstruc -> synthesize EQU constants for field offsets
        {
            std::istringstream ss(trimmed);
            std::string kw;
            ss >> kw;
            std::string klo = toLower(kw);
            if (klo == "struc" && !inStruct) {
                std::string name;
                ss >> name;
                if (!name.empty() && name.back() == ':') name.pop_back();
                if (!name.empty()) {
                    structName = name;
                    inStruct = true;
                    structOffset = 0;
                    // optional base offset: struc NAME, base
                    std::string rest;
                    std::getline(ss, rest);
                    size_t comma = rest.find(',');
                    if (comma != std::string::npos) {
                        int64_t base = evalSimpleExpr(rest.substr(comma + 1));
                        structOffset = base;
                    }
                    continue;
                }
            }
            if (klo == "endstruc" && inStruct) {
                out << structName << "_size equ " << structOffset << "\n";
                out << structName << ".size equ " << structOffset << "\n";
                out << "#line " << (i + 2) << " \"" << filePath << "\"\n";
                inStruct = false;
                structName.clear();
                continue;
            }
            if (inStruct) {
                std::string code = trim(stripComment(trimmed));
                if (code.empty()) continue;
                // field label: ".field:" or ".field"
                size_t p = 0;
                if (code[0] == '.') {
                    p = 1;
                    while (p < code.size() && (std::isalnum(static_cast<unsigned char>(code[p])) ||
                                               code[p] == '_' || code[p] == '.')) ++p;
                    std::string field = code.substr(1, p - 1);
                    if (!field.empty()) {
                        if (p < code.size() && code[p] == ':') ++p;
                        out << structName << "." << field << " equ " << structOffset << "\n";
                    }
                }
                std::string rest = trim(code.substr(std::min(p, code.size())));
                std::istringstream rs(rest);
                std::string d;
                rs >> d;
                std::string dlo = toLower(d);
                int width = 0;
                if (dlo == "resb" || dlo == "db") width = 1;
                else if (dlo == "resw" || dlo == "dw") width = 2;
                else if (dlo == "resd" || dlo == "dd") width = 4;
                else if (dlo == "resq" || dlo == "dq") width = 8;
                else if (dlo == "rest" || dlo == "dt") width = 10;
                else if (dlo == "reso" || dlo == "do" || dlo == "ddq") width = 16;
                if (width > 0) {
                    std::string arg;
                    std::getline(rs, arg);
                    arg = trim(arg);
                    if (dlo.rfind("res", 0) == 0) {
                        int64_t n = evalSimpleExpr(arg);
                        structOffset += n * width;
                    } else {
                        auto args = splitArgs(arg);
                        int64_t n = 0;
                        for (const auto& a : args) {
                            if (a.size() >= 2 && (a.front() == '\'' || a.front() == '"')) {
                                std::string s = a.substr(1, a.size() - 2);
                                n += static_cast<int64_t>(s.size());
                            } else n += 1;
                        }
                        structOffset += n * width;
                    }
                } else if (dlo == "align" || dlo == "alignb") {
                    std::string arg;
                    std::getline(rs, arg);
                    int64_t a = evalSimpleExpr(arg);
                    if (a > 1) {
                        int64_t rem = structOffset % a;
                        if (rem != 0) structOffset += a - rem;
                    }
                } else if (dlo == "times") {
                    std::string arg;
                    std::getline(rs, arg);
                    // handled poorly inside struct; ignore
                }
                continue;
            }
        }

        // Handle % directives
        if (!trimmed.empty() && trimmed[0] == '%') {
            std::istringstream ls(trimmed);
            std::string dir;
            ls >> dir;
            std::string dlo = toLower(dir);
            std::string rest;
            std::getline(ls, rest);
            if (dlo != "%warning" && dlo != "%error") {
                rest = trim(stripComment(rest));
            } else {
                rest = trim(rest);
            }

            if (dlo == "%ifdef" || dlo == "%ifndef") {
                bool exists = defines_.count(rest) > 0;
                bool cond = (dlo == "%ifdef") ? exists : !exists;
                bool pAct = isActive();
                condStack.push_back({pAct, pAct && cond, cond});
                continue;
            }
            if (dlo == "%if") {
                bool cond = isActive() && (evalSimpleExpr(rest) != 0);
                bool pAct = isActive();
                condStack.push_back({pAct, cond, cond});
                continue;
            }
            if (dlo == "%else") {
                if (condStack.empty()) {
                    errors_.push_back("Satir " + std::to_string(i + 1) + ": %else icin eslesen %if yok.");
                } else {
                    auto& top = condStack.back();
                    top.active = top.parentActive && !top.anyTaken;
                    top.anyTaken = true;
                }
                continue;
            }
            if (dlo == "%endif") {
                if (condStack.empty()) {
                    errors_.push_back("Satir " + std::to_string(i + 1) + ": %endif icin eslesen %if yok.");
                } else {
                    condStack.pop_back();
                }
                continue;
            }

            if (!isActive()) continue;

            if (dlo == "%define") {
                std::istringstream ds(rest);
                std::string name;
                ds >> name;
                std::string val;
                std::getline(ds, val);
                defines_[name] = trim(val);
                continue;
            }
            if (dlo == "%assign") {
                std::istringstream ds(rest);
                std::string name;
                ds >> name;
                std::string val;
                std::getline(ds, val);
                defines_[name] = std::to_string(evalSimpleExpr(val));
                continue;
            }
            if (dlo == "%undef") {
                defines_.erase(rest);
                continue;
            }
            if (dlo == "%warning") {
                warnings_.push_back("Satir " + std::to_string(i + 1) + ": " + rest);
                continue;
            }
            if (dlo == "%error") {
                errors_.push_back("Satir " + std::to_string(i + 1) + ": " + rest);
                continue;
            }
            if (dlo == "%include") {
                std::string inc = rest;
                if (inc.size() >= 2 && (inc.front() == '"' || inc.front() == '\'')) {
                    inc = inc.substr(1, inc.size() - 2);
                }
                std::string fullPath = dirName(filePath) + inc;
                std::ifstream fin(fullPath, std::ios::binary);
                if (!fin) fin.open(inc, std::ios::binary);
                if (!fin) {
                    errors_.push_back("Satir " + std::to_string(i + 1) + ": %include dosyasi bulunamadi: " + inc);
                } else {
                    std::ostringstream ss;
                    ss << fin.rdbuf();
                    includedFiles_.push_back(fullPath);
                    out << processInternal(ss.str(), fullPath, depth + 1);
                    out << "#line " << (i + 2) << " \"" << filePath << "\"\n";
                }
                continue;
            }
            if (dlo == "%rep") {
                int64_t count = evalSimpleExpr(rest);
                if (count < 0 || count > 100000) {
                    errors_.push_back("Satir " + std::to_string(i + 1) + ": %rep sayisi gecersiz veya cok buyuk (0..100000): " + std::to_string(count));
                }
                std::vector<std::string> body;
                size_t nested = 1;
                bool foundEnd = false;
                while (++i < lines.size()) {
                    std::string t2 = toLower(trim(lines[i]));
                    if (t2 == "%rep" || t2.rfind("%rep ", 0) == 0 || t2.rfind("%rep\t", 0) == 0) nested++;
                    else if (t2 == "%endrep") {
                        nested--;
                        if (nested == 0) { foundEnd = true; break; }
                    }
                    body.push_back(lines[i]);
                }
                if (!foundEnd) {
                    errors_.push_back("Satir " + std::to_string(i) + ": Kapanmamis %rep blogu (%endrep eksik).");
                }
                if (count > 0 && count <= 100000) {
                    std::ostringstream repSrc;
                    for (int64_t k = 0; k < count; ++k) {
                        for (const auto& bl : body) repSrc << bl << "\n";
                    }
                    out << processInternal(repSrc.str(), filePath, depth + 1);
                }
                continue;
            }
            if (dlo == "%macro") {
                std::istringstream ms(rest);
                MacroDef def;
                ms >> def.name >> def.paramCount;
                bool foundEnd = false;
                while (++i < lines.size()) {
                    std::string t2 = toLower(trim(lines[i]));
                    if (t2 == "%endmacro") { foundEnd = true; break; }
                    def.body.push_back(lines[i]);
                }
                if (def.name.empty()) {
                    errors_.push_back("Satir " + std::to_string(i) + ": %macro adi eksik.");
                } else if (!foundEnd) {
                    errors_.push_back("Satir " + std::to_string(i) + ": Kapanmamis %macro blogu (%endmacro eksik): " + def.name);
                } else {
                    macros_[toLower(def.name)] = def;
                }
                continue;
            }
        }

        if (!isActive()) continue;

        // Check macro invocation
        std::istringstream ls(trimmed);
        std::string firstWord;
        ls >> firstWord;
        auto mIt = macros_.find(toLower(firstWord));
        if (mIt != macros_.end()) {
            std::string argStr;
            std::getline(ls, argStr);
            auto args = splitArgs(trim(argStr));
            const MacroDef& def = mIt->second;
            std::ostringstream expanded;
            std::string macroPrefix = "__zasm_ml" + std::to_string(++macroCounter_) + "_";
            for (const auto& bl : def.body) {
                std::string lineOut = bl;
                // NASM macro-local labels: %%name -> unique global label
                size_t lp = 0;
                while ((lp = lineOut.find("%%", lp)) != std::string::npos) {
                    size_t after = lp + 2;
                    while (after < lineOut.size() && (std::isalnum(static_cast<unsigned char>(lineOut[after])) ||
                                                      lineOut[after] == '_' || lineOut[after] == '.')) ++after;
                    lineOut.replace(lp, 2, macroPrefix);
                    lp += macroPrefix.size();
                }
                for (size_t p = args.size(); p-- > 0; ) {
                    std::string ph = "%" + std::to_string(p + 1);
                    size_t pos = 0;
                    while ((pos = lineOut.find(ph, pos)) != std::string::npos) {
                        size_t after = pos + ph.size();
                        if (after < lineOut.size() && std::isdigit(static_cast<unsigned char>(lineOut[after]))) {
                            pos = after;
                            continue;
                        }
                        lineOut.replace(pos, ph.size(), args[p]);
                        pos += args[p].size();
                    }
                }
                expanded << lineOut << "\n";
            }
            out << processInternal(expanded.str(), filePath, depth + 1);
            continue;
        }

        out << applyDefines(lines[i]) << "\n";
    }

    if (!condStack.empty()) {
        errors_.push_back("Preprocessor: Kapanmamis %if/%ifdef/%ifndef blogu.");
    }
    return out.str();
}

std::string Preprocessor::process(const std::string& source, const std::string& filePath) {
    return processInternal(source, filePath, 0);
}

} // namespace zasm
