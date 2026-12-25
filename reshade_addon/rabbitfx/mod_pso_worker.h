// mod_pso_worker.h -- OURS. What a mod's draw needs made first (a pixel shader compiled as DXIL, a pipeline created),
// off the drawing threads: those hold the engine lock, and every other recording thread waits for it. With A12 off it
// is made on the spot instead: that wait, but the game's own look never shows first.
#pragma once
#include "../core/worker_thread.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>

class ModPsoWorker {
public:
    void Do(std::function<void()> job); // on the worker, or here with A12 off; dropped once stopped
    void Stop();

private:
    void Run();

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::function<void()>> queue_;
    bool stop_ = false;
    WorkerThread thread_;
};
extern ModPsoWorker g_mod_pso_worker;
