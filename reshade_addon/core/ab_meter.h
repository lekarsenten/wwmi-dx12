#pragma once
// The work side of an automatic A/B test (instrumentation/ab_test.h): code whose cost an option changes wraps that
// work in a Scope naming its test; while a block of that test runs, the time is added up over all threads.
#include <atomic>
#include <chrono>
#include <cstdint>

namespace AbMeter {

enum Test : int {
    kNone = -1,
    kTextureUpload = 0,
};

inline std::atomic<int> g_active{ kNone };
inline std::atomic<int64_t> g_ns{ 0 };
inline thread_local int t_depth = 0;

class Scope {
public:
    explicit Scope(Test test)
    {
        if (g_active.load(std::memory_order_relaxed) != test) return;
        counted_ = true;
        if (t_depth++ == 0) t0_ = std::chrono::steady_clock::now();
    }
    ~Scope()
    {
        if (!counted_) return;
        if (--t_depth == 0)
            g_ns.fetch_add(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0_).count(),
                std::memory_order_relaxed);
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    bool counted_ = false;
    std::chrono::steady_clock::time_point t0_{};
};

} // namespace AbMeter
