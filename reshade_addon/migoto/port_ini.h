#pragma once
// What port_ini.cpp answers from their parsed ini sections: a section's folder, a file's namespace, every file, the
// file a [CustomShader]'s pixel shader came from.
#include <string>

class CustomShader;

bool PortSectionFolder(const wchar_t* section, std::wstring* ret);
bool PortIniNamespace(const wchar_t* abs_ini_path, std::wstring* ret);
void PortForEachIniFile(void (*cb)(const std::wstring& rel_path, const std::wstring& ns, void* user), void* user);
// The HLSL file the [CustomShader] whose pixel shader is `ps` compiled it from, found as CustomShader::compile finds
// it; false when no [CustomShader] has that pixel shader.
bool PortCustomPixelShaderFile(const void* ps, std::wstring* ret);
// The same file for the [CustomShader] `cs`; false when it has no `ps`.
bool PortCustomShaderPsFile(const CustomShader* cs, std::wstring* ret);
