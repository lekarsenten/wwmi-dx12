#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

class WeatherFollow {
public:
    static constexpr uint64_t kDropSimCs = 0x2d91a1cdbd8194a0ull;
    static constexpr float kDropGroups = 1.5f;
    static constexpr float kDropSmoothing = 0.02f; // of one run, once a frame
    static constexpr uint64_t kRippleCs = 0x71ab321b65e15ff8ull;
    static constexpr uint64_t kFloatSimCs = 0x624c32bcaefa028full;
    static constexpr int64_t kDryDelayMs = 5000;

    void NoteDispatch(uint64_t cs, uint32_t groups)
    {
        if (cs == kDropSimCs) {
            const float was = drop_groups_.load(std::memory_order_relaxed);
            const float now = was + ((float)groups - was) * kDropSmoothing;
            drop_groups_.store(now, std::memory_order_relaxed);
            if (now < kDropGroups) return;
            rain_ms_.store(NowMs(), std::memory_order_relaxed);
        } else if (cs == kRippleCs || cs == kFloatSimCs) {
            water_ms_.store(NowMs(), std::memory_order_relaxed);
        } else {
            return;
        }
        last_shader_.store(cs, std::memory_order_relaxed);
    }

    uint64_t LastShader() const { return last_shader_.load(std::memory_order_relaxed); }
    float DropGroups() const { return drop_groups_.load(std::memory_order_relaxed); }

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
    std::atomic<uint64_t> last_shader_{ 0 };
    std::atomic<float> drop_groups_{ 0.f };
    std::atomic<bool> matcap_seen_{ false };
    std::atomic<Cause> cause_{ Cause::Off };
    std::atomic<float> wet_{ 1.f };
    int64_t last_ms_ = 0;
};

inline WeatherFollow g_weather;
