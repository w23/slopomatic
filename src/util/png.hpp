#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

#include "util/error.hpp"
#include "util/image.hpp"

// Pure Image -> bytes; no GL. Lives in util rather than render so that the
// agent can encode screenshots without linking the GL loader.
namespace slop {

Status write_png(const Image& image, const std::filesystem::path& path);
Result<std::vector<uint8_t>> encode_png(const Image& image);

}  // namespace slop
