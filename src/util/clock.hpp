#pragma once

#include <chrono>
#include <cstdint>

namespace slop {

// fTime source: an integer microsecond counter masked to 2^30 us, i.e. it wraps
// at ~1073.7 s so that float precision stays usable (worst-case step ~122 us).
// One AND, and deliberately not reset on recompile -- the visual stays continuous.
class ShaderClock {
public:
    float seconds() const {
        const auto elapsed = std::chrono::steady_clock::now() - start_;
        const int64_t us = std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
        return static_cast<float>(us & 0x3FFFFFFF) * 1e-6f;
    }

private:
    std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
};

}  // namespace slop
