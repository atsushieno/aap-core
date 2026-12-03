#ifndef AAP_CORE_PROCESSING_QUIESCENCE_H
#define AAP_CORE_PROCESSING_QUIESCENCE_H

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include "event-wakeup.h"

namespace aap::internal {
// Realtime processing only announces activity and checks suspension: no lock, spin or wait.
// The last leaving block may signal eventfd. Sequential consistency closes the entry race.
// Control bodies never hold a lock across a call into the plugin, which can itself block on
// another thread (e.g. a JUCE message thread) -- see MessageManager::callSync()'s own deadlock
// warning. Only the brief idle-wait is serialized; pause_requesters counts concurrent bodies.
class ProcessingQuiescence {
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    std::atomic<unsigned> active{0};
    std::atomic<unsigned> pause_requesters{0};
    std::mutex idle_wait_mutex; // serializes only EventWakeup::wait(), a single-consumer primitive
    EventWakeup dsp_idle;
    std::atomic<bool> waiting_for_idle{false};
    void leaveProcessing() noexcept {
        if (active.fetch_sub(1) == 1 && waiting_for_idle.load()) dsp_idle.notify();
    }
    inline static thread_local unsigned tl_control_depth = 0; // this thread's own open Control count
public:
    class Process {
        ProcessingQuiescence& owner;
        bool entered;
    public:
        explicit Process(ProcessingQuiescence& state) noexcept
                : Process(state, false, [] { return false; }) {}
        // Offline blocks wait for control work instead of being skipped, without counting as
        // active, as control work waits for that. They still give up if `shouldStop` says so,
        // or if control work on this very thread could never finish while waiting.
        template<typename ShouldStop>
        Process(ProcessingQuiescence& state, bool waitForControl, ShouldStop shouldStop) noexcept : owner(state) {
            while (true) {
                owner.active.fetch_add(1);
                entered = owner.pause_requesters.load() == 0;
                if (entered) return;
                owner.leaveProcessing();
                if (!waitForControl || shouldStop() || tl_control_depth > 0)
                    return;
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            }
        }
        ~Process() { if (entered) owner.leaveProcessing(); }
        explicit operator bool() const noexcept { return entered; }
    };
    class Control {
        ProcessingQuiescence& owner;
    public:
        explicit Control(ProcessingQuiescence& state) noexcept : owner(state) {
            ++tl_control_depth;
            owner.pause_requesters.fetch_add(1, std::memory_order_acq_rel);
            std::lock_guard<std::mutex> idle_lock(owner.idle_wait_mutex);
            owner.waiting_for_idle.store(true, std::memory_order_release);
            while (owner.active.load() != 0) {
                owner.dsp_idle.wait();
                owner.dsp_idle.consume();
            }
            owner.waiting_for_idle.store(false, std::memory_order_release);
        }
        ~Control() {
            --tl_control_depth;
            owner.pause_requesters.fetch_sub(1, std::memory_order_acq_rel);
        }
        explicit operator bool() const noexcept { return true; }
    };
};
}
#endif
