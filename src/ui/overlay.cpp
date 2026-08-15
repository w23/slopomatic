#include "ui/overlay.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>
#include <misc/cpp/imgui_stdlib.h>

#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "app/edit_diff.hpp"
#include "util/font.hpp"
#include "util/log.hpp"
#include "util/utf8.hpp"

namespace slop {
namespace {

constexpr ImVec4 kUserColour{0.62f, 0.80f, 1.00f, 1.0f};
constexpr ImVec4 kToolColour{0.60f, 0.60f, 0.62f, 1.0f};
constexpr ImVec4 kFailColour{1.00f, 0.55f, 0.45f, 1.0f};
constexpr ImVec4 kHintColour{0.55f, 0.55f, 0.58f, 1.0f};
constexpr ImVec4 kThinkColour{0.48f, 0.52f, 0.45f, 1.0f};
// The two sides of an `edit`. Their own colours rather than the failure red,
// because a removed line is not an error, and both are read over a moving
// shader -- which is why they are lighter than a terminal's red and green.
constexpr ImVec4 kRemovedColour{1.00f, 0.58f, 0.55f, 1.0f};
constexpr ImVec4 kAddedColour{0.60f, 0.90f, 0.60f, 1.0f};

// Never `ImGui::TextWrapped("prefix %s", ...)`. ImGui formats through one fixed
// 3 KB scratch buffer (`g.TempBuffer`, imgui.cpp) for every format string
// except a bare "%s", and silently keeps the first 3072 characters -- which is
// a few seconds of a model thinking out loud. The prefix is therefore drawn as
// its own item and the text goes through TextUnformatted, which takes a
// begin/end pair and formats nothing at all.
void draw_wrapped(const char* prefix, std::string_view text) {
    ImGui::PushTextWrapPos(0.0f);  // wrap at the right edge, as TextWrapped does
    if (prefix != nullptr) {
        ImGui::TextUnformatted(prefix);
        ImGui::SameLine(0.0f, 0.0f);
    }
    ImGui::TextUnformatted(text.data(), text.data() + text.size());
    ImGui::PopTextWrapPos();
}

void draw_block(const ImVec4& colour, std::string_view text) {
    if (text.empty()) return;
    ImGui::PushStyleColor(ImGuiCol_Text, colour);
    draw_wrapped(nullptr, text);
    ImGui::PopStyleColor();
}

// The verbose view of a tool call: what was asked for, then what came back.
// An `edit` is drawn as the same diff the log gets, and for the same reason --
// two blocks of shader source wrapped in JSON escapes are unreadable exactly
// where reading matters most. The log's own renderer cannot be reused as it
// stands: it paints with escape sequences, which ImGui would draw literally.
void draw_detail(const TranscriptEntry& entry) {
    if (entry.arguments.empty() && entry.result.empty()) return;
    ImGui::Indent();

    std::optional<std::vector<EditDiffLine>> diff;
    if (entry.name == "edit") diff = parse_edit_diff(entry.arguments);

    if (diff) {
        for (const auto& line : *diff) {
            switch (line.kind) {
                case EditDiffLine::Kind::Removed:
                    draw_block(kRemovedColour, "- " + line.text);
                    break;
                case EditDiffLine::Kind::Added:
                    draw_block(kAddedColour, "+ " + line.text);
                    break;
                case EditDiffLine::Kind::Note:
                    draw_block(kHintColour, line.text);
                    break;
            }
        }
    } else {
        // Anything else, and an edit that would not parse: a call we could not
        // read is exactly the one worth seeing raw.
        draw_block(kHintColour, entry.arguments);
    }

    // A failed result is nearly always the compiler talking, and that is what
    // the detail was opened for; a successful one is a receipt. Same split the
    // log makes.
    draw_block(entry.ok ? kHintColour : kFailColour, entry.result);
    ImGui::Unindent();
}

void draw_entry(const TranscriptEntry& entry, bool verbose) {
    switch (entry.kind) {
        case TranscriptEntry::Kind::User:
            ImGui::PushStyleColor(ImGuiCol_Text, kUserColour);
            draw_wrapped("> ", entry.text);
            ImGui::PopStyleColor();
            break;

        case TranscriptEntry::Kind::Assistant:
            draw_wrapped(nullptr, entry.text);
            break;

        case TranscriptEntry::Kind::Reasoning:
            if (!verbose) return;  // thinking is hidden unless asked for
            ImGui::PushStyleColor(ImGuiCol_Text, kThinkColour);
            draw_wrapped("(thinking) ", entry.text);
            ImGui::PopStyleColor();
            break;

        case TranscriptEntry::Kind::Tool:
            ImGui::PushStyleColor(ImGuiCol_Text, entry.ok ? kToolColour : kFailColour);
            draw_wrapped("  ", "[" + entry.name + " " + entry.text + "]");
            ImGui::PopStyleColor();
            if (verbose) draw_detail(entry);
            break;

        case TranscriptEntry::Kind::Notice:
            ImGui::PushStyleColor(ImGuiCol_Text, kHintColour);
            draw_wrapped("  - ", entry.text);
            ImGui::PopStyleColor();
            break;

        case TranscriptEntry::Kind::Error:
            ImGui::PushStyleColor(ImGuiCol_Text, kFailColour);
            draw_wrapped("  ! ", entry.text);
            ImGui::PopStyleColor();
            break;
    }
}

// How much of a growing call to keep on screen. The arguments of an edit run to
// kilobytes and the strip is three lines tall, so the rest would be laid out
// every frame only to be clipped.
constexpr size_t kTypingTailBytes = 400;

// One call the model is still typing. Not a transcript entry: it is drawn in a
// strip of its own above the input, and only the finished call reaches the log.
void draw_typing(const PendingCall& call) {
    ImGui::PushStyleColor(ImGuiCol_Text, kToolColour);
    ImGui::TextUnformatted(("  " + call.name + " ").c_str());
    ImGui::PopStyleColor();
    ImGui::SameLine(0.0f, 0.0f);

    // The tail rather than the head: the interesting end of something being
    // typed is the end. Both cuts are made on character boundaries -- ImGui
    // draws half a character as a replacement glyph.
    const std::string_view tail =
        utf8_drop_partial_tail(utf8_tail(call.arguments, kTypingTailBytes));
    ImGui::PushStyleColor(ImGuiCol_Text, kHintColour);
    draw_wrapped(nullptr, tail);
    ImGui::PopStyleColor();
}

// ImGui 1.92 bakes glyphs on demand instead of from a fixed range list, so a
// font is loaded whole: every codepoint the file covers -- Cyrillic, Greek,
// CJK -- renders without being declared up front, and the atlas only grows for
// what is actually shown. That is why there is no --font-ranges here.
//
// Returns nullptr rather than asserting when the file will not load, which is
// what ImFontFlags_NoLoadError buys.
ImFont* add_font(const std::filesystem::path& path, float size) {
    ImFontConfig cfg;
    cfg.Flags |= ImFontFlags_NoLoadError;
    return ImGui::GetIO().Fonts->AddFontFromFileTTF(path.string().c_str(), size, &cfg);
}

// A named font that will not load is fatal; a guessed one is not. Reported
// here rather than by the caller because only this function knows which of the
// two happened.
Status load_font(const FontOptions& font) {
    if (font.path) {
        const std::string name = font.path->string();
        // Checked before handing it over: ImGui's own loader asserts on a file
        // that is not a font, and an assert is not an error message.
        if (!is_font_file(*font.path) || add_font(*font.path, font.size) == nullptr)
            return fail("cannot load font '{}': unreadable, or not a TTF/OTF file", name);
        log::info("overlay font: {}", name);
        return {};
    }

    const auto found = find_system_font();
    if (!found) {
        log::warn("no system font found; falling back to the built-in one, which has ASCII "
                  "only. Pass --font PATH (or set SLOPOMATIC_FONT) for anything else.");
        return {};
    }
    if (add_font(*found, font.size) == nullptr) {
        log::warn("system font '{}' would not load; falling back to the built-in ASCII one",
                  found->string());
        return {};
    }
    log::info("overlay font: {} (found automatically; --font PATH overrides)", found->string());
    return {};
}

}  // namespace

Overlay::~Overlay() {
    if (!ready_) return;
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
}

Status Overlay::init(void* sdl_window, void* gl_context, const FontOptions& font) {
    if (sdl_window == nullptr || gl_context == nullptr)
        return fail("overlay needs a window and a GL context");

    IMGUI_CHECKVERSION();
    if (ImGui::CreateContext() == nullptr) return fail("ImGui::CreateContext failed");

    // Every failure below has to unwind the context it was created after,
    // because the caller has nothing to destroy it with: init() failing means
    // there is no overlay, and ~Overlay only cleans up a successful one.
    auto abandon = [](Error error) -> Status {
        ImGui::DestroyContext();
        return std::unexpected(std::move(error));
    };

    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // do not litter the working directory
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0f;
    style.WindowBorderSize = 0.0f;
    style.ScrollbarSize = 10.0f;

    const float scale = SDL_GetWindowDisplayScale(static_cast<SDL_Window*>(sdl_window));
    if (scale > 0.0f) style.ScaleAllSizes(scale);
    // FontSizeBase is the size everything is drawn at, FontScaleDpi the
    // per-monitor multiplier on top: 1.92 scales fonts through the style
    // rather than by baking a second atlas, so this applies to the built-in
    // font as much as to a loaded one.
    style.FontSizeBase = font.size;
    style.FontScaleDpi = scale > 0.0f ? scale : 1.0f;

    if (auto status = load_font(font); !status) return abandon(std::move(status.error()));

    if (!ImGui_ImplSDL3_InitForOpenGL(static_cast<SDL_Window*>(sdl_window), gl_context))
        return abandon(Error{"ImGui SDL3 backend failed to initialise"});
    if (!ImGui_ImplOpenGL3_Init("#version 330 core")) {
        ImGui_ImplSDL3_Shutdown();
        return abandon(Error{"ImGui OpenGL3 backend failed to initialise"});
    }

    ready_ = true;
    return {};
}

void Overlay::set_background_alpha(float alpha) {
    background_alpha_ = alpha < 0.0f ? 0.0f : (alpha > 1.0f ? 1.0f : alpha);
}

void Overlay::on_event(const void* sdl_event) {
    if (!ready_) return;
    ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event*>(sdl_event));
}

bool Overlay::wants_keyboard() const {
    if (!ready_ || !visible_) return false;
    return ImGui::GetIO().WantTextInput;
}

std::string Overlay::draw(const Transcript& transcript, bool busy, int width, int height) {
    if (!ready_) return {};

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();

    std::string submitted;

    if (visible_) {
        const auto size = ImVec2(static_cast<float>(width), static_cast<float>(height));
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(size);
        // Mostly transparent: this is a shader tool, and the shader is what the
        // panel is covering. --overlay-alpha moves it either way.
        ImGui::SetNextWindowBgAlpha(background_alpha_);

        constexpr ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoBringToFrontOnFocus;

        if (ImGui::Begin("slopomatic", nullptr, flags)) {
            const float input_height = ImGui::GetFrameHeightWithSpacing() * 2.0f;

            // The strip for a call being typed is a fixed three lines: the
            // arguments grow without limit, and a strip that grew with them
            // would walk the log off the top of the screen.
            const auto& typing = transcript.pending();
            const float typing_lines = ImGui::GetTextLineHeightWithSpacing() * 3.0f;
            const float typing_height =
                typing.empty() ? 0.0f : typing_lines + ImGui::GetStyle().ItemSpacing.y * 2.0f;

            if (ImGui::BeginChild("log", ImVec2(0.0f, -(input_height + typing_height)))) {
                for (const auto& entry : transcript.entries()) draw_entry(entry, verbose_);

                if (!transcript.status().empty()) {
                    ImGui::PushStyleColor(ImGuiCol_Text, kHintColour);
                    draw_wrapped("  ... ", transcript.status());
                    ImGui::PopStyleColor();
                }

                // Follow the tail whenever anything new arrives.
                if (transcript.revision() != last_revision_) {
                    last_revision_ = transcript.revision();
                    ImGui::SetScrollHereY(1.0f);
                }
            }
            ImGui::EndChild();

            if (!typing.empty()) {
                ImGui::Separator();
                if (ImGui::BeginChild("typing", ImVec2(0.0f, typing_lines))) {
                    for (const auto& call : typing) draw_typing(call);
                    // Unconditionally, every frame: this strip is a ticker, and
                    // the newest characters are the whole point of it.
                    ImGui::SetScrollHereY(1.0f);
                }
                ImGui::EndChild();
            }

            ImGui::Separator();

            // Typing is always allowed; sending is not, while a turn runs.
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  busy ? kHintColour : ImGui::GetStyle().Colors[ImGuiCol_Text]);
            if (focus_input_) {
                ImGui::SetKeyboardFocusHere();
                focus_input_ = false;
            }
            // Multi-line so a long instruction is readable, but Enter still
            // sends: Ctrl+Enter is ImGui's own way to insert a newline.
            const bool entered = ImGui::InputTextMultiline(
                "##prompt", &input_, ImVec2(-1.0f, ImGui::GetTextLineHeight() * 2.2f),
                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CtrlEnterForNewLine);
            ImGui::PopStyleColor();

            if (entered && !busy && !input_.empty()) {
                submitted = std::exchange(input_, std::string());
                focus_input_ = true;  // keep the caret where the user expects it
            }

            ImGui::PushStyleColor(ImGuiCol_Text, kHintColour);
            ImGui::TextUnformatted(
                busy ? "working -- sending is disabled until this turn finishes"
                     : verbose_
                           ? "enter sends   F1 hide detail   F11 overlay   F12 fullscreen   esc quit"
                           : "enter sends   F1 full transcript   F11 overlay   F12 fullscreen   "
                             "esc quit");
            ImGui::PopStyleColor();
        }
        ImGui::End();
    }

    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    return submitted;
}

}  // namespace slop
