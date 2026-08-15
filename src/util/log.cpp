#include "util/log.hpp"

#include <cstdio>
#include <mutex>
#include <string>

#include "util/ansi.hpp"

namespace slop::log {
namespace {

std::mutex g_mutex;
Level g_min_level = Level::Info;

const char* tag(Level level) {
    switch (level) {
        case Level::Debug: return "dbg";
        case Level::Info:  return "inf";
        case Level::Warn:  return "wrn";
        case Level::Error: return "err";
    }
    return "???";
}

// The gutter carries the level's colour, so a wall of log is scannable by its
// left edge alone. Only warnings and errors colour the message as well: an info
// line is the normal case and does not need to shout, and a debug line is meant
// to recede.
ansi::Style gutter_style(Level level) {
    switch (level) {
        case Level::Debug: return ansi::Style::Dim;
        case Level::Info:  return ansi::Style::Grey;
        case Level::Warn:  return ansi::Style::Yellow;
        case Level::Error: return ansi::Style::Red;
    }
    return ansi::Style::Grey;
}

bool colours_the_message(Level level) { return level != Level::Info; }

}  // namespace

void set_min_level(Level level) {
    std::lock_guard lock(g_mutex);
    g_min_level = level;
}

void write(Level level, std::string_view text) {
    std::lock_guard lock(g_mutex);
    if (level < g_min_level) return;

    const std::string line =
        ansi::paint(gutter_style(level), std::string("[") + tag(level) + "]") + " " +
        (colours_the_message(level) ? ansi::paint(gutter_style(level), text) : std::string(text)) +
        "\n";
    std::fwrite(line.data(), 1, line.size(), stderr);
    std::fflush(stderr);
}

}  // namespace slop::log
