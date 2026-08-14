#pragma once

#include "util/image.hpp"

namespace slop {

// Reads the currently bound framebuffer as RGB8 and flips it into top-left
// origin. In slopomatic this must run after draw and before swap, while the
// back buffer still holds the frame that is about to be shown.
Image readback(int width, int height);

}  // namespace slop
