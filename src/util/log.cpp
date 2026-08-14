#include "util/log.hpp"

#include <cstdio>
#include <mutex>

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

}  // namespace

void set_min_level(Level level) {
    std::lock_guard lock(g_mutex);
    g_min_level = level;
}

void write(Level level, std::string_view text) {
    std::lock_guard lock(g_mutex);
    if (level < g_min_level) return;
    std::fprintf(stderr, "[%s] %.*s\n", tag(level), static_cast<int>(text.size()), text.data());
    std::fflush(stderr);
}

}  // namespace slop::log
