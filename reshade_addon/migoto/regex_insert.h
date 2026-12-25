// regex_insert.h -- OURS. What a mod's [ShaderRegex*] replace adds to a shader, read off its DX11 view before and
// after 3DMigoto's patch: the declarations it inserts, and the instructions it puts at the entry or before the final
// `ret`. The translator (rabbitfx/regex_dxil.h) places those in the DXIL. std only: offline harnesses build it.
#pragma once
#include <string>
#include <vector>

enum class RegexInsertAt { Entry, BeforeRet };

struct RegexInsert {
    RegexInsertAt at = RegexInsertAt::BeforeRet;
    std::vector<std::string> decls; // new dcl_* lines, as the patch wrote them
    std::vector<std::string> code; // new instruction lines, in order
    unsigned view_temps = 0; // the view's dcl_temps: r<n> at or above it is the group's own temp
};

// The view has no instructions, so its entry and its final `ret` are one place: the probe puts one instruction line
// between them. Patch the probe, not the view, when the insert's position matters.
std::string RegexInsertProbe(const std::string& view);

// `after` must be `before` with lines only added (dcl_temps may change). Added dcl_ lines are `decls`; the other
// added lines must form one run, right after the last dcl_ line (Entry) or right before the final `ret` (BeforeRet).
// False, `why` naming the first offending line, otherwise.
bool RegexInsertFromPatch(const std::string& before, const std::string& after, RegexInsert& out, std::string& why);
