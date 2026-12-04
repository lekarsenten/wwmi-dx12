#include "addon.h"

Addon g_addon;

#ifdef WWMI_DEBUG
std::wstring Addon::LogsDir() const
{
    if (data_dir.empty()) return {};
    const std::wstring dir = data_dir + L"\\logs";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}
#endif
