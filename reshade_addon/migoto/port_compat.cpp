#include "port_compat.h"
#include <mutex>
#include <string>

namespace MigotoPort {

namespace {
std::mutex& Mtx()
{
    static std::mutex* m = new std::mutex();
    return *m;
}
std::wstring& IniRootStore()
{
    static auto* s = new std::wstring();
    return *s;
}
} // namespace

void SetIniRoot(const wchar_t* dir)
{
    std::lock_guard<std::mutex> l(Mtx());
    if (!dir || !*dir) {
        IniRootStore().clear();
        return;
    }
    std::wstring d(dir);
    if (d.back() != L'\\' && d.back() != L'/') d += L'\\'; // their code appends the filename directly
    IniRootStore() = d;
}

const wchar_t* IniRoot()
{
    std::lock_guard<std::mutex> l(Mtx());
    return IniRootStore().empty() ? nullptr : IniRootStore().c_str();
}

void MigotoDir(wchar_t* out, unsigned long count)
{
    if (out && count) wcsncpy_s(out, count, MigotoDir().c_str(), _TRUNCATE);
}

std::wstring MigotoDir()
{
    if (const wchar_t* root = IniRoot()) return root;
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = PortRealGetModuleFileNameW(migoto_handle, path.data(), (DWORD)path.size());
        if (!n) return {};
        if (n < path.size()) {
            path.resize(n);
            break;
        }
        path.resize(path.size() * 2);
    }
    return path.substr(0, path.rfind(L'\\') + 1);
}

} // namespace MigotoPort
