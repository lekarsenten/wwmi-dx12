// regex_fit.h -- OURS. How a [ShaderRegex*] group's patterns fit the DX11 view of a DX12 shader (regex_view.h).
//
// The view holds the declarations and `ret`, not the instructions. A pattern either matches it, cannot match the
// DX11 text whatever its instructions are, or stops matching only where the instructions begin. Then what its
// instruction lines read is compared with what the shader's instructions read (regex_body.h); when that cannot
// decide, DX11 may or may not have matched, and this says Maybe. tools\shader_regex_test builds it into the offline
// harness.
#pragma once
#ifndef PCRE2_CODE_UNIT_WIDTH
#define PCRE2_CODE_UNIT_WIDTH 8
#endif
#ifndef PCRE2_STATIC
#define PCRE2_STATIC
#endif
#include <pcre2.h>

#include "regex_body.h"

#include <string>
#include <vector>

enum class RegexFit { No, Maybe, Yes };

struct RegexFitPattern {
    pcre2_code* code = nullptr;  // as 3DMigoto compiles it
    pcre2_code* probe = nullptr; // the same text with a callout before every item; null when the text is unknown
    std::string text;
    RegexBody needs;          // what its instruction lines read (RegexFitNeeds)
    bool needs_known = false; // RegexFitNeeds' answer
};

// The probe for `text`, compiled with 3DMigoto's flags; null if PCRE2 rejects it. The caller frees it.
pcre2_code* RegexFitProbe(const std::string& text);

// What the instruction lines of `text` read, from the parts every match contains (outside groups). True when that
// can settle a partial match: the pattern has no instruction line, or its lines name something read. False on an
// alternative at the top or when its instruction lines name nothing the body records.
bool RegexFitNeeds(const std::string& text, RegexBody& needs);

// Every pattern must match, as 3DMigoto requires of a group; with no pattern, No where 3DMigoto takes every shader of
// the model (port_parse_index.md a-group-with-no-pattern-links-nothing). A pattern that runs out of view while it still waits
// for a declaration line cannot match on DX11 either (the instructions hold none): No, not Maybe. One that waits for
// the instructions is No when `body` lacks a constant-buffer element or texture operation it needs, Yes when `body`
// has all it needs, else Maybe (a float literal missing: compilers fold constants differently). Without a probe, any
// partial match is Maybe. Partial matching runs on the interpreter unless `code` was JIT-compiled with
// PCRE2_JIT_PARTIAL_HARD as well. `by_body`, when given: whether a pattern ran into the instructions, so what the
// shader reads settled it rather than the view.
RegexFit RegexGroupFit(const std::vector<RegexFitPattern>& patterns, const std::string& view, const RegexBody* body,
    bool* by_body = nullptr);
