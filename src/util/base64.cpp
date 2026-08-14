#include "util/base64.hpp"

namespace slop {
namespace {

constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

}  // namespace

std::string base64_encode(std::span<const uint8_t> bytes) {
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);

    size_t at = 0;
    for (; at + 3 <= bytes.size(); at += 3) {
        const uint32_t triple = (uint32_t{bytes[at]} << 16) | (uint32_t{bytes[at + 1]} << 8) |
                                uint32_t{bytes[at + 2]};
        out += kAlphabet[(triple >> 18) & 0x3F];
        out += kAlphabet[(triple >> 12) & 0x3F];
        out += kAlphabet[(triple >> 6) & 0x3F];
        out += kAlphabet[triple & 0x3F];
    }

    if (const size_t left = bytes.size() - at; left > 0) {
        uint32_t triple = uint32_t{bytes[at]} << 16;
        if (left == 2) triple |= uint32_t{bytes[at + 1]} << 8;
        out += kAlphabet[(triple >> 18) & 0x3F];
        out += kAlphabet[(triple >> 12) & 0x3F];
        out += (left == 2) ? kAlphabet[(triple >> 6) & 0x3F] : '=';
        out += '=';
    }
    return out;
}

}  // namespace slop
