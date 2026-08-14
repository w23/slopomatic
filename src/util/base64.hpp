#pragma once

#include <cstdint>
#include <span>
#include <string>

namespace slop {

std::string base64_encode(std::span<const uint8_t> bytes);

}  // namespace slop
