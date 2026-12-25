#pragma once
#include <thread>

// A worker's thread, joined by its owner's Stop(). At a process exit that never calls one, the system has already ended
// the thread and a joinable std::thread would end the exit in std::terminate: it is let go instead.
struct WorkerThread {
    std::thread t;
    ~WorkerThread()
    {
        if (t.joinable()) t.detach();
    }
};
