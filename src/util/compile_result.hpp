#pragma once

#include <string>

namespace slop {

// Lives in util because both render/ (which produces it) and agent/ (which
// reports it back to the model) need it, and agent must not include GL headers.
// `log` carries driver warnings even when ok is true.
struct CompileResult {
    bool ok = false;
    std::string log;
};

}  // namespace slop
