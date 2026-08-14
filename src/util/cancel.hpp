#pragma once

#include <atomic>
#include <chrono>

namespace slop {

// One-way flag for stopping an agent turn that is already in flight, including
// the HTTP request it is blocked on. Set from the render thread when the user
// quits, or straight from a signal handler; read from the agent thread and
// from libcurl's progress callback.
//
// Deliberately a bare atomic with no mutex or condition variable: cancel() has
// to be safe to call from a signal handler, and locking there is not.
class CancelToken {
public:
    void cancel() { cancelled_.store(true, std::memory_order_relaxed); }
    bool cancelled() const { return cancelled_.load(std::memory_order_relaxed); }

    // Waits up to `duration`, giving up early once cancelled. Returns true if
    // it was cancelled, so quitting need not sit through a retry delay.
    // Polls, because the alternative is a condition variable it cannot have.
    bool sleep_or_cancel(std::chrono::milliseconds duration) const;

private:
    std::atomic<bool> cancelled_{false};
};

}  // namespace slop
