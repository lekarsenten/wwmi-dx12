#pragma once
// Small answers several modules need, each given in one place: the game's folder, the date and time as text, byte
// counts as MiB and GiB, text between Windows' wide form and UTF-8.
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <string>

// The game exe's folder, with its trailing separator: the ini, the logs and the reports a player sends are there,
// wherever ReShade loads addons from.
inline const std::wstring& GameDir()
{
    static const std::wstring dir = [] {
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        wchar_t* const slash = wcsrchr(exe, L'\\');
        if (slash != nullptr) slash[1] = L'\0';
        return std::wstring(exe);
    }();
    return dir;
}

inline std::wstring FileStamp() // yyyyMMdd_HHmmss, for a file's name
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t b[32];
    swprintf_s(b, L"%04u%02u%02u_%02u%02u%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return b;
}

inline std::string TextStamp() // yyyy-MM-dd HH:mm:ss, for what is written inside a file
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    char b[32];
    sprintf_s(b, "%04u-%02u-%02u %02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return b;
}

// Whole numbers for arithmetic, doubles for text (bytes / kGiB).
inline constexpr uint64_t kMiBytes = 1ull << 20;
inline constexpr uint64_t kGiBytes = 1ull << 30;
inline constexpr double kMiB = 1048576.0;
inline constexpr double kGiB = 1073741824.0;

inline std::string Utf8(const std::wstring& w)
{
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

inline std::wstring Wide(const std::string& s)
{
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
