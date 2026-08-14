#include "util/png.hpp"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace slop {
namespace {

void append_chunk(void* context, void* data, int size) {
    auto* out = static_cast<std::vector<uint8_t>*>(context);
    const auto* bytes = static_cast<const uint8_t*>(data);
    out->insert(out->end(), bytes, bytes + size);
}

}  // namespace

Status write_png(const Image& image, const std::filesystem::path& path) {
    if (image.empty()) return fail("refusing to write an empty image to '{}'", path.string());

    const int ok = stbi_write_png(path.string().c_str(), image.width, image.height, image.channels,
                                  image.pixels.data(), image.stride());
    if (ok == 0) return fail("failed to write '{}'", path.string());
    return {};
}

Result<std::vector<uint8_t>> encode_png(const Image& image) {
    if (image.empty()) return fail("refusing to encode an empty image");

    std::vector<uint8_t> out;
    const int ok = stbi_write_png_to_func(append_chunk, &out, image.width, image.height,
                                          image.channels, image.pixels.data(), image.stride());
    if (ok == 0 || out.empty()) return fail("failed to encode PNG");
    return out;
}

}  // namespace slop
