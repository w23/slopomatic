# Design decisions

Decision record for slopomatic. `AGENTS.md` holds the roadmap (what); this file holds
the resolved architecture (how, and why). Anything not decided here is listed under
"Deferred" — do not silently invent an answer for those, ask.

## 0. Ground rules

- Language: C++23, plain headers. **No C++20 modules** (toolchain support still unreliable).
- Error handling: `std::expected<T, Error>` for anything fallible at runtime (file IO,
  shader compile, HTTP, tool dispatch). Exceptions only for fatal startup failures.
- Platform focus: **Linux first**. Windows stays a roadmap goal; avoid gratuitously
  Linux-only code, but do not spend effort on Windows until it is asked for.
  (The surfaceless-EGL headless backend is the one knowingly Linux-only piece.)
- Toolchain: gcc and clang, warnings-as-errors, ASan+UBSan in Debug, clang-format and
  clang-tidy in the repo from the start.
- Build: CMake + `FetchContent` with pinned tags; `SLOP_USE_SYSTEM_<dep>=ON` escape
  hatches. Third-party single-file deps (glad, stb) vendored under `third_party/`.
- License: WTFPL.
- Binary name: `slopomatic`. Window title: `slopomatic`.
- Shader path: defaults to `shader.glsl` relative to CWD; overridable as a free CLI arg.

## 1. Threading and GL ownership

One thread ever touches OpenGL: the **render thread** (which is the main thread in
windowed mode). The agent runs on a worker thread and never makes a GL call.

- GL-side work requested by the agent (`compile`, `screenshot`) is pushed onto a
  `GlTaskQueue` as a callable + `std::promise`; the render thread drains the queue once
  per frame between the shader draw and the swap, and the agent thread blocks on the
  future.
- Consequence: the render loop keeps animating at vsync while an LLM turn is in flight.
- Consequence: tasks must be short. A GLSL compile is short. Do not add anything to the
  queue that can block for seconds.

## 2. Shader contract

The `.glsl` file is **complete and self-contained**. Nothing is injected or prepended, so
line numbers in driver error logs are literally the line numbers in the file. The AI must
therefore be told not to delete the boilerplate.

Required preamble in every fragment shader (also present in the starter shader):

```glsl
#version 330 core

uniform float fTime;        // seconds since start, wraps at ~1073.7 s
uniform vec2  v2Resolution; // framebuffer size in physical pixels

layout(location = 0) out vec4 v4FragColor;
```

- GL 3.3 core profile.
- The vertex shader is fixed, internal, and not user- or AI-visible:

```glsl
#version 330 core
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
```

  One `glDrawArrays(GL_TRIANGLES, 0, 3)` with an empty VAO covers the screen.
- Starter `shader.glsl` draws a Bonzomatic-style tunnel.

### Time

`fTime` is derived from an integer microsecond counter (`steady_clock`), masked, then
converted to float exactly once per frame:

```cpp
int64_t us = duration_cast<microseconds>(now - start).count();
float fTime = float(us & 0x3FFFFFFF) * 1e-6f;  // wraps at 1073.741824 s
```

A single AND, wrap period ≈1073.7 s, worst-case float resolution ≈122 µs. Good enough.
`fTime` does **not** reset on recompile — the visual stays continuous. No pause, step,
or speed controls.

### Shader ownership

The file is read **once at startup**. From then on the in-memory buffer is the single
source of truth; it is written back to disk after each *successful* compile. No file
watching, no external-edit reconciliation, no undo history, no backups.

If the shader present at startup fails to compile, the app logs the error and renders a
built-in fallback (flat magenta). The window always opens.

## 3. Rendering backends

Two context-creation backends behind one interface; everything above them is shared.

### Windowed (`SDL3`)

SDL3 for window, GL 3.3 core context, and event handling. **Vsync on.** Windowed only
for now, no fullscreen. On resize: `glViewport` + update `v2Resolution`. `v2Resolution`
is in physical pixels (SDL3 pixel size, not points).

### Headless (surfaceless EGL)

Must run on a CI box with **no X11 and no Wayland**, so an SDL hidden window is not an
option. Path:

- `eglGetPlatformDisplayEXT(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, ...)`,
  `eglBindAPI(EGL_OPENGL_API)`, GL 3.3 core context via `EGL_KHR_create_context`,
  `eglMakeCurrent` with `EGL_NO_SURFACE` for both draw and read.
- There is no default framebuffer in surfaceless mode, so rendering into an FBO
  (RGBA8 renderbuffer or texture) is mandatory, not an optimization. The windowed path
  can share that FBO code for screenshots.
- SDL video is not initialized at all in this mode.
- CI uses Mesa llvmpipe (`LIBGL_ALWAYS_SOFTWARE=1`); a real GPU is used if EGL offers one.

### GL loading

glad2, vendored generated sources, configured for GL 3.3 core **and** EGL so both
backends use one loader.

### PNG output

`stb_image_write.h`. Read back the FBO, flip vertically, write RGB8 (opaque; no alpha
channel, no sRGB framebuffer, no gamma conversion applied). Default headless size
**1920x1080**, default frame time **`--time 1.0`** (many shaders are black at t=0).

## 4. CLI and configuration

```
slopomatic [shader.glsl]
           [--headless] [--size WxH] [--time SECONDS]
           [--prompt "..."] [--no-vision]
```

Configuration comes from the environment only. No config file.

| Variable | Meaning |
| --- | --- |
| `SLOPOMATIC_API_URL` | OpenAI-compatible base URL |
| `SLOPOMATIC_API_KEY` | Bearer token; **may be empty** (local endpoints) |
| `SLOPOMATIC_MODEL` | Model name |

No temperature/seed/max-tokens knobs yet.

Headless with `--prompt` is the phase-2 acceptance path *and* the stand-in for a test
harness: run one prompt to completion, then write `shader.glsl` and `shader.png`. If the
agent's final compile fails, write neither and exit non-zero.

## 5. Agent (phase 2)

### Transport

`POST {SLOPOMATIC_API_URL}/chat/completions` — the maximally compatible flavor (llama.cpp,
ollama, LM Studio, OpenRouter, OpenAI all speak it). Native `tools` / `tool_calls` only;
**tool-calling support is a hard requirement** for the model, with no text-protocol
fallback. libcurl (multi interface) + nlohmann/json, **SSE streaming from day one** so the
phase-3 overlay does not require a rewrite.

Robustness, deliberately minimal for now:

- 10 s no-data timeout (curl low-speed limit), then treat as failure.
- Retry forever on any error, 5 s fixed delay.
- No rate-limit handling, no context-length management, no cancellation. Revisit later.

Vision is assumed **on** unless `--no-vision` is passed. (There is no portable way to
detect it: OpenAI's `/v1/models` returns only id/created/owned_by; only OpenRouter and
ollama expose modality metadata, via incompatible endpoints.)

### History

One chat history for the process lifetime. It grows unbounded, and that is accepted for
now — no compaction, no image eviction. Screenshots are **ephemeral**: an image is sent
in the turn it was taken and stripped from the retained history afterwards.

### System prompt

Short. States: this is a live shader-coding tool; edit the single GLSL fragment shader to
serve user requests; use the provided tools; keep the boilerplate intact; report back
briefly, do not narrate at length.

### Tools

Five, not four — `write` is added because a whole-shader rewrite is only ~2k tokens and
avoids a whole class of patch failures.

| Tool | Args | Behavior |
| --- | --- | --- |
| `read` | — | Full current source, line-numbered (`cat -n` style). |
| `edit` | `old_string`, `new_string`, `replace_all?` | Exact string replacement. Errors if `old_string` is absent or non-unique (unless `replace_all`). No line/offset addressing. |
| `write` | `content` | Replace the whole buffer. |
| `compile` | — | Compile+link on the render thread. On success, swap the live program and save to disk. Returns the driver log either way. |
| `screenshot` | `t?` | Capture a frame; `t` defaults to the live time. Downscaled to max 768 px before sending, as PNG. |

`edit`/`write` touch only the in-memory buffer; nothing reaches the screen or the disk
until `compile` succeeds. A failed compile leaves the previously running program live.

### Turn loop

Standard loop: send history → model replies with `tool_calls` → dispatch → append results
→ repeat until the model returns a plain message.

When the model ends its turn with edits made since the last successful compile, append a
**synthetic user message** telling it to compile, and continue the loop. (A synthetic
message, not a fabricated assistant `tool_call` — strict endpoints reject the latter.)
No cap on fix-up attempts yet; no automatic revert on repeated failure.

### Logging

Everything to stderr for now, including streamed model output in headless mode.

## 6. Known hazards

- **GPU hang.** An AI-authored `for(;;)` or a pathologically heavy loop will hang the GPU
  — TDR on Windows, a wedged compositor on Linux. Accepted risk for now. When it becomes
  a problem, the first move is a `GL_KHR_robustness` context plus reset detection so the
  app can recover instead of rendering garbage forever.

## 7. Deferred — do not decide unilaterally

- Phase 3 (overlay/chat UI): toolkit choice, toggle key, input capture, whether the
  source is shown read-only, queuing input while the agent works. All open.
- Real test scaffolding: unit-test framework, golden-image comparison, recorded HTTP
  fixtures for agent tests. Deliberately postponed until after phase 2.
- Context growth, cancellation, retry limits, rate limiting.
- Multipass / framebuffer feedback, external textures, audio FFT. Build the simplest
  single-pass thing now and refactor when these land; do not pre-generalize beyond
  keeping uniform binding in a small table.
- Windows support.
