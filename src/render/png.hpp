#pragma once

#include <filesystem>

#include "util/error.hpp"
#include "util/image.hpp"

namespace slop {

Status write_png(const Image& image, const std::filesystem::path& path);

}  // namespace slop
