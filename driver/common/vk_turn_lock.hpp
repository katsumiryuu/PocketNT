#pragma once
#include <atomic>
#include <cstdint>

namespace pntvk {
// Adapted from asidko, everettjf/PocketNT#825, 1eaef5c8476fcdb7fad00ee25547b8c2df7d7db7 (GPLv3).
// Queue each escape separately so a polling fence cannot overtake a waiting caller.
class TurnLock {
    std::atomic<uint32_t> next{0}, serving{0};
public:
    void lock() {
        const auto ticket = next.fetch_add(1, std::memory_order_relaxed);
        for (;;) {
            const auto current = serving.load(std::memory_order_acquire);
            if (current == ticket) return;
            serving.wait(current, std::memory_order_relaxed);
        }
    }
    void unlock() {
        serving.fetch_add(1, std::memory_order_release);
        // notify_one can wake a later ticket and leave the next owner asleep.
        serving.notify_all();
    }
};
}
