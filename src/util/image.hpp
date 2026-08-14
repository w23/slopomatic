#pragma once

#include <cstdint>
#include <vector>

namespace slop {

// Tightly packed, top-left origin (already flipped out of GL's bottom-up order).
struct Image {
    int width = 0;
    int height = 0;
    int channels = 0;
    std::vector<uint8_t> pixels;

    bool empty() const { return width <= 0 || height <= 0 || pixels.empty(); }
    int stride() const { return width * channels; }
};

// Box-filter downscale. Returns a copy unchanged if it already fits.
Image downscale(const Image& src, int max_dim);

}  // namespace slop
