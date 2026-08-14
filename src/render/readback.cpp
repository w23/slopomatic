#include "render/readback.hpp"

#include <algorithm>
#include <cstddef>

#include "render/gl.hpp"

namespace slop {

Image readback(int width, int height) {
    if (width <= 0 || height <= 0) return {};

    Image image{width, height, 3,
                std::vector<uint8_t>(static_cast<size_t>(width) * height * 3)};

    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE, image.pixels.data());

    // GL hands back rows bottom-up.
    const auto stride = static_cast<size_t>(image.stride());
    for (int y = 0; y < height / 2; ++y) {
        auto* top = image.pixels.data() + static_cast<size_t>(y) * stride;
        auto* bottom = image.pixels.data() + static_cast<size_t>(height - 1 - y) * stride;
        std::swap_ranges(top, top + stride, bottom);
    }
    return image;
}

}  // namespace slop
