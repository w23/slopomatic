#include "util/cancel.hpp"

#include <algorithm>
#include <thread>

namespace slop {
namespace {

// Worst-case latency between cancel() and a sleeper noticing.
constexpr auto kSlice = std::chrono::milliseconds(50);

}  // namespace

bool CancelToken::sleep_or_cancel(std::chrono::milliseconds duration) const {
    const auto deadline = std::chrono::steady_clock::now() + duration;
    for (;;) {
        if (cancelled()) return true;
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return false;
        std::this_thread::sleep_for(
            std::min(kSlice, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)));
    }
}

}  // namespace slop
