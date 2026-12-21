#include "diagnostics.h"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace zasm {

static std::string toLowerDiag(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

void DiagnosticEngine::setSource(const std::string& file, const std::string& source) {
    std::vector<std::string> lines;
    std::istringstream iss(source);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    for (auto& entry : sourceCache_) {
        if (entry.first == file) {
            entry.second = std::move(lines);
            return;
        }
    }
    sourceCache_.push_back({file, std::move(lines)});
}

std::string DiagnosticEngine::getLine(const std::string& file, int line) const {
    if (line <= 0) return "";
    for (const auto& entry : sourceCache_) {
        if (entry.first == file) {
            if (static_cast<size_t>(line) <= entry.second.size()) {
                return entry.second[static_cast<size_t>(line - 1)];
            }
            return "";
        }
    }
    return "";
}

void DiagnosticEngine::report(Diagnostic d) {
    if (d.severity == DiagSeverity::Error) {
        errorCount_++;
        if (errorCount_ > maxErrors_) {
            if (!truncatedNotified_) {
                truncatedNotified_ = true;
                Diagnostic note;
                note.severity = DiagSeverity::Note;
                note.phase = "compiler";
                note.message = "Cok fazla hata olustu (limit: " + std::to_string(maxErrors_) +
                               "). Kalan hatalar gizlendi.";
                items_.push_back(note);
            }
            return;
        }
    } else if (d.severity == DiagSeverity::Warning) {
        warningCount_++;
    }

    if (d.snippet.empty() && !d.file.empty() && d.line > 0) {
        d.snippet = getLine(d.file, d.line);
    }
    items_.push_back(std::move(d));
}

void DiagnosticEngine::error(const std::string& code, const std::string& phase,
                             const std::string& file, int line, int col, int len,
                             const std::string& message,
                             const std::string& suggestion, const std::string& note) {
    Diagnostic d;
    d.severity = DiagSeverity::Error;
    d.code = code;
    d.phase = phase;
    d.file = file;
    d.line = line;
    d.column = col;
    d.length = len < 1 ? 1 : len;
    d.message = message;
    d.suggestion = suggestion;
    d.note = note;
    report(std::move(d));
}

void DiagnosticEngine::warning(const std::string& code, const std::string& phase,
                               const std::string& file, int line, int col, int len,
                               const std::string& message,
                               const std::string& suggestion, const std::string& note) {
    Diagnostic d;
    d.severity = DiagSeverity::Warning;
    d.code = code;
    d.phase = phase;
    d.file = file;
    d.line = line;
    d.column = col;
    d.length = len < 1 ? 1 : len;
    d.message = message;
    d.suggestion = suggestion;
    d.note = note;
    report(std::move(d));
}

void DiagnosticEngine::clear() {
    items_.clear();
    errorCount_ = 0;
    warningCount_ = 0;
    truncatedNotified_ = false;
}

std::string DiagnosticEngine::severityLabel(DiagSeverity s) {
    switch (s) {
        case DiagSeverity::Error:   return "HATA";
        case DiagSeverity::Warning: return "UYARI";
        case DiagSeverity::Note:    return "NOT";
        case DiagSeverity::Hint:    return "IPUCU";
    }
    return "BILGI";
}

std::string DiagnosticEngine::formatOne(const Diagnostic& d, bool useColor) const {
    const char* reset   = useColor ? "\033[0m" : "";
    const char* bold    = useColor ? "\033[1m" : "";
    const char* dim     = useColor ? "\033[2m" : "";
    const char* red     = useColor ? "\033[1;31m" : "";
    const char* yellow  = useColor ? "\033[1;33m" : "";
    const char* cyan    = useColor ? "\033[1;36m" : "";
    const char* green   = useColor ? "\033[1;32m" : "";
    const char* blue    = useColor ? "\033[1;34m" : "";

    const char* sevColor = reset;
    if (d.severity == DiagSeverity::Error) sevColor = red;
    else if (d.severity == DiagSeverity::Warning) sevColor = yellow;
    else if (d.severity == DiagSeverity::Note) sevColor = cyan;
    else if (d.severity == DiagSeverity::Hint) sevColor = green;

    std::ostringstream oss;

    // Header: HATA[E4001] (encoder): message
    oss << sevColor << severityLabel(d.severity);
    if (!d.code.empty()) oss << "[" << d.code << "]";
    oss << reset;
    if (!d.phase.empty()) oss << dim << " (" << d.phase << ")" << reset;
    oss << bold << ": " << d.message << reset << "\n";

    // Location line
    if (!d.file.empty() || d.line > 0) {
        oss << "  " << blue << "-->" << reset << " ";
        if (!d.file.empty()) oss << d.file;
        else oss << "<girdi>";
        if (d.line > 0) {
            oss << ":" << d.line;
            if (d.column > 0) oss << ":" << d.column;
        }
        oss << "\n";
    }

    // Source snippet + caret
    if (!d.snippet.empty() && d.line > 0) {
        std::string lineStr = std::to_string(d.line);
        std::string pad(lineStr.size(), ' ');

        // Optional context line before
        if (d.line > 1 && !d.file.empty()) {
            std::string prev = getLine(d.file, d.line - 1);
            if (!prev.empty()) {
                oss << "  " << blue << std::string(lineStr.size() - std::min(lineStr.size(), std::to_string(d.line - 1).size()), ' ')
                    << (d.line - 1) << " | " << reset << dim << prev << reset << "\n";
            }
        }

        oss << "  " << blue << pad << " | " << reset << "\n";
        oss << "  " << blue << lineStr << " | " << reset << d.snippet << "\n";

        // Caret line
        int col = d.column > 0 ? d.column - 1 : 0;
        if (col == 0) {
            // Skip leading whitespace for better visual alignment when column is 0
            while (col < static_cast<int>(d.snippet.size()) &&
                   (d.snippet[col] == ' ' || d.snippet[col] == '\t')) {
                col++;
            }
        }
        int caretLen = d.length > 0 ? d.length : 1;
        if (d.column == 0 && col < static_cast<int>(d.snippet.size())) {
            // Highlight up to end of first non-comment token-ish segment
            int end = col;
            while (end < static_cast<int>(d.snippet.size()) && d.snippet[end] != ';') end++;
            while (end > col && std::isspace(static_cast<unsigned char>(d.snippet[end - 1]))) end--;
            if (end > col) caretLen = end - col;
        }

        oss << "  " << blue << pad << " | " << reset;
        for (int i = 0; i < col && i < static_cast<int>(d.snippet.size()); ++i) {
            oss << (d.snippet[i] == '\t' ? '\t' : ' ');
        }
        oss << sevColor;
        for (int i = 0; i < caretLen; ++i) oss << '^';
        oss << reset << "\n";
    }

    if (!d.suggestion.empty()) {
        oss << "  " << green << "= oneri: " << reset << d.suggestion << "\n";
    }
    if (!d.note.empty()) {
        oss << "  " << cyan << "= not: " << reset << d.note << "\n";
    }

    return oss.str();
}

std::string DiagnosticEngine::formatAll(ColorMode colorMode, bool isTty) const {
    bool useColor = false;
    if (colorMode == ColorMode::Always) useColor = true;
    else if (colorMode == ColorMode::Auto) useColor = isTty;

    std::ostringstream oss;
    for (size_t i = 0; i < items_.size(); ++i) {
        if (i > 0) oss << "\n";
        oss << formatOne(items_[i], useColor);
    }
    return oss.str();
}

std::string DiagnosticEngine::formatPlain() const {
    return formatAll(ColorMode::Never, false);
}

std::string DiagnosticEngine::jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out;
}

std::string DiagnosticEngine::formatJson() const {
    std::ostringstream oss;
    oss << "{\n  \"error_count\": " << errorCount_
        << ",\n  \"warning_count\": " << warningCount_
        << ",\n  \"diagnostics\": [\n";
    for (size_t i = 0; i < items_.size(); ++i) {
        const auto& d = items_[i];
        std::string sev = "info";
        if (d.severity == DiagSeverity::Error) sev = "error";
        else if (d.severity == DiagSeverity::Warning) sev = "warning";
        else if (d.severity == DiagSeverity::Note) sev = "note";
        else if (d.severity == DiagSeverity::Hint) sev = "hint";

        oss << "    {\n"
            << "      \"severity\": \"" << sev << "\",\n"
            << "      \"code\": \"" << jsonEscape(d.code) << "\",\n"
            << "      \"phase\": \"" << jsonEscape(d.phase) << "\",\n"
            << "      \"file\": \"" << jsonEscape(d.file) << "\",\n"
            << "      \"line\": " << d.line << ",\n"
            << "      \"column\": " << d.column << ",\n"
            << "      \"length\": " << d.length << ",\n"
            << "      \"message\": \"" << jsonEscape(d.message) << "\",\n"
            << "      \"snippet\": \"" << jsonEscape(d.snippet) << "\",\n"
            << "      \"suggestion\": \"" << jsonEscape(d.suggestion) << "\",\n"
            << "      \"note\": \"" << jsonEscape(d.note) << "\"\n"
            << "    }" << (i + 1 < items_.size() ? "," : "") << "\n";
    }
    oss << "  ]\n}\n";
    return oss.str();
}

int DiagnosticEngine::levenshtein(const std::string& a, const std::string& b) {
    const size_t n = a.size();
    const size_t m = b.size();
    if (n == 0) return static_cast<int>(m);
    if (m == 0) return static_cast<int>(n);

    std::vector<int> prev(m + 1), cur(m + 1);
    for (size_t j = 0; j <= m; ++j) prev[j] = static_cast<int>(j);
    for (size_t i = 1; i <= n; ++i) {
        cur[0] = static_cast<int>(i);
        for (size_t j = 1; j <= m; ++j) {
            int cost = (std::tolower(static_cast<unsigned char>(a[i - 1])) ==
                        std::tolower(static_cast<unsigned char>(b[j - 1]))) ? 0 : 1;
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
        }
        prev.swap(cur);
    }
    return prev[m];
}

std::string DiagnosticEngine::findClosest(const std::string& target,
                                          const std::vector<std::string>& candidates,
                                          int maxDist) {
    if (target.empty()) return "";
    std::string lo = toLowerDiag(target);
    int bestDist = maxDist + 1;
    std::string best;
    for (const auto& cand : candidates) {
        if (std::abs(static_cast<int>(cand.size()) - static_cast<int>(lo.size())) > maxDist) {
            continue;
        }
        int dist = levenshtein(lo, cand);
        if (dist > 0 && dist < bestDist) {
            bestDist = dist;
            best = cand;
        }
    }
    return best;
}

} // namespace zasm
