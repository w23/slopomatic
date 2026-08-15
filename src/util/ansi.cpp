#include "util/ansi.hpp"

#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <cstring>

namespace slop::ansi {
namespace {

// Written once from main() before any other thread exists, read from both the
// render and the agent thread afterwards. Atomic rather than a plain bool so
// that stays true even if a future caller flips it mid-run.
std::atomic<bool> g_enabled{false};

// Present and non-empty. NO_COLOR's convention is that presence is what counts,
// but an empty value is what a shell leaves behind after `NO_COLOR= cmd`, and
// treating that as "no colour" surprises people.
bool env_set(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr && *value != '\0';
}

}  // namespace

void set_enabled(bool on) { g_enabled.store(on, std::memory_order_relaxed); }

bool enabled() { return g_enabled.load(std::memory_order_relaxed); }

bool stderr_wants_colour() {
    if (env_set("NO_COLOR")) return false;

    const char* term = std::getenv("TERM");
    if (term != nullptr && std::strcmp(term, "dumb") == 0) return false;

    if (env_set("FORCE_COLOR") || env_set("CLICOLOR_FORCE")) return true;
    return isatty(STDERR_FILENO) != 0;
}

std::string_view code(Style style) {
    if (!enabled()) return "";
    switch (style) {
        case Style::Dim:    return "\x1b[2m";
        case Style::Grey:   return "\x1b[90m";
        case Style::Red:    return "\x1b[31m";
        case Style::Green:  return "\x1b[32m";
        case Style::Yellow: return "\x1b[33m";
        case Style::Cyan:   return "\x1b[36m";
    }
    return "";
}

std::string_view reset() { return enabled() ? "\x1b[0m" : ""; }

std::string paint(Style style, std::string_view text) {
    if (!enabled()) return std::string(text);
    return std::string(code(style)) + std::string(text) + std::string(reset());
}

}  // namespace slop::ansi
