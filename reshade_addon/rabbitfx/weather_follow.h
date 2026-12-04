#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>

class WeatherFollow {
public:
    static constexpr uint64_t kRainPs0 = 0x110f4468021f28ebull;
    static constexpr uint64_t kRainPs1 = 0x6e0414b3755c17daull;
    static constexpr uint64_t kFloatSplashPs = 0x6411101866b32e22ull;
    static constexpr uint64_t kFloatSplashVs = 0xdae05ec128b48374ull;
    static constexpr uint64_t kRipplePs = 0x3faaca56655824d6ull;
    static constexpr unsigned kRippleCb = 2;
    static constexpr unsigned kRippleFirstRow = 1;
    static constexpr unsigned kRippleRows = 4;
    static constexpr float kRippleNear = 0.05f;
    static constexpr int64_t kDryDelayMs = 5000;

    void NoteShaders(uint64_t vs, uint64_t ps, uint64_t pso)
    {
        if (ps == kRainPs0 || ps == kRainPs1) {
            rain_ms_.store(NowMs(), std::memory_order_relaxed);
        } else if (ps == kFloatSplashPs && vs == kFloatSplashVs) {
            water_ms_.store(NowMs(), std::memory_order_relaxed);
        } else if (ps == kRipplePs) {
            ripple_pso_.store(pso, std::memory_order_relaxed);
            return;
        } else {
            return;
        }
        last_ps_.store(ps, std::memory_order_relaxed);
    }

    uint64_t RipplePso() const { return ripple_pso_.load(std::memory_order_relaxed); }

    void NoteRipple(const float (&rows)[kRippleRows][4])
    {
        float nearest = 1e9f;
        for (const auto& r : rows)
            for (int i = 0; i < 4; i += 2)
                nearest = (std::min)(nearest, (std::max)(std::fabs(r[i] - 0.5f), std::fabs(r[i + 1] - 0.5f)));
        ripple_off_.store(nearest, std::memory_order_relaxed);
        if (nearest >= kRippleNear) return;
        water_ms_.store(NowMs(), std::memory_order_relaxed);
        last_ps_.store(kRipplePs, std::memory_order_relaxed);
    }

    uint64_t LastPs() const { return last_ps_.load(std::memory_order_relaxed); }
    float RippleOffCentre() const { return ripple_off_.load(std::memory_order_relaxed); }

    void NoteMatcap() { matcap_seen_.store(true, std::memory_order_relaxed); }

    enum class Cause { Off, NoMatcap, Water, Rain, Dry };

    void Tick(bool on, int transition_s)
    {
        const int64_t now = NowMs();
        const int64_t dt = last_ms_ ? now - last_ms_ : 0;
        last_ms_ = now;
        if (!on) {
            matcap_seen_.store(false, std::memory_order_relaxed);
            wet_.store(1.f, std::memory_order_relaxed);
            cause_.store(Cause::Off, std::memory_order_relaxed);
            return;
        }
        if (!matcap_seen_.load(std::memory_order_relaxed)) {
            wet_.store(1.f, std::memory_order_relaxed);
            cause_.store(Cause::NoMatcap, std::memory_order_relaxed);
            return;
        }
        if (Recent(water_ms_, now)) {
            wet_.store(1.f, std::memory_order_relaxed);
            cause_.store(Cause::Water, std::memory_order_relaxed);
            return;
        }
        const bool rain = Recent(rain_ms_, now);
        cause_.store(rain ? Cause::Rain : Cause::Dry, std::memory_order_relaxed);
        const float target = rain ? 1.f : 0.f;
        const float w = wet_.load(std::memory_order_relaxed);
        const float step = transition_s > 0 ? (float)dt / ((float)transition_s * 1000.f) : 1.f;
        wet_.store(target > w ? (std::min)(target, w + step) : (std::max)(target, w - step),
            std::memory_order_relaxed);
    }

    float Wet() const { return wet_.load(std::memory_order_relaxed); }
    Cause Now() const { return cause_.load(std::memory_order_relaxed); }

private:
    static int64_t NowMs()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    static bool Recent(const std::atomic<int64_t>& seen_ms, int64_t now)
    {
        const int64_t seen = seen_ms.load(std::memory_order_relaxed);
        return seen != 0 && now - seen < kDryDelayMs;
    }

    std::atomic<int64_t> rain_ms_{ 0 };
    std::atomic<int64_t> water_ms_{ 0 };
    std::atomic<uint64_t> ripple_pso_{ 0 };
    std::atomic<float> ripple_off_{ 1e9f };
    std::atomic<uint64_t> last_ps_{ 0 };
    std::atomic<bool> matcap_seen_{ false };
    std::atomic<Cause> cause_{ Cause::Off };
    std::atomic<float> wet_{ 1.f };
    int64_t last_ms_ = 0;
};

inline WeatherFollow g_weather;
