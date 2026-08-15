# Project goals
Shader live-vibe-coding environment. Think Bonzomatic for sloperators: direct GLSL editor is disabled, and only AI prompt is enabled.

Roadmap below is the *what*. Resolved architecture and design decisions live in `DESIGN.md` — read it before implementing anything, and do not re-decide what it already settles.

## Roadmap
### Phase one: basic setup
Builds the basic app with rendering and test scaffolding.
- Cross-platform (Linux, Windows) native desktop application
- Uses modern C++23, but with rather lean and minimalistic design and code patterns, and proper memory and resource lifetime management.
- Uses CMake build system
- Uses SDL3 for modern core profile OpenGL context initialization, window and event managements.
- Single fullscreen fragment shader (one triangle covering the entire screen generated in vertex shader based on `gl_VertexID`).
    - pass `uniform float fTime;` time in seconds since program start (should be handled with at least microseconds integer precision on CPU side, wrapping around to zero at around 1024 second mark to avoid floating point imprecision at large values)
    - pass `uniform vec2 v2Resolution;` current window resolution
- Shader is loaded from and saved to `shader.glsl` file (can be specified using free cli arg). A missing file is not an error: the built-in starter tunnel (similar to Bonzomatic) is used, and nothing is written until an edit compiles. See `DESIGN.md`.
- Additional headless build (separate `headslop` binary, see `DESIGN.md`) that uses no-display EGL to draw a single frame of the specified shader file and saves a single frame of it into a file with same name as shader but with .png extension
    - use stb_image.h to save files

### Phase two: vibe-coding proof-of-concept
Shader generation using LLM.
- URL and token for OpenAI-like API endpoint can be specified (either env, or cli)
- Add a single-shot `--prompt` argument that is used to query the endpoint to edit the shader.

Internal operation is like this:
- There's only one complete chat history live during program lifetime.
- There is very short system prompt that describes that this is a shader livecoding tool, and its purpose is to live-edit GLSL shaders based on user requests, and it must use provided tools to fulfill the requests. It must not be too verbose explaining what it does back to the user, just a brief report is fine.
- AI is provided with 4 tools that it must use to fulfill user request:
    - `read` and `edit` current shader source -- as usual read/edit/write tools go with filesystem files, lines and offsets and such, but here we have only one file and it is implicit.
    - `compile` -- after the model is done editing, it must call this tool to invoke the GLSL compiler. The tool compiles the shader, and passes back any error or warnings back to the model. If there were no errors, then currently running shader program is substitued by the new one and is displayer to the user.
    - `screenshot` -- takes the screenshot, and feeds it into the LLM if it has visual capabilities. The model can use it to verify results of its work. The model is encouraged, but not required, to use it after each successful compilation.
        - Vision cannot be detected portably; assumed on, disabled with `--no-vision`. See `DESIGN.md`.
- AI *must* finish all editing sessions by compiling the shader, and iterate on fixing compilation errors, if any. Implicit `compile` tool call with its output fed back to the API can be added if the API returned that model has completed serving the request and waits for more.

### Phase three: text display and interactive loop  (done)
Use togglable half-transparent text editor overlay on top of the rendered shader to provide chat interface: display AI output, and provide chat input interface.
- Dear ImGui, with the SDL3 and OpenGL3 backends. See `DESIGN.md` for the keys and the turn model.
- The overlay font is configurable (`--font`, `SLOPOMATIC_FONT`, `--font-size`) and falls back to a
  system font, so prompts and replies are not limited to ASCII. See `DESIGN.md`.

### Phase four: cancellation
Stop a turn that is already running (`Esc`), without quitting. Reopens the threading
model: either a message-queue interface between the render and agent threads, or
collapsing to a single thread that polls curl.

### Future features to keep in mind
- Highlighed GLSL sources output with live focusing on what model is reading/editing now.
- framebuffer feedback support
- external texture files support
- miniaudio and kiss-fft for sound FFT input (like Bonzomatic).
