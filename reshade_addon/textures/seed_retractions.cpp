// What the seeds take back, kept, applied once behind a copy of both caches, and undone by A26. See the header.
#include "seed_retractions.h"
#include "shipped_matches.h"
#include "tex_lod.h"
#include "tex_look.h"
#include "../core/log.h"
#include "../addon/settings.h"
#include <windows.h>
#include <share.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
constexpr const wchar_t* kCaches[] = { kTexLodCacheFile, kTexLookFile };

std::wstring KnownPath(const std::wstring& dir)
{
    return dir + L"\\seed_retractions.txt";
}

std::wstring BackupDir(const std::wstring& dir)
{
    return dir + L"\\retraction_backup";
}

std::wstring AppliedPath(const std::wstring& dir)
{
    return BackupDir(dir) + L"\\applied.txt";
}

bool IsFile(const std::wstring& path)
{
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::set<std::string> ReadLines(const std::wstring& path)
{
    std::set<std::string> lines;
    FILE* f = _wfsopen(path.c_str(), L"rb", _SH_DENYNO);
    if (!f) return lines;
    char b[4096];
    while (fgets(b, sizeof b, f)) {
        size_t n = strlen(b);
        while (n && (b[n - 1] == '\n' || b[n - 1] == '\r')) b[--n] = 0;
        if (n && b[0] != ';') lines.emplace(b);
    }
    fclose(f);
    return lines;
}

bool WriteLines(const std::wstring& path, const std::set<std::string>& lines)
{
    const std::wstring tmp = path + L".tmp";
    FILE* f = _wfsopen(tmp.c_str(), L"wb", _SH_DENYNO);
    if (!f) return false;
    bool ok = true;
    for (const std::string& line : lines) ok = ok && fprintf(f, "%s\r\n", line.c_str()) > 0;
    ok = fclose(f) == 0 && ok;
    return ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

// "retracted <target> = <low> ...": the target and its lows; false for any other line.
bool ParseLows(const std::string& line, uint32_t& target, std::vector<uint32_t>& lows)
{
    if (line.compare(0, 9, "retracted") != 0) return false;
    char* end = nullptr;
    target = (uint32_t)strtoul(line.c_str() + 9, &end, 16);
    const char* p = strchr(end, '=');
    if (!target || !p) return false;
    for (++p;;) {
        const unsigned long low = strtoul(p, &end, 16);
        if (end == p) break;
        if (low) lows.push_back((uint32_t)low);
        p = end;
    }
    return true;
}

bool ParseReference(const std::string& line, uint32_t& target)
{
    if (line.compare(0, 9, "reference") != 0) return false;
    target = (uint32_t)strtoul(line.c_str() + 9, nullptr, 16);
    return target != 0;
}
} // namespace

void SeedRetractions::Start(const std::wstring& cache_dir)
{
    std::lock_guard l(mtx_);
    dir_ = cache_dir;
    known_ = ReadLines(KnownPath(dir_));
    backed_up_ = IsFile(AppliedPath(dir_));
    applied_ = backed_up_ ? ReadLines(AppliedPath(dir_)) : std::set<std::string>{};
    if (g_settings.seed_retractions || !backed_up_) return;
    if (Restore())
        logger::write("TexMatches: A26 off -- the texture match caches are back as they were before %zu take-back(s); "
                      "the shipped texture matches are taken again, without them",
            applied_.size());
    else
        logger::write("TexMatches: A26 off, but the copy in %S cannot be put back (err %lu) -- tried again next start",
            BackupDir(dir_).c_str(), GetLastError());
    applied_.clear();
}

bool SeedRetractions::Restore()
{ // caller holds mtx_
    for (const wchar_t* name : kCaches) {
        const std::wstring cache = dir_ + L"\\" + name;
        const std::wstring copy = BackupDir(dir_) + L"\\" + name;
        if (IsFile(copy) ? !MoveFileExW(copy.c_str(), cache.c_str(), MOVEFILE_REPLACE_EXISTING)
                         : IsFile(cache) && !DeleteFileW(cache.c_str()))
            return false;
    }
    g_shipped_matches.Forget(dir_);
    DeleteFileW(AppliedPath(dir_).c_str());
    RemoveDirectoryW(BackupDir(dir_).c_str());
    backed_up_ = false;
    return true;
}

bool SeedRetractions::Backup()
{ // caller holds mtx_
    const std::wstring to = BackupDir(dir_);
    if (!CreateDirectoryW(to.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
    for (const wchar_t* name : kCaches) {
        const std::wstring cache = dir_ + L"\\" + name;
        const std::wstring copy = to + L"\\" + name;
        if (IsFile(cache) ? !CopyFileW(cache.c_str(), copy.c_str(), FALSE) : IsFile(copy) && !DeleteFileW(copy.c_str()))
            return false;
    }
    if (!WriteLines(AppliedPath(dir_), {})) return false;
    backed_up_ = true;
    return true;
}

void SeedRetractions::Add(std::string&& line)
{
    std::lock_guard l(mtx_);
    if (dir_.empty() || !known_.insert(std::move(line)).second) return;
    if (!WriteLines(KnownPath(dir_), known_))
        logger::write("TexMatches: %S cannot be written (err %lu) -- a seed's take-back is kept for this session only",
            KnownPath(dir_).c_str(), GetLastError());
}

void SeedRetractions::AddLows(uint32_t target, const std::vector<uint32_t>& lows)
{
    std::set<uint32_t> sorted(lows.begin(), lows.end());
    char b[16];
    snprintf(b, sizeof b, "%08x =", target);
    std::string line = std::string("retracted ") + b;
    for (uint32_t low : sorted) {
        snprintf(b, sizeof b, " %08x", low);
        line += b;
    }
    Add(std::move(line));
}

void SeedRetractions::AddReference(uint32_t target)
{
    char b[24];
    snprintf(b, sizeof b, "reference %08x", target);
    Add(b);
}

void SeedRetractions::Apply()
{
    std::vector<std::string> pending;
    {
        std::lock_guard l(mtx_);
        if (!g_settings.seed_retractions || !g_settings.texlod_cache || dir_.empty()) return;
        for (const std::string& line : known_)
            if (applied_.count(line) == 0) pending.push_back(line);
        if (pending.empty()) return;
        if (!backed_up_ && !Backup()) {
            logger::write("TexMatches: the texture match caches cannot be copied to %S (err %lu) -- %zu take-back(s) "
                          "left for the next start",
                BackupDir(dir_).c_str(), GetLastError(), pending.size());
            return;
        }
    }
    size_t lows = 0;
    std::vector<uint32_t> targets;
    for (const std::string& line : pending) {
        uint32_t target = 0;
        std::vector<uint32_t> of;
        if (ParseLows(line, target, of))
            lows += g_tex_lod.RetractLows(target, of);
        else if (ParseReference(line, target))
            targets.push_back(target);
    }
    if (!targets.empty()) {
        g_tex_look.Retract(targets);
        g_tex_lod.LookalikesRetracted(targets);
    }
    std::lock_guard l(mtx_);
    applied_.insert(pending.begin(), pending.end());
    const bool kept = WriteLines(AppliedPath(dir_), applied_);
    logger::write("TexMatches: %zu take-back(s) applied: %zu proven low(s) dropped, %zu reference(s) taken back; the "
                  "caches as they were are in %S%s",
        pending.size(), lows, targets.size(), BackupDir(dir_).c_str(),
        kept ? "" : " (the list of what was applied cannot be written: applied again next start)");
}

void SeedRetractions::DropBackup(const std::wstring& cache_dir)
{
    std::lock_guard l(mtx_);
    for (const wchar_t* name : kCaches) DeleteFileW((BackupDir(cache_dir) + L"\\" + name).c_str());
    DeleteFileW(AppliedPath(cache_dir).c_str());
    RemoveDirectoryW(BackupDir(cache_dir).c_str());
    backed_up_ = false;
    applied_.clear();
}
