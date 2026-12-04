#pragma once
// What the seeds take back from the texture match caches (tex_look.md, seed-retractions-a26): every one a seed brings
// is kept in cache\seed_retractions.txt and taken back once, while A26 is on, after both caches are copied to
// cache\retraction_backup. A26 off at a start puts that copy back.
#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <vector>

class SeedRetractions {
public:
    void Start(const std::wstring& cache_dir); // before the caches load: A26 off and a copy kept puts it back
    void AddLows(uint32_t target, const std::vector<uint32_t>& lows); // a lodcache seed's `retracted` line
    void AddReference(uint32_t target); // a texlook seed's TXLR entry
    void Apply(); // after both caches load: every one not taken back yet, with the copy made first
    void DropBackup(const std::wstring& cache_dir); // the caches are cleared: nothing is left to put back

private:
    void Add(std::string&& line);
    bool Backup(); // caller holds mtx_
    bool Restore(); // caller holds mtx_
    std::wstring dir_;
    std::set<std::string> known_; // "retracted <target> = <low> ..." and "reference <target>", as in the file
    std::set<std::string> applied_; // taken back since the copy was made
    bool backed_up_ = false; // cache\retraction_backup\applied.txt exists
    std::mutex mtx_;
};
inline SeedRetractions g_seed_retractions;
