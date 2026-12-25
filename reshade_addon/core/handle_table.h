#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>

// One record per 64-bit key, found without a lock. A record is made on the first Get of its key, and neither moves
// nor goes away: growing the table copies the pointers to the records, never what is in them.
template <typename Record> class HandleTable {
public:
    Record* Find(uint64_t key) const // null for a key never added
    {
        return key ? FindIn(tab_.load(std::memory_order_acquire), key) : nullptr;
    }

    Record* Get(uint64_t key) // made if the key is new; null only for key 0
    {
        if (!key) return nullptr;
        if (Record* r = Find(key)) return r;
        std::lock_guard lock(add_);
        Tab* t = tab_.load(std::memory_order_relaxed);
        if (Record* r = FindIn(t, key)) return r;
        if ((records_.size() + 1) * 2 > t->cap) t = Grow(t);
        Record* r = &records_.emplace_back();
        Put(t, key, r);
        return r;
    }

private:
    struct Entry {
        std::atomic<uint64_t> key{ 0 };
        std::atomic<Record*> record{ nullptr };
    };
    struct Tab {
        uint32_t cap; // a power of two
        Entry* e;
    };

    static uint32_t At(uint64_t key, uint32_t cap)
    {
        return (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 32) & (cap - 1);
    }

    static Record* FindIn(const Tab* t, uint64_t key)
    {
        for (uint32_t i = At(key, t->cap);; i = (i + 1) & (t->cap - 1)) {
            const uint64_t k = t->e[i].key.load(std::memory_order_acquire);
            if (k == key) return t->e[i].record.load(std::memory_order_relaxed);
            if (k == 0) return nullptr;
        }
    }

    static void Put(Tab* t, uint64_t key, Record* r) // under add_; the key is published last
    {
        uint32_t i = At(key, t->cap);
        while (t->e[i].key.load(std::memory_order_relaxed)) i = (i + 1) & (t->cap - 1);
        t->e[i].record.store(r, std::memory_order_relaxed);
        t->e[i].key.store(key, std::memory_order_release);
    }

    Tab* Grow(const Tab* t) // under add_; the old table is kept for a lookup still inside it
    {
        Tab* g = new Tab{ t->cap * 2, new Entry[(size_t)t->cap * 2] };
        for (uint32_t i = 0; i < t->cap; ++i)
            if (const uint64_t k = t->e[i].key.load(std::memory_order_relaxed))
                Put(g, k, t->e[i].record.load(std::memory_order_relaxed));
        tab_.store(g, std::memory_order_release);
        return g;
    }

    static constexpr uint32_t kStart = 16; // small, so that every session grows the table
    std::atomic<Tab*> tab_{ new Tab{ kStart, new Entry[kStart] } };
    std::mutex add_;
    std::deque<Record> records_; // under add_
};
