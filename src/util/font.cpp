#include "util/font.hpp"

#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

namespace slop {
namespace {

namespace fs = std::filesystem;

// A font directory this large is a mistake -- a home directory handed to us by
// a bad HOME, say. Stop rather than walk a filesystem at startup.
constexpr int kMaxEntriesPerDir = 50000;

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

// Empty and unset environment variables are the same thing here.
std::optional<fs::path> env_path(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') return std::nullopt;
    return fs::path(value);
}

}  // namespace

bool is_font_file(const fs::path& path) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return false;

    std::ifstream in(path, std::ios::binary);
    std::array<char, 4> magic{};
    if (!in.read(magic.data(), magic.size())) return false;

    // 00 01 00 00 and 'true' are TrueType, 'OTTO' is CFF-flavoured OpenType,
    // 'ttcf' is a collection (ImGui reads face 0 of it).
    static constexpr std::array<const char*, 4> kSignatures{"\0\1\0\0", "true", "OTTO", "ttcf"};
    for (const char* signature : kSignatures)
        if (std::memcmp(magic.data(), signature, magic.size()) == 0) return true;
    return false;
}

std::vector<fs::path> system_font_dirs() {
    std::vector<fs::path> dirs;

#ifdef _WIN32
    if (auto local = env_path("LOCALAPPDATA"))
        dirs.push_back(*local / "Microsoft" / "Windows" / "Fonts");
    dirs.push_back((env_path("SystemRoot").value_or(fs::path("C:\\Windows"))) / "Fonts");
#else
    if (auto xdg = env_path("XDG_DATA_HOME")) {
        dirs.push_back(*xdg / "fonts");
    } else if (auto home = env_path("HOME")) {
        dirs.push_back(*home / ".local" / "share" / "fonts");
    }
    if (auto home = env_path("HOME")) dirs.push_back(*home / ".fonts");
    dirs.emplace_back("/usr/local/share/fonts");
    dirs.emplace_back("/usr/share/fonts");
#endif

    return dirs;
}

std::span<const std::string_view> preferred_font_names() {
    // Lower case: the comparison is case-insensitive, because Windows ships
    // these names in a case nobody agrees on.
    static constexpr std::array<std::string_view, 13> kNames{
        // monospace, in descending order of how likely it is to be installed
        "dejavusansmono.ttf",
        "notosansmono-regular.ttf",
        "notosansmono[wdth,wght].ttf",  // the variable-weight packaging
        "liberationmono-regular.ttf",
        "freemono.ttf",
        "consola.ttf",  // Consolas, on Windows
        "cour.ttf",     // Courier New, the last mono resort there
        // proportional fallbacks
        "dejavusans.ttf",
        "notosans-regular.ttf",
        "notosans[wdth,wght].ttf",
        "liberationsans-regular.ttf",
        "segoeui.ttf",
        "arial.ttf",
    };
    return kNames;
}

std::optional<fs::path> find_font(std::span<const fs::path> dirs,
                                  std::span<const std::string_view> names) {
    if (names.empty()) return std::nullopt;
    std::vector<fs::path> hits(names.size());

    for (const auto& dir : dirs) {
        std::error_code ec;
        auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied,
                                                   ec);
        if (ec) continue;  // absent or unreadable is normal, not an error

        const fs::recursive_directory_iterator end;
        for (int seen = 0; it != end && seen < kMaxEntriesPerDir; it.increment(ec), ++seen) {
            if (ec) break;  // dereferencing after a failed increment is undefined

            const std::string name = lower(it->path().filename().string());
            for (size_t i = 0; i < names.size(); ++i) {
                if (name != names[i] || !hits[i].empty()) continue;
                if (!is_font_file(it->path())) continue;
                hits[i] = it->path();
                break;
            }
            // The best possible name in the highest-priority directory that
            // has it: nothing left to find.
            if (!hits[0].empty()) break;
        }
        if (!hits[0].empty()) break;
    }

    for (const auto& hit : hits)
        if (!hit.empty()) return hit;
    return std::nullopt;
}

std::optional<fs::path> find_system_font() {
    const auto dirs = system_font_dirs();
    return find_font(dirs, preferred_font_names());
}

}  // namespace slop
