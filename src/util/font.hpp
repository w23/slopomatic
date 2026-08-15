#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

// Finding a font file on disk. Deliberately free of ImGui and SDL: the overlay
// is the only caller, but keeping the search here is what lets the unit tests
// exercise it without a window, a GL context or a font renderer.
namespace slop {

// True when the file opens and starts with an sfnt signature (TrueType,
// OpenType or a collection). It is a cheap sanity check, not a validator: it
// exists so that pointing --font at a .png is our error message rather than an
// assert deep inside ImGui's font loader.
bool is_font_file(const std::filesystem::path& path);

// Directories to search, most specific first, so a font the user installed
// beats a distribution one of the same name.
std::vector<std::filesystem::path> system_font_dirs();

// File names worth picking up, best first. Monospace leads: the overlay shows
// shader source and compiler errors, and ImGui's built-in font is monospace
// too, so this keeps the automatic choice close to the look it replaces.
// Everything here covers Latin, Cyrillic and Greek at minimum.
std::span<const std::string_view> preferred_font_names();

// Recursively searches `dirs` for the earliest name in `names` that exists and
// looks like a font. The name order decides: a preferred name found in the
// last directory still beats a lesser one found in the first. Ties within a
// name go to the earliest directory. Unreadable directories are skipped.
std::optional<std::filesystem::path> find_font(std::span<const std::filesystem::path> dirs,
                                               std::span<const std::string_view> names);

// find_font() over system_font_dirs() and preferred_font_names().
std::optional<std::filesystem::path> find_system_font();

}  // namespace slop
