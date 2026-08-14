#include "render/png.hpp"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace slop {

Status write_png(const Image& image, const std::filesystem::path& path) {
    if (image.empty()) return fail("refusing to write an empty image to '{}'", path.string());

    const int ok = stbi_write_png(path.string().c_str(), image.width, image.height, image.channels,
                                  image.pixels.data(), image.stride());
    if (ok == 0) return fail("failed to write '{}'", path.string());
    return {};
}

}  // namespace slop
