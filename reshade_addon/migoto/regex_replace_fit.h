// regex_replace_fit.h -- OURS. Whether a game DX12 pixel shader writes its targets as the shader a [CustomShader]
// replacement was written for. A [ShaderRegex*] group whose pattern names instructions fits a DX12 shader by what its
// instructions read, not their order (regex_fit.h), so it can fit sibling shaders DX11's pattern does not match: an
// additive variant writes alpha as a literal 0 where the replaced shader computes it, and the replacement draws its
// quad opaque. A 3DMigoto decompiled replacement keeps the DX11 assembly of the shader it replaces; its target writes
// are compared with the DX12 shader's (regex_body.h). Self-contained (std only): tools\shader_regex_test builds it.
#pragma once
#include "regex_body.h"

#include <string>
#include <vector>

// The DX11 assembly kept in a replacement file: its target writes. False when the file keeps none.
bool RegexReplaceRefParse(const std::string& file_text, std::vector<RegexBodyStore>& out);

// Empty when `body` writes every target component as `ref` does (the same literal, or computed, or not at all);
// otherwise the first difference.
std::string RegexReplaceDiffers(const std::vector<RegexBodyStore>& ref, const RegexBody& body);
