#include "util/image.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace slop {

Image downscale(const Image& src, int max_dim) {
    if (src.empty() || max_dim <= 0) return src;
    const int longest = std::max(src.width, src.height);
    if (longest <= max_dim) return src;

    const double scale = static_cast<double>(max_dim) / longest;
    const int dst_w = std::max(1, static_cast<int>(std::lround(src.width * scale)));
    const int dst_h = std::max(1, static_cast<int>(std::lround(src.height * scale)));

    Image dst{dst_w, dst_h, src.channels,
              std::vector<uint8_t>(static_cast<size_t>(dst_w) * dst_h * src.channels)};

    for (int y = 0; y < dst_h; ++y) {
        const int sy0 = y * src.height / dst_h;
        const int sy1 = std::max(sy0 + 1, (y + 1) * src.height / dst_h);
        for (int x = 0; x < dst_w; ++x) {
            const int sx0 = x * src.width / dst_w;
            const int sx1 = std::max(sx0 + 1, (x + 1) * src.width / dst_w);
            const auto count = static_cast<unsigned>((sy1 - sy0) * (sx1 - sx0));
            for (int c = 0; c < src.channels; ++c) {
                unsigned sum = 0;
                for (int sy = sy0; sy < sy1; ++sy) {
                    const size_t row = static_cast<size_t>(sy) * src.stride();
                    for (int sx = sx0; sx < sx1; ++sx)
                        sum += src.pixels[row + static_cast<size_t>(sx) * src.channels + c];
                }
                const size_t at = static_cast<size_t>(y) * dst.stride() +
                                  static_cast<size_t>(x) * dst.channels + c;
                dst.pixels[at] = static_cast<uint8_t>((sum + count / 2) / count);
            }
        }
    }
    return dst;
}

}  // namespace slop
