// mod_pso_worker.cpp -- see mod_pso_worker.h.
#include "mod_pso_worker.h"
#include "../addon/settings.h"

ModPsoWorker g_mod_pso_worker;

void ModPsoWorker::Do(std::function<void()> job)
{
    std::unique_lock<std::mutex> l(mutex_);
    if (stop_) return;
    if (!g_settings.background_loading) {
        l.unlock();
        job();
        return;
    }
    queue_.push_back(std::move(job));
    if (!thread_.t.joinable()) thread_.t = std::thread([this] { Run(); });
    wake_.notify_one();
}

void ModPsoWorker::Run()
{
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock<std::mutex> l(mutex_);
            wake_.wait(l, [this] { return stop_ || !queue_.empty(); });
            if (stop_) return;
            job = std::move(queue_.front());
            queue_.pop_front();
        }
        FollowWorkerPriority();
        job();
    }
}

void ModPsoWorker::Stop()
{
    {
        std::lock_guard<std::mutex> l(mutex_);
        stop_ = true;
        queue_.clear();
    }
    wake_.notify_all();
    if (thread_.t.joinable()) thread_.t.join();
}
