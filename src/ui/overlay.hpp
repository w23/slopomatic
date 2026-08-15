#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "app/transcript.hpp"
#include "platform/sdl_window.hpp"
#include "util/error.hpp"

namespace slop {

// What the overlay should render text with. A set `path` was named by the user
// (--font / SLOPOMATIC_FONT) and so is mandatory; an empty one means "search
// the system, and fall back to ImGui's built-in font". See Overlay::init.
struct FontOptions {
    std::optional<std::filesystem::path> path;
    float size = 16.0f;  // points, before the display scale
};

// The chat overlay: a mostly transparent panel drawn on top of the running
// shader. Everything here is render-thread only, which is exactly why the agent
// publishes events instead of calling in.
//
// ImGui stays behind this header; nothing above it includes an ImGui header.
class Overlay : public SdlEventHook {
public:
    Overlay() = default;
    ~Overlay();
    Overlay(const Overlay&) = delete;
    Overlay& operator=(const Overlay&) = delete;

    // Fails when a font was named explicitly and cannot be loaded; an
    // unsuccessful automatic search only warns.
    Status init(void* sdl_window, void* gl_context, const FontOptions& font = {});

    void on_event(const void* sdl_event) override;

    // True when ImGui is consuming typing, so shortcuts should stand aside.
    bool wants_keyboard() const;

    void toggle() { visible_ = !visible_; }
    bool visible() const { return visible_; }

    // How opaque the panel's background is (--overlay-alpha). Only the
    // background: the text is drawn at full opacity whatever this says, because
    // a half-faded transcript is unreadable over a moving shader. Clamped to
    // [0, 1].
    void set_background_alpha(float alpha);

    // Verbose shows the whole transcript: the model's thinking, the full tool
    // arguments and the full tool results.
    void toggle_verbose() { verbose_ = !verbose_; }
    bool verbose() const { return verbose_; }

    // Draws one frame. Returns a prompt when the user has sent one.
    // `busy` disables sending: one turn at a time.
    std::string draw(const Transcript& transcript, bool busy, int width, int height);

private:
    bool ready_ = false;
    bool visible_ = true;
    bool verbose_ = false;
    bool focus_input_ = true;
    float background_alpha_ = 0.28f;
    uint64_t last_revision_ = 0;
    std::string input_;
};

}  // namespace slop
