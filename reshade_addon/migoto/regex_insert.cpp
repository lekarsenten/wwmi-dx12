// regex_insert.cpp -- OURS. See regex_insert.h.
#include "regex_insert.h"
#include "dx11_text.h"

#include <cstdlib>

namespace {

const char kProbeLine[] = "nop";

bool IsDcl(const std::string& line) { return line.rfind("dcl_", 0) == 0; }

bool IsDclTemps(const std::string& line) { return line.rfind("dcl_temps ", 0) == 0; }

// The text's non-empty lines, trimmed, without dcl_temps; `temps` its count (0 without one).
std::vector<std::string> Lines(const std::string& text, unsigned& temps)
{
    std::vector<std::string> out;
    temps = 0;
    size_t b = 0;
    while (b <= text.size()) {
        size_t e = text.find('\n', b);
        if (e == std::string::npos) e = text.size();
        const std::string line = Dx11Trim(text.substr(b, e - b));
        if (IsDclTemps(line))
            temps = (unsigned)std::strtoul(line.c_str() + 10, nullptr, 10);
        else if (!line.empty())
            out.push_back(line);
        b = e + 1;
    }
    return out;
}

struct Added {
    size_t before_index; // the line of `before` it precedes
    std::string line;
};

} // namespace

std::string RegexInsertProbe(const std::string& view)
{
    const size_t ret = view.rfind("\nret");
    if (ret == std::string::npos) return view;
    return view.substr(0, ret + 1) + kProbeLine + "\n" + view.substr(ret + 1);
}

bool RegexInsertFromPatch(const std::string& before, const std::string& after, RegexInsert& out, std::string& why)
{
    out = RegexInsert();
    unsigned before_temps = 0;
    unsigned after_temps = 0;
    const std::vector<std::string> b = Lines(before, before_temps);
    const std::vector<std::string> a = Lines(after, after_temps);
    std::vector<Added> added;
    size_t i = 0;
    for (const std::string& line : a) {
        if (i < b.size() && line == b[i])
            ++i;
        else
            added.push_back({ i, line });
    }
    if (i < b.size()) {
        why = "the replace changes or removes `" + b[i] + "`";
        return false;
    }
    size_t last_dcl = 0;
    bool any_dcl = false;
    size_t ret = b.size();
    for (size_t k = 0; k < b.size(); ++k) {
        if (IsDcl(b[k])) {
            last_dcl = k;
            any_dcl = true;
        }
        if (b[k] == "ret") ret = k;
    }
    const size_t entry = any_dcl ? last_dcl + 1 : 1;
    bool have_code = false;
    size_t code_at = 0;
    for (const Added& ad : added) {
        if (IsDcl(ad.line)) {
            out.decls.push_back(ad.line);
            continue;
        }
        if (have_code && ad.before_index != code_at) {
            why = "the replace adds instructions in two places: before `" + b[code_at] + "` and before `" +
                (ad.before_index < b.size() ? b[ad.before_index] : std::string("the end")) + "`";
            return false;
        }
        have_code = true;
        code_at = ad.before_index;
        out.code.push_back(ad.line);
    }
    out.view_temps = before_temps;
    if (!have_code) return true;
    if (code_at == entry && code_at == ret) {
        why = "no instruction between the declarations and `ret`: patch RegexInsertProbe's text";
        return false;
    }
    if (code_at == entry) {
        out.at = RegexInsertAt::Entry;
        return true;
    }
    if (code_at == ret) {
        out.at = RegexInsertAt::BeforeRet;
        return true;
    }
    why = "the replace adds `" + out.code[0] + "` before `" +
        (code_at < b.size() ? b[code_at] : std::string("the end")) + "`, neither at the entry nor before the final ret";
    return false;
}
