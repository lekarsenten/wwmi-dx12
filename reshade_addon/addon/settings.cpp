#include "settings.h"
#include <windows.h>
#include <algorithm>
#include "../textures/tex_toggles.h"

AddonSettings g_settings;

static const wchar_t kSection[] = L"wwmi-dx12";

void AddonSettings::Load(const std::wstring& path)
{
    ini_path = path;
    debug = (std::clamp)(Int(L"debug", 0), 0, 2);
    if (Int(L"dred", 0) != 0) debug = 2;
    if (Int(L"dred", -1) >= 0 || Int(L"log_level", -1) >= 0) {
        Save(L"debug", debug);
        Remove(L"dred");
        Remove(L"log_level");
    }
    dx12_debug_layer = Int(L"dx12_debug_layer", 0) != 0;
    decensor = Int(L"decensor", 0) != 0;
    hide_uid = Int(L"hide_uid", 0) != 0;
    hide_char_outlines = Int(L"hide_char_outlines", 0) != 0;
    match_weather = Int(L"match_weather", 0) != 0;
    weather_transition_s = (std::clamp)(Int(L"weather_transition", kWeatherTransitionDefault), kWeatherTransitionMin, kWeatherTransitionMax);
    shader_regex = Int(L"shader_regex", 0) != 0;
    char_lights = Int(L"char_lights", 0) != 0;
    char_lights_strength = (std::clamp)(Int(L"char_lights_strength", 100), 0, kCharLightsStrengthMax);
    background_loading = Int(L"tex_background", 1) != 0;
    texlod_resemblance = Int(L"lod_resemblance", 1) != 0;
    texlod_cache = Int(L"lod_cache", 1) != 0;
    seed_retractions = Int(L"seed_retractions", 1) != 0;
    int budget_step = Int(L"tex_budget", -1);
    if (budget_step < 0) {
        budget_step = Int(L"tex_mod_budget", 1);
        if (budget_step >= kTexBudgetFirstSize - 1) ++budget_step;
    }
    tex_mod_budget = budget_step >= 0 && budget_step < kTexBudgetSteps ? budget_step : 1;
    tex_game_share = (std::clamp)(Int(L"tex_game_share", 50), kTexGameShareMin, kTexGameShareMax);
    tex_distance = Int(L"tex_distance", 0) != 0;
    workers_low_priority = Int(L"workers_low_priority", 1) != 0;
#ifdef WWMI_DEBUG
    tex_watch_ms = (unsigned)Int(L"tex_watch_ms", 2000);
    tex_vram_cap_mb = (unsigned)Int(L"tex_vram_cap_mb", 0);
#endif
}

void FollowWorkerPriority()
{
    thread_local int applied = -1;
    const int wanted = g_settings.workers_low_priority ? 1 : 0;
    if (wanted == applied) return;
    SetThreadPriority(GetCurrentThread(), wanted ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_NORMAL);
    applied = wanted;
}

int AddonSettings::Int(const wchar_t* key, int fallback) const
{
    return (int)GetPrivateProfileIntW(kSection, key, fallback, ini_path.c_str());
}

std::wstring AddonSettings::String(const wchar_t* key) const
{
    wchar_t raw[MAX_PATH] = {};
    GetPrivateProfileStringW(kSection, key, L"", raw, MAX_PATH, ini_path.c_str());
    return raw;
}

void AddonSettings::Save(const wchar_t* key, bool value) const
{
    if (ini_path.empty()) return;
    WritePrivateProfileStringW(kSection, key, value ? L"1" : L"0", ini_path.c_str());
}

void AddonSettings::Save(const wchar_t* key, int value) const
{
    if (ini_path.empty()) return;
    WritePrivateProfileStringW(kSection, key, std::to_wstring(value).c_str(), ini_path.c_str());
}

void AddonSettings::Save(const wchar_t* key, unsigned value) const
{
    if (ini_path.empty()) return;
    WritePrivateProfileStringW(kSection, key, std::to_wstring(value).c_str(), ini_path.c_str());
}

void AddonSettings::Remove(const wchar_t* key) const
{
    if (ini_path.empty()) return;
    WritePrivateProfileStringW(kSection, key, nullptr, ini_path.c_str());
}
