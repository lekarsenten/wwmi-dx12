#include "regex_fit.h"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <tuple>
#include <utility>

namespace {

const std::string kViewEnd = "ret\n";

int Match(pcre2_code* re, const std::string& text, size_t len, uint32_t options, pcre2_match_context* ctx)
{
    pcre2_match_data* md = pcre2_match_data_create_from_pattern(re, nullptr);
    const int rc = pcre2_match(re, (PCRE2_SPTR)text.c_str(), len, 0, options, md, ctx);
    pcre2_match_data_free(md);
    return rc;
}

bool StartsCaseless(const std::string& t, size_t pos, const char* word)
{
    const size_t n = std::strlen(word);
    if (t.size() - pos < n) return false;
    for (size_t i = 0; i < n; ++i)
        if (std::tolower((unsigned char)t[pos + i]) != word[i]) return false;
    return true;
}

// The item at `pos` is what the match waits for when the view runs out. Structure (groups, alternatives, anchors,
// wildcards) leads to the item that waits; a declaration line other than the ones fxc writes after the signatures
// cannot come later; anything else may be in the instructions.
bool WaitsForBody(const std::string& t, size_t pos)
{
    if (pos >= t.size()) return false;
    if (std::strchr(".()|^$", t[pos])) return false;
    if (StartsCaseless(t, pos, "dcl_"))
        return StartsCaseless(t, pos, "dcl_temps") || StartsCaseless(t, pos, "dcl_indexabletemp") ||
            StartsCaseless(t, pos, "dcl_immediateconstantbuffer");
    return true;
}

struct ProbeRun {
    size_t end = 0;
    const std::string* text = nullptr;
    bool body = false;
};

int OnCallout(pcre2_callout_block* cb, void* user)
{
    ProbeRun& run = *static_cast<ProbeRun*>(user);
    if (cb->current_position == run.end && WaitsForBody(*run.text, cb->pattern_position)) run.body = true;
    return 0;
}

bool WaitsForInstructions(const RegexFitPattern& p, const std::string& view, size_t decls)
{
    if (!p.probe) return true;
    ProbeRun run;
    run.end = decls;
    run.text = &p.text;
    pcre2_match_context* ctx = pcre2_match_context_create(nullptr);
    pcre2_set_callout(ctx, OnCallout, &run);
    const int rc = Match(p.probe, view, decls, PCRE2_PARTIAL_HARD, ctx);
    pcre2_match_context_free(ctx);
    if (rc >= 0) return true;
    return rc == PCRE2_ERROR_PARTIAL && run.body;
}

// The pattern's text outside every group: what each match contains. False on an alternative at that level.
bool TopLevel(const std::string& t, std::string& top)
{
    int depth = 0;
    bool in_class = false;
    for (size_t i = 0; i < t.size(); ++i) {
        const char c = t[i];
        if (c == '\\' && i + 1 < t.size()) {
            if (depth == 0) top.append(t, i, 2);
            ++i;
            continue;
        }
        if (in_class) {
            if (c == ']') in_class = false;
            if (depth == 0) top += c;
            continue;
        }
        if (c == '[') {
            in_class = true;
            if (depth == 0) top += c;
            continue;
        }
        if (c == '(') {
            ++depth;
            continue;
        }
        if (c == ')') {
            if (depth > 0) --depth;
            continue;
        }
        if (c == '|' && depth == 0) return false;
        if (depth == 0) top += c;
    }
    return true;
}

// The pattern's lines: 3DMigoto joins the ini lines with nothing between them, each ending in an escaped newline.
std::vector<std::string> Pieces(const std::string& t)
{
    std::vector<std::string> out;
    size_t at = 0;
    for (;;) {
        const size_t nl = t.find("\\n", at);
        out.push_back(t.substr(at, nl == std::string::npos ? std::string::npos : nl - at));
        if (nl == std::string::npos) return out;
        at = nl + 2;
    }
}

// A line as the assembly text it matches: inline options and escapes of punctuation gone, lower case, the regex
// syntax before the opcode off.
std::string Plain(const std::string& piece)
{
    std::string s;
    for (size_t i = 0; i < piece.size(); ++i) {
        if (piece.compare(i, 2, "(?") == 0) {
            size_t j = i + 2;
            while (j < piece.size() && std::isalpha((unsigned char)piece[j])) ++j;
            if (j > i + 2 && j < piece.size() && piece[j] == ')') {
                i = j;
                continue;
            }
        }
        if (piece[i] == '\\' && i + 1 < piece.size() && !std::isalnum((unsigned char)piece[i + 1])) ++i;
        s += (char)std::tolower((unsigned char)piece[i]);
    }
    size_t a = 0;
    while (a < s.size() && !std::isalpha((unsigned char)s[a])) ++a;
    return s.substr(a);
}

// The opcode of an instruction line; empty for a declaration or what is not a line of assembly.
std::string Opcode(const std::string& p)
{
    size_t n = 0;
    while (n < p.size() && (std::isalnum((unsigned char)p[n]) || p[n] == '_')) ++n;
    if (n < 2 || p.rfind("dcl_", 0) == 0) return {};
    if (n < p.size() && p[n] != ' ' && p[n] != '(') return {};
    return p.substr(0, n);
}

// Not an item a quantifier makes optional.
bool Required(const std::string& p, size_t after)
{
    return after >= p.size() || !std::strchr("?*{", p[after]);
}

void CbReads(const std::string& p, std::vector<std::tuple<unsigned, unsigned, unsigned>>& out)
{
    for (size_t i = p.find("cb"); i != std::string::npos; i = p.find("cb", i + 2)) {
        if (i > 0 && (std::isalnum((unsigned char)p[i - 1]) || p[i - 1] == '_')) continue;
        char* e = nullptr;
        if (!std::isdigit((unsigned char)p[i + 2])) continue;
        const unsigned reg = (unsigned)std::strtoul(p.c_str() + i + 2, &e, 10);
        if (*e != '[' || !std::isdigit((unsigned char)e[1])) continue;
        const unsigned row = (unsigned)std::strtoul(e + 1, &e, 10);
        if (e[0] != ']' || e[1] != '.') continue;
        const size_t sw = (size_t)(e + 2 - p.c_str());
        size_t n = 0;
        while (sw + n < p.size() && n < 5 && std::strchr("xyzw", p[sw + n])) ++n;
        if (n == 0 || n > 4 || !Required(p, sw + n) || (sw + n < p.size() && std::isalpha((unsigned char)p[sw + n])))
            continue;
        for (size_t c = 0; c < n; ++c) out.push_back({ reg, row, (unsigned)(std::strchr("xyzw", p[sw + c]) - "xyzw") });
    }
}

void TextureOps(const std::string& p, const std::string& opcode, std::vector<std::pair<std::string, unsigned>>& out)
{
    static const std::map<std::string, std::string> kDxil = {
        { "sample", "sample" },
        { "sample_b", "sampleBias" },
        { "sample_l", "sampleLevel" },
        { "sample_d", "sampleGrad" },
        { "sample_c", "sampleCmp" },
        { "sample_c_lz", "sampleCmpLevelZero" },
        { "ld", "textureLoad" },
        { "ld_ms", "textureLoad" },
        { "gather4", "textureGather" },
        { "gather4_c", "textureGatherCmp" },
    };
    std::string op = opcode;
    for (const char* infix : { "_indexable", "_aoffimmi" }) {
        const size_t at = op.find(infix);
        if (at != std::string::npos) op.erase(at, std::strlen(infix));
    }
    const auto it = kDxil.find(op);
    if (it == kDxil.end() || p.find("(buffer)") != std::string::npos) return;
    for (size_t i = 1; i + 1 < p.size(); ++i) {
        if (p[i] != 't' || (p[i - 1] != ' ' && p[i - 1] != ',') || !std::isdigit((unsigned char)p[i + 1])) continue;
        char* e = nullptr;
        const unsigned reg = (unsigned)std::strtoul(p.c_str() + i + 1, &e, 10);
        if (*e == '.') out.push_back({ it->second, reg });
    }
}

void Literals(const std::string& p, std::vector<uint32_t>& out)
{
    for (size_t i = p.find("l("); i != std::string::npos; i = p.find("l(", i + 2)) {
        if (i > 0 && (std::isalnum((unsigned char)p[i - 1]) || p[i - 1] == '_')) continue;
        const size_t close = p.find(')', i);
        if (close == std::string::npos || !Required(p, close + 1)) continue;
        size_t at = i + 2;
        while (at < close) {
            size_t comma = p.find(',', at);
            if (comma == std::string::npos || comma > close) comma = close;
            const std::string tok = p.substr(at, comma - at);
            at = comma + 1;
            if (tok.find('.') == std::string::npos) continue;
            char* e = nullptr;
            const double d = std::strtod(tok.c_str(), &e);
            while (*e == ' ') ++e;
            if (*e || e == tok.c_str() || d == 0 || std::fabs(d) == 1) continue;
            out.push_back(RegexBodyFloat(d));
        }
    }
}

template <class T>
bool Includes(const std::vector<T>& have, const std::vector<T>& want)
{
    return std::includes(have.begin(), have.end(), want.begin(), want.end());
}

RegexFit Reads(const RegexBody& needs, const RegexBody& body)
{
    if (!Includes(body.cb, needs.cb) || !Includes(body.textures, needs.textures)) return RegexFit::No;
    return Includes(body.floats, needs.floats) ? RegexFit::Yes : RegexFit::Maybe;
}

} // namespace

bool RegexFitNeeds(const std::string& text, RegexBody& needs)
{
    needs = RegexBody{};
    if (text.empty()) return false;
    size_t lines = 0;
    for (const std::string& piece : Pieces(text))
        if (!Opcode(Plain(piece)).empty()) ++lines;
    std::string top;
    if (!TopLevel(text, top)) return false;
    for (const std::string& piece : Pieces(top)) {
        const std::string p = Plain(piece);
        const std::string op = Opcode(p);
        if (op.empty() || op == "ret") continue;
        CbReads(p, needs.cb);
        TextureOps(p, op, needs.textures);
        Literals(p, needs.floats);
    }
    RegexBodySort(needs);
    return lines == 0 || !needs.cb.empty() || !needs.textures.empty() || !needs.floats.empty();
}

pcre2_code* RegexFitProbe(const std::string& text)
{
    int err = 0;
    PCRE2_SIZE off = 0;
    return pcre2_compile((PCRE2_SPTR)text.c_str(), text.size(),
        PCRE2_CASELESS | PCRE2_MULTILINE | PCRE2_AUTO_CALLOUT | PCRE2_NO_START_OPTIMIZE | PCRE2_NO_AUTO_POSSESS, &err,
        &off, nullptr);
}

RegexFit RegexGroupFit(const std::vector<RegexFitPattern>& patterns, const std::string& view, const RegexBody* body,
    bool* by_body)
{
    if (by_body) *by_body = false;
    if (patterns.empty()) return RegexFit::No;
    const bool ends = view.size() >= kViewEnd.size() &&
        view.compare(view.size() - kViewEnd.size(), kViewEnd.size(), kViewEnd) == 0;
    const size_t decls = ends ? view.size() - kViewEnd.size() : view.size();
    RegexFit fit = RegexFit::Yes;
    for (const RegexFitPattern& p : patterns) {
        if (Match(p.code, view, view.size(), 0, nullptr) >= 0) continue;
        const int rc = Match(p.code, view, decls, PCRE2_PARTIAL_HARD, nullptr);
        if (rc < 0 && rc != PCRE2_ERROR_PARTIAL) return RegexFit::No;
        if (!WaitsForInstructions(p, view, decls)) return RegexFit::No;
        const RegexFit reads = body && p.needs_known ? Reads(p.needs, *body) : RegexFit::Maybe;
        if (reads == RegexFit::No) return RegexFit::No;
        if (reads == RegexFit::Maybe) fit = RegexFit::Maybe;
        if (by_body) *by_body = true;
    }
    return fit;
}
