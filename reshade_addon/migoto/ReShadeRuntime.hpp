#pragma once
// ReShadeRuntime.hpp -- PORT-LEAF. Their cursor.cpp and lock.cpp queue hooks through it: the mouse hooks and the lock
// debugging. Nothing is hooked here, and each call says so.

template <typename Fn, typename Hook>
bool QueueHook(const char* /*name*/, Fn /*target*/, Hook /*replacement*/, Fn* /*trampoline*/)
{
    return false;
}

inline bool InstallQueuedHooks()
{
    return false;
}
