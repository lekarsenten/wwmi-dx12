#pragma once
#include <string>

constexpr int kTexGameShareMin = 10;
constexpr int kTexGameShareMax = 80;
constexpr int kWeatherTransitionMin = 1;
constexpr int kWeatherTransitionMax = 180;
constexpr int kWeatherTransitionDefault = 60;
constexpr int kCharLightsStrengthMax = 300;

struct AddonSettings {
    bool decensor = false;
    bool hide_uid = false; // A5: the UID cut out of the UI text (hud/uid_hide.h)
    bool hide_char_outlines = false; // A6: the characters' outline pass not drawn (hud/outline_hide.h)
    bool match_weather = false; // A27: matcap mods show in rain and in water only (rabbitfx/weather_follow.h)
    int weather_transition_s = kWeatherTransitionDefault; // A28
    bool shader_regex = false; // A29: mods' [ShaderRegex*] groups applied (rabbitfx/regex_shaders.h)
    bool char_lights = false; // A48: the scenery's lamps light characters too (draw/char_lights.h)
    int char_lights_strength = 100; // A49: percent
    bool background_loading = true; // A12: mod textures load, and changed shaders build, off the engine lock; vanilla until in
    bool texlod_resemblance = true; // A13 / ini lod_resemblance: look-alike LOD matches applied (always learned)
    bool texlod_cache =
        true; // A14 / ini lod_cache: LOD matches learned, kept and used; off: none read, learned or written
    bool seed_retractions = true; // A26: what seeds take back is taken back; off at a start, the copy goes back
    int tex_mod_budget = 1; // A19: a TexBudgetName step (textures/tex_toggles.h)
    int tex_game_share = 50; // A25, with A19 Balanced: percent of the budget the game keeps first
    bool tex_distance = false; // A20: mod textures go down as far as the game draws its own (experimental)
    bool workers_low_priority = true; // A24: the background workers below normal
    unsigned tex_watch_ms = 2000; // C12: drawn this long, nothing loading, before a lowered texture comes back
    unsigned tex_vram_cap_mb = 0; // C13: the video memory budget taken as at most this; 0 = Windows'
    bool dx12_debug_layer = false; // takes effect on the next launch
    int debug = 0; // A2: 0 off, 1 the debug log, 2 the log and DRED (DRED armed at startup only)
    std::wstring ini_path; // wwmi_dx12.ini, read at startup and written back by the overlay

    bool LogOn() const { return debug != 0; }
    bool GpuCrashDetails() const { return debug == 2; }
    void Load(const std::wstring& path);
    int Int(const wchar_t* key, int fallback) const;
    std::wstring String(const wchar_t* key) const;
    void Save(const wchar_t* key, bool value) const;
    void Save(const wchar_t* key, int value) const;
    void Save(const wchar_t* key, unsigned value) const;
    void Remove(const wchar_t* key) const;
};
extern AddonSettings g_settings;

void FollowWorkerPriority();
