#include "ui/overlay.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>
#include <misc/cpp/imgui_stdlib.h>

#include <utility>

namespace slop {
namespace {

constexpr ImVec4 kUserColour{0.62f, 0.80f, 1.00f, 1.0f};
constexpr ImVec4 kToolColour{0.60f, 0.60f, 0.62f, 1.0f};
constexpr ImVec4 kFailColour{1.00f, 0.55f, 0.45f, 1.0f};
constexpr ImVec4 kHintColour{0.55f, 0.55f, 0.58f, 1.0f};
constexpr ImVec4 kThinkColour{0.48f, 0.52f, 0.45f, 1.0f};

void draw_detail(const std::string& detail) {
    if (detail.empty()) return;
    ImGui::PushStyleColor(ImGuiCol_Text, kHintColour);
    ImGui::Indent();
    ImGui::TextWrapped("%s", detail.c_str());
    ImGui::Unindent();
    ImGui::PopStyleColor();
}

void draw_entry(const TranscriptEntry& entry, bool verbose) {
    switch (entry.kind) {
        case TranscriptEntry::Kind::User:
            ImGui::PushStyleColor(ImGuiCol_Text, kUserColour);
            ImGui::TextWrapped("> %s", entry.text.c_str());
            ImGui::PopStyleColor();
            break;

        case TranscriptEntry::Kind::Assistant:
            ImGui::TextWrapped("%s", entry.text.c_str());
            break;

        case TranscriptEntry::Kind::Reasoning:
            if (!verbose) return;  // thinking is hidden unless asked for
            ImGui::PushStyleColor(ImGuiCol_Text, kThinkColour);
            ImGui::TextWrapped("(thinking) %s", entry.text.c_str());
            ImGui::PopStyleColor();
            break;

        case TranscriptEntry::Kind::Tool:
            ImGui::PushStyleColor(ImGuiCol_Text, entry.ok ? kToolColour : kFailColour);
            ImGui::TextWrapped("  [%s %s]", entry.name.c_str(), entry.text.c_str());
            ImGui::PopStyleColor();
            if (verbose) draw_detail(entry.detail);
            break;

        case TranscriptEntry::Kind::Error:
            ImGui::PushStyleColor(ImGuiCol_Text, kFailColour);
            ImGui::TextWrapped("  ! %s", entry.text.c_str());
            ImGui::PopStyleColor();
            break;
    }
}

}  // namespace

Overlay::~Overlay() {
    if (!ready_) return;
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
}

Status Overlay::init(void* sdl_window, void* gl_context) {
    if (sdl_window == nullptr || gl_context == nullptr)
        return fail("overlay needs a window and a GL context");

    IMGUI_CHECKVERSION();
    if (ImGui::CreateContext() == nullptr) return fail("ImGui::CreateContext failed");

    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // do not litter the working directory
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0f;
    style.WindowBorderSize = 0.0f;
    style.ScrollbarSize = 10.0f;

    // No embedded font: the built-in one scaled by the display scale keeps the
    // binary free of a blob, at the cost of looking plain.
    const float scale = SDL_GetWindowDisplayScale(static_cast<SDL_Window*>(sdl_window));
    if (scale > 0.0f) style.ScaleAllSizes(scale);

    if (!ImGui_ImplSDL3_InitForOpenGL(static_cast<SDL_Window*>(sdl_window), gl_context))
        return fail("ImGui SDL3 backend failed to initialise");
    if (!ImGui_ImplOpenGL3_Init("#version 330 core")) {
        ImGui_ImplSDL3_Shutdown();
        return fail("ImGui OpenGL3 backend failed to initialise");
    }

    ready_ = true;
    return {};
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
        // Half-transparent: the shader stays visible through the chat.
        ImGui::SetNextWindowBgAlpha(0.55f);

        constexpr ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoBringToFrontOnFocus;

        if (ImGui::Begin("slopomatic", nullptr, flags)) {
            const float input_height = ImGui::GetFrameHeightWithSpacing() * 2.0f;
            if (ImGui::BeginChild("log", ImVec2(0.0f, -input_height))) {
                for (const auto& entry : transcript.entries()) draw_entry(entry, verbose_);

                if (!transcript.status().empty()) {
                    ImGui::PushStyleColor(ImGuiCol_Text, kHintColour);
                    ImGui::TextWrapped("  ... %s", transcript.status().c_str());
                    ImGui::PopStyleColor();
                }

                // Follow the tail whenever anything new arrives.
                if (transcript.revision() != last_revision_) {
                    last_revision_ = transcript.revision();
                    ImGui::SetScrollHereY(1.0f);
                }
            }
            ImGui::EndChild();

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
