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
- Toolchain: gcc and clang, warnings-as-errors, sanitizers in Debug (`SLOP_SANITIZER`:
  `address` = ASan+UBSan with `-fno-sanitize-recover`, `thread` = TSan, or `none` —
  address and thread cannot coexist in one binary).
- Build: CMake + `FetchContent` with pinned tags (SDL3 is fetched only when not found on
  the system). Third-party single-file deps (glad, stb) vendored under `third_party/`, so
  nothing is downloaded at build time for `headslop`. System packages: see `README.md`.
  Header-only dependencies (nlohmann_json, doctest) are fetched with `SOURCE_SUBDIR`
  pointed at a directory that has no `CMakeLists.txt`, so they are downloaded but never
  configured. We only ever wanted their headers, and it keeps their ancient
  `cmake_minimum_required` lines — which CMake 4 rejects outright — from being read at all.
- License: WTFPL.
- Binaries: `slopomatic` (windowed) and `headslop` (headless, Linux-only). Window title:
  `slopomatic`.
- Shader path: defaults to `shader.glsl` relative to CWD; overridable as a free CLI arg.

## 1. Threading and GL ownership

One thread ever touches OpenGL: the **render thread**, which is the main thread in both
binaries. The agent always runs on a worker thread and never makes a GL call — the same
model in `headslop` as in `slopomatic`, so there is one agent lifecycle to reason about
instead of two.

**The render thread owns the relationship.** The agent never calls into the renderer and
never touches UI state: it *publishes* and waits, and the render thread comes to it.

- At most **one request outstanding** (`compile` or `screenshot`), so the marshaling is a
  single slot in `Session`, not a queue. No type erasure, no futures, and no broken
  promise to catch when the renderer goes away.
- Agent output (streamed text, tool activity, errors) is published as `AgentEvent` values
  that the render thread drains and hands to an `AgentEventSink`. Rendering them on the
  render thread is what lets phase 3 draw them in the overlay directly.
- `slopomatic` pumps once per frame, between the shader draw and the swap — exactly when
  the back buffer holds the frame about to be shown, so a screenshot read there is what
  the user sees.
- `headslop` has no frame loop; it pumps blocking until the agent finishes.
- Consequence: the render loop keeps animating at vsync while an LLM turn is in flight.
- Consequence: served work must be short. A GLSL compile is short. Nothing that can block
  for seconds belongs in the slot.

The one thing the render thread cannot do is answer the retry question, which would freeze
the window while a prompt nobody can see sits on the terminal. That is answered on the
agent thread through a callable injected into `Session`, alongside `capture`.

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
source of truth. No file watching, no external-edit reconciliation, no undo history, no
backups.

A **missing file is not an error**: the buffer starts from `kDefaultShader`, the tunnel
built into the binary, and the requested path is remembered for later. Anything else that
goes wrong while reading — a directory, bad permissions, an I/O failure — still fails,
because those are mistakes worth reporting rather than silently papering over.

Writing happens after a successful compile **and only when the buffer is dirty**. That one
rule gives the behaviour that matters: running the tool on a fresh directory shows the
built-in shader and leaves the filesystem exactly as it was found; the file appears on the
first compiled edit, at the path originally asked for. It also stops the startup compile
from rewriting an untouched file.

The default lives in `src/shader/default_shader.hpp` rather than as a shipped `.glsl`, so
there is exactly one copy of it and nothing to drift.

If the shader present at startup fails to compile, the app logs the error and renders a
built-in fallback (flat magenta). The window always opens.

## 3. Rendering backends

**Two executables**, not one binary with a mode flag — see §6. `slopomatic` links SDL3 and
never links EGL; `headslop` links EGL and never links SDL. Everything above the context is
shared library code.

### Windowed (`SDL3`)

SDL3 for window, GL 3.3 core context, and event handling. **Vsync on.** Borderless
fullscreen on `F12`. On resize: `glViewport` + update `v2Resolution`. `v2Resolution`
is in physical pixels (SDL3 pixel size, not points).

### Headless (surfaceless EGL)

Must run on a CI box with **no X11 and no Wayland**, so an SDL hidden window is not an
option. Path:

- `eglGetPlatformDisplayEXT(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, ...)`,
  `eglBindAPI(EGL_OPENGL_API)`, GL 3.3 core context via `EGL_KHR_create_context`,
  `eglMakeCurrent` with `EGL_NO_SURFACE` for both draw and read.
- There is no default framebuffer in surfaceless mode, so rendering into an FBO (RGBA8
  renderbuffer) is mandatory, not an optimization. It is bound once at startup and never
  rebound. The windowed binary never creates an FBO at all — it draws to FB 0.
- EGL is linked directly (`libEGL`; this path is Linux-only regardless), with
  `eglGetPlatformDisplayEXT` fetched through `eglGetProcAddress`. No glad-EGL loader.
- CI uses Mesa llvmpipe (`LIBGL_ALWAYS_SOFTWARE=1`); a real GPU is used if EGL offers one.

### No render target abstraction

`Renderer::draw(FrameParams)` takes no target. Each binary binds its framebuffer exactly
once at startup and never rebinds, so a `Target` type would abstract over a single
`glBindFramebuffer` call per process. The genuinely shared piece is one function:
`Image readback(w, h)`, which reads whatever is currently bound
(`GL_PACK_ALIGNMENT = 1`, flipped on the way out).

### GL loading

glad2, vendored generated sources, GL 3.3 core only. `gl::load(GLADloadfunc)` takes the
proc-address getter as a parameter, so `render` does not depend on `platform` — each
backend calls it with its own `SDL_GL_GetProcAddress` / `eglGetProcAddress`.

### PNG output

`stb_image_write.h`. Read back the FBO, flip vertically, write RGB8 (opaque; no alpha
channel, no sRGB framebuffer, no gamma conversion applied). Default headless size
**1920x1080**, default frame time **`--time 1.0`** (many shaders are black at t=0).

## 4. CLI and configuration

```
slopomatic [shader.glsl] [--size WxH] [--prompt "..."] [--no-vision] [--strict]
           [--font PATH] [--font-size N]
headslop   [shader.glsl] [--size WxH] [--time SECONDS] [--prompt "..."] [--no-vision]
           [--strict]
```

Hand-rolled parsing (~80 lines, no dependency) over shared helpers in `util`. `Config` is
composed, not inherited: a common `Config { path shader; ApiConfig api; optional<string>
prompt; bool vision; ivec2 size; }` plus a `time` field that only `headslop` declares.
`--size` is the initial window size for `slopomatic` and the render size for `headslop`.

API configuration comes from the environment only. No config file.

| Variable | Fallback | Meaning |
| --- | --- | --- |
| `SLOPOMATIC_API_URL` | `OPENAI_BASE_URL`, `OPENAI_API_BASE` | base URL; `/chat/completions` is appended unless already present |
| `SLOPOMATIC_API_KEY` | `OPENAI_API_KEY` | bearer token; **may be empty** (local endpoints) |
| `SLOPOMATIC_MODEL` | `OPENAI_MODEL` | model name |

The `OPENAI_*` fallbacks exist because that is what most tooling already exports.

`SLOPOMATIC_FONT` is the one non-API variable, read by `slopomatic` only and overridden by
`--font`; see the overlay's font section for why it is fatal when it will not load.

No temperature/seed/max-tokens knobs yet.

`headslop --prompt` is the phase-2 acceptance path *and* the stand-in for a test harness:
run one prompt to completion, then write `shader.glsl` and `shader.png`. If the agent's
final compile fails, write neither and exit non-zero. `headslop` without `--prompt` just
renders one frame of the existing shader (the phase-1 deliverable).

A shader that does not compile **at startup** is fatal only without `--prompt`. With one,
"my shader is broken, fix it" is exactly when the agent is most useful, so the run
continues and is judged by whether anything compiled by the end.

## 5. Agent (phase 2)

### Transport

`POST {SLOPOMATIC_API_URL}/chat/completions` — the maximally compatible flavor (llama.cpp,
ollama, LM Studio, OpenRouter, OpenAI all speak it). Native `tools` / `tool_calls` only;
**tool-calling support is a hard requirement** for the model, with no text-protocol
fallback. libcurl (multi interface) + nlohmann/json, **SSE streaming from day one** so the
phase-3 overlay does not require a rewrite.

Robustness, deliberately minimal for now:

- No total request timeout, ever: a long generation is normal work. The only deadline is
  `--stall-timeout SEC` (default 300, curl's low-speed limit), the silence after which the
  connection is presumed dead. It is minutes rather than seconds because **silence is not
  a symptom**: a server processing the prompt — a screenshot most of all — emits nothing
  until the first token, and the original 10 s made every vision round trip fail and
  retry, which only made the next attempt slower. `0` disables the deadline; it is safe
  only where something can cancel. `--connect-timeout SEC` (default 10) is separate.
- Waiting is made visible rather than left to look like a hang. The transport reports
  progress about once a second (`HttpRequest::on_progress`, driven by curl's xferinfo
  callback — the same one that serves cancellation), and the agent turns that into a
  `Waiting` event each second until the first byte, plus a `Notice` every 30 s of silence.
  `Waiting` is a status that replaces itself: the overlay shows it on the status line and
  stderr drops it, because a log cannot overwrite its own last line. The notices are what
  a terminal sees. `-v` additionally logs the time to first byte.
- Retry with a 5 s fixed delay on transport failures, 408, 429 and 5xx. **Deviation from
  "retry forever on any error":** other 4xx fail immediately. Retrying a bad API key or a
  malformed request can never succeed, and doing it forever would hang `headslop` in CI
  producing no output at all.
- The retry budget is `--retries N` (default 5) **consecutive** failures **per request**,
  reset on every success, so a long turn survives repeated isolated hiccups.
- When the budget runs out the user is asked whether to keep going, through
  `AgentObserver::on_retry_exhausted`. This is a real resume, not a restart: a failed
  request leaves the history untouched, so answering yes re-issues that same request with
  the turn's tool calls and results still in place. `StderrObserver` asks on the terminal
  and, when stdin is not a tty (a pipe, a CI job), declines silently so the run fails
  instead of hanging on a question nobody can see. Phase 3 answers it with a dialog.
- A `--max-iterations N` stop (default 256) on the tool-call loop, for the same reason: a
  model that loops on tool calls must not spin forever in a batch run. It is a runaway
  stop and nothing more, so the default is far above what an honest hard task needs — a
  long round is many edit/compile/screenshot iterations, and cutting one short throws away
  everything it had built up. `0` disables the limit entirely: safe interactively, where
  the user can cancel, and a way to hang a batch run.
- No rate-limit handling, no context-length management, no cancellation. Revisit later.
- If a server ignores `stream: true` and returns one whole JSON body, the reply is parsed
  from that instead. Cheap insurance for the "OpenAI-like" long tail.

### Request parameters

`--params '<json>'` and `--params-file PATH` merge JSON objects into the request body, in
flag order, top-level keys replaced whole. **Nothing is protected**, `messages` and `tools`
included: the endpoints this talks to disagree about how to ask for anything beyond the
common core — thinking budgets, sampler settings, template arguments — and a whitelist
would be a permanent guessing game about a wire format we do not own. The user knows their
endpoint; the tool does not.

Validated at startup (`check_request_params`), not at the first request, so a typo stops
the program instead of appearing as an API error ten seconds into a session. The check
lives in `chat.cpp` because nlohmann is a private dependency of `slop_agent` and `Config`
must not grow a JSON type in its header.

### Thinking budget

`--max-thinking-seconds N` (default 0 = off) bounds how long a model may deliberate
without having said anything. It is measured in **seconds, not tokens**: there is no
tokeniser here and there will not be one, and seconds are what a livecoder is actually
losing.

What a client can do about it is limited, and the design admits it. Over
`/chat/completions` nothing here can end a generation's thinking — the token that closes
it is the server's to emit, and there is no channel into an in-flight generation. So the
mechanism is: abandon the response (the progress callback returns false, aborting the
transfer) and re-issue the request with a synthetic user message telling the model to act.
Same shape as the "you edited but did not compile" nudge, and for the same reason: a
synthetic user message is the only thing every endpoint accepts.

Consequences, all deliberate:

- The thinking already produced is discarded. It never entered the history in the first
  place, so nothing is lost that would have been kept — but the prompt is paid for twice.
- **Only until the model commits.** `StreamParser::answering()` goes true on the first
  word of content or the first tool-call fragment, and the budget stops applying there.
  Interrupting a model mid-answer would throw away the part worth having.
- Three interruptions per turn (`kMaxThinkingInterruptions`), then the turn fails with a
  message naming the flag. A model that ignores three escalating demands to act will not
  answer the fourth.
- Aborting via the progress callback is indistinguishable at the curl level from a user
  cancel — both surface as `CURLE_ABORTED_BY_CALLBACK` — so the transport reports which it
  was, and the agent checks its own flag before anything else. Without that, a budget
  interruption would be classified as a transport failure and *retried*.

Where the endpoint has a thinking budget of its own, `--params` is the better route: the
server can stop mid-thought, and nothing is thrown away.

Vision is assumed **on** unless `--no-vision` is passed. (There is no portable way to
detect it: OpenAI's `/v1/models` returns only id/created/owned_by; only OpenRouter and
ollama expose modality metadata, via incompatible endpoints.)

### History

One chat history for the process lifetime. It grows unbounded, and that is accepted for
now — no compaction, no image eviction. Screenshots are **ephemeral**: an image is sent
in the turn it was taken and stripped from the retained history afterwards.

Within a turn, every screenshot stays. `--drop-old-screenshots` replaces each one as the
next arrives, and is off by default because it is not free: any rewrite of the history
invalidates the endpoint's prompt cache from the changed message onwards, and re-reading a
long conversation on every request can cost more than the images it saves. Which way that
trades depends on the endpoint, so it is a flag rather than a decision taken here. It
matters most under `--strict`, which returns an image per accepted change.

### System prompt

Short, and **assembled rather than fixed**: parts of it are only true in some
configurations, and a prompt describing tools the model has not been given is worse than
one that says less. The screenshot step is omitted under `--no-vision`, the sentence about
the edit budget when both halves of it are `0`, and the step size when `--max-edit-size` is
`0`. `--strict` swaps the middle of the loop rather than adding to it: there is no compile
step to remember, and a change that was refused never happened, which is a different thing
to recover from than a broken shader on screen. Only steps 3 and 4 differ between the two
modes; the role, the size rule and steps 1 and 2 are one copy shared by both.

It opens by assigning a role: you are a professional shader livecoder, your performance is
running now, you write one fullscreen GLSL fragment shader live in front of an audience,
and the audience sees every change you make -- not only the finished shader. **The user and
the audience are two roles, not one.** The user asks; the audience watches. Keeping them
apart is what makes working in visible steps obvious rather than an arbitrary demand: a
performer does not hide the work from a room that is watching it. An earlier version said
`do not hide your work until it is complete` and had to, because it had only one party in
it.

Then the size rule: do what the user asks, change the shader in small steps, one clear
visual result each, **one change is at most N lines**, never a large rewrite at once. `N`
is `max_edit_size` formatted in, the same field that reaches the `edit` tool description
through `ToolOptions`, so the two statements cannot drift apart. Saying it twice is the
point: the tool states it when a change already exists, and a rule about how big a change
should be is only useful before there is one. Then the loop as numbered steps: read, make
**one** change, compile, fix what failed before doing anything else, look at the result if
it was meant to be visible. Never batch unrelated changes. Then the invariants the file
cannot lose (`#version`, the two uniforms, the output, no vertex shader), and how to
answer: in the user's own language, a sentence or two.

The prompt does not name the program it is running in. Which tool is hosting the model does
not change what the model should do.

The loop is spelled out as steps rather than described as a principle because that is what
weaker models actually follow. For the same reason the procedure is written to
**ASD-STE100**: short sentences, one instruction per sentence, the imperative for anything
the model must do, the active voice, and one word per meaning throughout -- a change is
always a "change", never an "edit", a "tweak" or a "modification".

**The role paragraph is the exception**, and STE is applied moderately rather than
literally for exactly this reason. "Professional", "live", "in front of an audience" are
the words STE would cut first, and they are the ones doing the work there: a role assigned
in those terms is answered in those terms. They pay off where a role is being set and
nowhere else -- inside the numbered steps the same colour would read as licence to
improvise, which is the one thing the steps exist to prevent. The style is a constraint on
the prompt only. This file, the tool descriptions and the code comments are written
normally.

What the prompt deliberately does not carry: optimisation advice, demoscene idioms, or any
aesthetic opinion. Nothing there would survive contact with a specific request, and the one
invariant worth having -- broken code never reaches the screen -- is enforced by the
compile-and-swap, not by asking.

### Tools

Six exist; four are offered by default, and `--strict` offers three (see below). `write`
was added because a whole-shader rewrite is only ~2k
tokens and avoids a class of patch failures — and that turned out to be the problem.
**Offered the tool, models use it for everything**: asked to change two lines they re-emit
the file, and along the way quietly drop or "improve" code nobody asked them to touch, at
the cost of a full rewrite's worth of tokens per round. So `write` is now opt-in
(`--enable-write`), and the default tool set is edit-first.

A tool that is not offered is also *refused* when called anyway, with the reason and a
pointer to `edit`. Models carry habits between sessions and will call a tool that is not
in the list; answering with a plain "unknown tool" invites them to try again.

`move` exists because rearranging is the one refactor string replacement is bad at: with
`edit` alone, moving a block means typing it out twice — once to delete it and once to put
it back — and retyping is where the corruption happens. It is line-addressed, which is the
only sane way to say "this block", and it costs nothing from the edit budget: nothing is
rewritten, so there is nothing new for the compiler to have an opinion about.

| Tool | Args | Behavior |
| --- | --- | --- |
| `read` | — | Full current source, line-numbered (`cat -n` style). |
| `edit` | `old_string`, `new_string`, `replace_all?` | Exact string replacement. Errors if `old_string` is absent or non-unique (unless `replace_all`), or if `new_string` exceeds `--max-edit-size` (default 20 lines), which the description states. No line/offset addressing. |
| `move` | `first`, `last`, `before` | Cut lines `first..last` (1-based, inclusive, as `read` numbers them) and reinsert them in front of line `before`; one past the end means the end. Refuses a range that would land where it started. |
| `write` | `content` | Replace the whole buffer. **Off unless `--enable-write`.** |
| `compile` | — | Compile+link on the render thread. On success, swap the live program and save to disk. Returns the driver log either way. |
| `screenshot` | — | Exactly what is on screen now. `slopomatic`: read back the back buffer between draw and swap. `headslop`: render one frame at `--time`, then read back. Downscaled to max 768 px, sent as PNG. |

`edit`/`write` touch only the in-memory buffer; nothing reaches the screen or the disk
until `compile` succeeds. A failed compile leaves the previously running program live.

`screenshot` deliberately takes **no** time argument. Deterministic capture is already
provided by `headslop --time`, and in the windowed binary a model-chosen `t` would show
the model a frame the user is not looking at.

The chat API has nowhere to hang an image off a tool result, so a screenshot's tool result
is text and the image rides on a **following user message**. That message is what
`strip_images` clears at the end of the turn.

### Strict mode

`--strict` is a second way to run the same tools, in which **nothing is applied that has
not been checked**. Every `edit` and `move` is applied to the buffer, judged, and undone
unless all of it holds: `new_string` within `--max-edit-size` lines, no line written
longer than `--max-line-length` (default 120), and the shader compiles. On a refusal the
buffer goes back to a `ShaderStore::Snapshot` taken before the call — source *and* dirty
flag, or an undone edit would leave the shader looking unsaved when it is exactly what
last compiled — and the model gets the reason. Nothing half-applied survives a refusal,
which is the property the ordinary mode cannot offer: there, a failed compile leaves the
buffer holding a change that is neither on screen nor undone.

It removes steps rather than adding them, and that is the point:

- **No `compile` tool.** A change that was kept is already compiled, saved and live; one
  that was not compiled was not kept. Called anyway it answers with a *success* saying
  there is nothing to do — a refusal would read as a problem with the shader and send the
  model looking for one.
- **No edit budget.** `--max-edits` / `--max-edit-lines` govern editing without compiling,
  which cannot happen here. `budget_spent()` returns false and `note_budget` says nothing.
- **No `write`,** whatever `--enable-write` says. It is the failure this mode exists to
  prevent, and there is no size at which it would pass.
- **A screenshot rides back with every accepted change** (vision permitting), so
  edit → compile → screenshot is one call instead of three.

Enforcement lives in `tools.cpp`, next to the per-edit size cap and for the same reason:
it is a property of one call, decided from its arguments and its result, needing no
history. The loop only learns of it to assemble a different system prompt and to stop
counting a budget with nothing to count.

The line-length rule judges only lines the change **introduces** — a line already in the
shader is compared byte-for-byte and forgiven. Judging the whole file would mean one long
line in a hand-written shader refusing every edit that ever touched it, which is a lock,
not a limit.

A compile failure quotes the **rejected** version around the lines the driver named
(`shader/diagnostics.cpp`: `0:12(5):` for Mesa/glslang, `0(12) :` for NVIDIA), because the
line numbers in that log point at a shader that no longer exists — the excerpt is the only
way for them to mean anything. An unrecognised log is not an error: the log itself is
always passed on, and the excerpt is a bonus.

Screenshots stay in the history by default, as they always have within a turn. Dropping
older ones as new ones arrive is `--drop-old-screenshots`, off by default: rewriting the
history invalidates the endpoint's prompt cache from the changed message onwards, and
re-reading a long conversation on every request can cost more wall-clock time than the
stale images cost tokens. It is a judgement about *this* endpoint, so it is a flag.

### Turn loop

Standard loop: send history → model replies with `tool_calls` → dispatch → append results
→ repeat until the model returns a plain message.

When the model ends its turn with edits made since the last successful compile, append a
**synthetic user message** telling it to compile, and continue the loop. (A synthetic
message, not a fabricated assistant `tool_call` — strict endpoints reject the latter.)
No cap on fix-up attempts yet; no automatic revert on repeated failure.

### Edit budget

Editing is bounded between compiles: `--max-edits N` (default 3) and `--max-edit-lines N`
(default 50), either at `0` to remove that half. Reaching a limit does **not** refuse the
edit — it compiles the shader there and then and folds the compiler's output into the
result of the edit that spent the budget.

The reason is not tidiness. A model that makes five edits and then compiles has written
five changes it has never seen the effect of, and when the compile finally fails it cannot
tell which one is at fault, so it starts guessing — and guessing is what produces the
wholesale rewrites. Compiling early keeps every failure attached to the change that caused
it. Each edit result also states what is left of the budget, so the model can compile
before it is compiled for.

The line half is sized as a few edits rather than one. It was 20 — the same number as the
per-edit cap below — which meant two normal edits spent it, the compile came after almost
every second edit, and `--max-edits` could never be the limit that fired. 50 leaves the
count of edits as the thing that usually triggers the compile, and the line total as the
backstop for a run of unusually large ones.

Alongside it, and unrelated to compiling, is a **hard cap on one edit**: `--max-edit-size
N` (default 20, `0` to lift it). An `edit` that writes more than `N` lines is *refused* —
the shader is left exactly as it was, and the model is told the size it asked for and the
size it may have. This is the other failure mode of the same illness: a model told to
change the sky colour that answers with a fifty-line replacement has stopped working in
steps, and letting that through and compiling it does not help, because there is no way to
attribute what breaks. The number of occurrences does not enter the count —
`replace_all` over thirty one-line matches is a one-line idea repeated, not a thirty-line
rewrite — although the compile budget still charges for all thirty.

The count is `new_string` alone. It used to be the taller of the two sides, which made an
edit that replaced forty lines with three a forty-line edit and refused it: the one shape
of change that *reduces* what there is to go wrong was the hardest one to get past the
limit. What is deleted costs nothing to write and nothing to review, so it is not charged
for. A deletion therefore writes zero lines and can never be too big, and still counts as
one edit against the compile budget, which counts changes made without seeing a compiler.

Whole-line `//` comments are not counted either (`count_written_lines`), and the tool
description says so — a model that believes its comments are charged for writes fewer of
them, which is the opposite of what the limit is for. What is being rationed is code the
compiler will see and the next step has to reason about. A trailing comment on a line of
code is not free, because that line is code. `/* */` is knowingly not understood: doing it
properly means tracking whether the edit began inside a block opened outside it, which is
a parser, and guessing wrong would silently change what the limit means. Blank lines still
count; they are formatting the next reader sees, and they cost nothing to leave in.

The limit is written into the `edit` tool's own description (`tool_specs` builds the text
from `ToolOptions::max_edit_size`), so a model reads the rule before it can break it.
Teaching by refusal alone costs a full round trip, and models that discover the limit that
way have been seen to conclude that editing is broken and reach for `write`. `write`
is exempt: it exists to replace the whole shader, so any size limit on it would refuse
every call it was enabled for — it stays governed by `--enable-write` alone.

Mechanically: tools report `ToolOutcome::lines_changed`, and the turn loop owns the
counters and the policy — `tools.cpp` stays a stateless dispatcher. The hard cap is the
one exception, and deliberately so: it is a property of a single call, decided from its
arguments before the store is touched, and nothing about it needs history. A compile refills the
budget whether it succeeded or not, because seeing the compiler is the point. The forced
compile publishes its own `ToolCall`/`ToolResult` events so it is visible as a call rather
than as text inside someone else's, but in the history it has to ride inside the edit's
tool message: the API allows one tool message per `tool_call_id`, and a forced compile has
no id of its own.

### Logging

Everything to stderr for now, including streamed model output in headless mode.

Colour is a presentation layer over that and nothing more (`util/ansi.hpp`). One global
switch, set once in `main()` before anything can log, and every code is the empty string
while it is off — so call sites concatenate unconditionally, and a redirected log is the
same plain bytes it has always been, escape-free. The switch is on when stderr is a tty,
`TERM` is not `dumb` and `NO_COLOR` is unset; `FORCE_COLOR`/`CLICOLOR_FORCE` replaces the
tty test for the `2> >(less -R)` case. The default is *off*, which is what unit tests and
any other library user get without arranging anything.

Roles, not decoration: the `[lvl]` gutter carries the level, thinking is dimmed, tool
names are cyan, results green or red, and a failed result's body is red — that body is
usually the GLSL compiler, and it is the thing worth reading. The model's answer keeps the
terminal's own colour, because it is the one stream here that is not commentary. Thinking
is dimmed per delta rather than once around the run: a log line from the agent thread
landing in the middle would otherwise inherit the colour and never see its reset.

An `edit` call prints as a diff instead of its arguments (`app/edit_diff.cpp`): `-` lines
in red for `old_string`, `+` in green for `new_string`. No matching and no hunks — the two
sides are what the model asked for verbatim, and lining up two short snippets says less
than printing both. Arguments that do not parse as an edit fall back to the raw JSON,
because a call this cannot read is exactly the one worth seeing. This is stderr only: the
overlay shows tool detail as the model wrote it.

## 6. Module architecture

### Layering

One dependency DAG, enforced by the linker rather than by discipline. Nothing lower knows
anything higher exists.

```
   slopomatic (main)                     headslop (main)
        │                                      │
   platform_sdl ──┐                  ┌── platform_egl
                  ├──── app ─────────┤     (own FBO)
                  │   (session,      │
                  │    config)       │
        ┌─────────┴──────────┬───────┴──────┐
      render              shader          agent
     (glad, stb)          (store)      (curl, json)
        └────────────────────┴──────────────┘
                          util
                (error, log, task_queue, image)
```

Hard rules:

- **`agent/` includes no GL, SDL, or EGL header.** It sees two interfaces (below). This is
  what makes it testable without a context and makes recorded-fixture tests cheap later.
- **`shader/store` includes no GL header.** Text, ops, dirty flag. Trivially testable.
- **`render/` knows nothing of windows, events, or the agent.** Given frame params, draws.
- **`platform/` knows nothing of the renderer** beyond calling `gl::load`.

### CMake targets

Static libs per layer, so a violation is a link error:

```
slop_util           (—)
slop_render         (glad, stb;      → slop_util)
slop_shader         (—;              → slop_util)
slop_agent          (curl, nlohmann; → slop_util, slop_shader)
slop_app            (→ slop_render, slop_shader, slop_agent)
slop_platform_sdl   (SDL3; → slop_render)
slop_platform_egl   (EGL;  → slop_render)

slopomatic = main_windowed.cpp + slop_app + slop_platform_sdl
headslop   = main_headless.cpp + slop_app + slop_platform_egl
```

`slop_agent` links into **both** binaries. The mains are thin wiring (~50 lines each);
anything with substance lives in a lib, or it drifts between the two.

### The two seams that matter

Everything else is file organization. These two are load-bearing.

**`RenderControl`** — the only thing the agent knows about the GPU. Domain-level, not a
generic "run this lambda on the render thread", so the thread marshaling stays an
implementation detail of `Session` and the agent is fakeable in ~20 lines:

```cpp
struct CompileResult { bool ok; std::string log; };  // log carries warnings on success too

struct RenderControl {
    virtual ~RenderControl() = default;
    virtual CompileResult compile_and_swap(std::string_view src) = 0;
    virtual Image         capture() = 0;
};
```

**`AgentObserver`** — the seam phase 3 plugs into. All methods default to no-op. Phase 2
ships `StderrObserver`; phase 3 adds `OverlayObserver` and changes nothing else. This is
also why SSE streaming is worth having from day one — `on_assistant_delta` needs something
to deliver.

```cpp
struct AgentObserver {
    virtual void on_assistant_delta(std::string_view) {}
    virtual void on_tool_call(std::string_view name, std::string_view args_json) {}
    virtual void on_tool_result(std::string_view name, bool ok, std::string_view summary) {}
    virtual void on_error(std::string_view) {}
    virtual void on_turn_end() {}
};
```

### Session

`Session` owns the store, renderer, task queue, and agent, and implements `RenderControl`.
It exists from phase 1 as a near-trivial stub so phase 2 does not rewrite both mains.

`compile_and_swap` is identical in both binaries:

```
post to render thread: renderer.build_program(src)
  ok  → renderer.swap_live(prog); store.mark_clean(); store.save_to_disk();
  err → live program untouched
return { ok, log }
```

Note `save_to_disk` lives here, not in `ShaderStore` — the store never learns that
compiling exists.

`capture` is the *only* thing the two binaries cannot share, so `Session` takes a
`std::function<Image()>` from its main rather than growing a subclass. Both variants are
posted to the queue and run on the render thread.

### Deliberately not abstracted

DRY has a failure mode where you build an interface for two things that merely look alike.

- **No `IPlatform`/`IBackend`.** The lifecycles genuinely differ (an event loop that runs
  forever vs. a script), and after the executable split each has exactly one call site in
  its own main. The only shared precondition — "a context is current and glad is loaded" —
  is established by construction.
- **No `Target` type.** See §3.
- **No `IRenderer`.** One implementation, forever.
- **No tool registry or plugin system.** Five tools, a `string_view` switch in `tools.cpp`,
  a static array of schemas.
- **No templates on any of this.**

### Layout

```
src/
  config.hpp/.cpp           — Config, CLI + env; the one place SLOPOMATIC_* is known
  util/    error.hpp  log.*  task_queue.*  image.*  png.*  base64.*  clock.hpp
           compile_result.hpp
  render/  gl.hpp  program.*  renderer.*  offscreen.*  readback.*
  shader/  store.*
  platform/ sdl_window.*     egl_headless.*
  agent/   render_control.hpp  observer.*  tools.*  http.*  chat.*  loop.*
  app/     session.*  agent_runner.*  main_windowed.cpp  main_headless.cpp
```

Namespace `slop::`, mirroring the directories. Two types sit in `util` purely so that both
`render` (which produces them) and `agent` (which reports them) can see them without
`agent` ever linking the GL loader: `Image`/`png` (encoding is pure bytes, no GL) and
`CompileResult`. Phase 1 needs only `util`, `render`, `shader`, `platform`, `app`.

### Quitting mid-turn

Closing the queue is not enough to stop a turn: while a response is streaming, data keeps
arriving, so no timeout ever fires and a join would wait out the whole generation.

`Session::stop()` therefore cancels first. `CancelToken` is a bare atomic — no mutex, no
condition variable — because it must be safe to set from a signal handler. libcurl offers
no way to abort a transfer from another thread (touching an easy handle from outside the
thread running it is undefined), so cancellation works through the progress callback,
which returns non-zero on the transfer's own thread. Measured abort mid-stream: ~200 ms.

Both binaries install their own `SIGINT`/`SIGTERM` handlers. SDL installs its own that
post a quit event, but only when the signal is not already ignored — and a shell hands
background jobs an inherited `SIG_IGN` for `SIGINT`. Owning the handler makes Ctrl-C
behave identically everywhere and lets it abort an in-flight request immediately.

## 7. Overlay (phase 3)

A togglable, mostly transparent chat overlay drawn on top of the running shader. The
shader keeps animating behind it at vsync.

- **Dear ImGui** with the SDL3 and OpenGL3 backends, pointed at our glad loader
  (`IMGUI_IMPL_OPENGL_LOADER_CUSTOM`) so there is still exactly one GL loader. It lives in
  `slop_ui`, which only `slopomatic` links — `headslop` never sees ImGui or SDL.
- Frame order is **shader → `session.pump()` → ImGui → swap**. The pump stays before ImGui
  so a screenshot still captures the shader alone, not the chat on top of it.
- Layout: one full-window transparent panel, transcript above, input pinned at the bottom.
- Panel background alpha is 0.28 and `--overlay-alpha` moves it across `[0, 1]`. It was
  0.55, which read like a document with a shader somewhere behind it; the point of the
  tool is to watch the shader while the chat runs. Only the background fades — text is
  drawn at full opacity whatever the flag says, since fading it over a moving shader
  costs legibility and buys nothing the background does not already give.

### Font

No TTF is embedded — a blob in the binary buys nothing here — but the font built into
ImGui is ASCII-only, which makes the overlay useless for anyone writing prompts in
anything else. So the font is chosen at startup, in this order:

1. `--font PATH`
2. `SLOPOMATIC_FONT`
3. a search of the usual font directories (`~/.local/share/fonts`, `/usr/local/share`,
   `/usr/share/fonts`, `%SystemRoot%\Fonts`) for a known file name, monospace first —
   the overlay shows shader source and compiler errors, and the built-in font is
   monospace too, so this keeps the automatic choice close to what it replaces
4. ImGui's built-in font, with a warning saying which glyphs that costs

**A font named explicitly must load; a guessed one need not.** Naming a file and silently
getting different glyphs is the one outcome nobody asks for, so (1) and (2) failing stops
the program, while (3) failing only warns. `is_font_file()` sniffs the sfnt signature
first, because ImGui's own loader answers a non-font with an assert rather than an error.

**No glyph ranges.** ImGui 1.92 bakes glyphs on demand (`ImGuiBackendFlags_RendererHasTextures`,
which the OpenGL3 backend sets), so a font is loaded whole: every codepoint the file
covers renders, and the atlas only grows for what is actually drawn. Declaring Cyrillic
or CJK ranges up front — the pre-1.92 way — would buy nothing and cap what works.

Sizing goes through the style rather than a second atlas: `FontSizeBase` is `--font-size`
(default 16 points) and `FontScaleDpi` is the display scale, which is why the same setting
applies to the built-in font as well.

The search itself lives in `util/font.cpp`, not `ui/`, and touches neither ImGui nor SDL.
That is what lets the unit tests drive it over a fixture directory without a window, a GL
context or a font rasteriser. `headslop` compiles it and never calls it, and does not
accept `--font` at all — including from the environment, which the two binaries share.

### Keys

| Key | Meaning |
| --- | --- |
| `F1` | toggle the full transcript (thinking, tool arguments, tool results) |
| `F11` | toggle the overlay |
| `F12` | borderless fullscreen |
| `Esc` | quit (eventually: cancel the running turn first — see below) |
| `Ctrl-Q` | quit, always |

All shortcuts are function keys, and they are honoured **even while the text box has
focus**. That is not a style choice: the input is focused nearly all the time, so a
printable shortcut is only ever typed into it. A backtick toggle was tried first and was
unreachable for exactly that reason.

ImGui sees `Esc` first, so it deactivates an active text field and only a second press
quits. That falls out of ImGui's own behaviour rather than being invented, and it stops a
stray keypress killing the app mid-sentence.

### Transcript detail

The event stream always carries everything: the model's thinking (`reasoning_content`, or
`reasoning` — both spellings appear in the wild), the full tool arguments and the full
tool results. What varies is who shows it.

- **stderr always gets all of it**, untruncated and unedited — including the newlines the
  model wrote. A log you cannot reconstruct a session from is not worth keeping, and it is
  trivially redirected. Colour and the `edit` diff are formatting laid over that same
  complete text (see *Logging*); nothing is dropped for either, and one trailing newline
  on a block is the only byte the formatter takes, because the block ends in a newline of
  its own anyway.
- **The overlay hides thinking and detail by default**, and `F1` reveals them. It also
  trims whitespace at the two ends of every streamed line: a reply ending `"...done.\n\n"`
  drew two empty rows before the tool call it was announcing, and a delta that was
  *only* newlines drew an empty line of its own. Newlines *inside* a line are the model's
  own paragraphing and are left alone. The overlay lays lines out; the model does not.
- **An `edit` is a diff in both**, and from one source: `parse_edit_diff` returns marked
  lines, the log's `format_edit_diff` is the escape-sequence painting laid over those, and
  the overlay draws the same lines in ImGui colours — escape sequences would be drawn
  literally there. It is also why a tool entry keeps its arguments and its result in two
  fields rather than one block of text: one of them is a diff and the other is not.

Reasoning is display-only and never enters the chat history: `Message` has nowhere to put
it, so it cannot be sent back to the model by accident.

**Nothing in the overlay goes through a format string.** `ImGui::TextWrapped("> %s", …)`
formats into one fixed 3 KB scratch buffer (`g.TempBuffer`) and keeps the first 3072
characters, with no warning and no assert; a bare `"%s"` is special-cased to skip
formatting, so which calls truncate depends on whether a prefix was prepended. Thinking
runs past 3 KB in seconds, which is what made the overlay disagree with stderr. Prefixes
are drawn as their own item and the text through `TextUnformatted(begin, end)`.

### Tool calls while they are being typed

Tool calls stream like everything else: the wire sends `tool_calls` fragments carrying an
index, a name and pieces of `arguments` split wherever the tokeniser landed. `StreamParser`
always stitched those back together; what it now also does is report each piece as it
arrives (`ToolDelta`), which turns the longest silence in a turn — a model writing out a
forty-line `edit` — into something visible.

Two rules make that safe to show.

**Nothing is announced before its name.** A fragment of arguments with no idea which tool
they belong to is nothing a display can label, so the parser holds it and delivers it with
the announcement. That keeps the "which tool is it calling" decision in one place rather
than in every sink.

**What is shown may still not happen.** A response can be abandoned — a retried request, a
thinking interruption, a cancel — and a retried request replays the same call from the
start. So a streamed call is never written where it cannot be taken back:

- the **overlay** keeps it in a strip above the input, not in the transcript. `ToolCall`,
  which the agent posts as it dispatches, is what puts it in the log. `StreamReset` and
  `TurnEnd` empty the strip, and since it never reached the entries there is nothing to
  undo.
- **stderr** cannot rewrite what it printed, so it says so instead: `StreamReset` prints a
  line saying the call above was never made. The completed call then prints only what the
  echo could not — the `edit` diff — rather than the same text twice.

`AgentEvent::index` is what pairs a finished call with the fragments already shown; it is
the position in the finished reply, and `-1` for a call the agent made on its own behalf
(the automatic compile), which was never streamed and so prints in full.

The thinking budget cannot collide with any of this: it only fires while nothing but
reasoning has arrived, and the first tool-call fragment is exactly what ends that.

Chunk boundaries are the other hazard, and it is one-sided. A character split across two
writes reassembles in a terminal, so stderr echoes raw bytes; ImGui draws the leftover as
a replacement glyph that flickers away next frame, so the overlay trims to whole
characters (`util/utf8`) before drawing — at both ends, because it shows the tail.

### Turn model

The agent thread becomes long-lived: it blocks waiting for prompts instead of being
spawned per turn, so **one chat history really does span the process**. That needs a
main → agent channel, which is the mirror of the existing request slot and lives in
`Session` beside it.

- Typing during a turn is allowed; sending is not. One turn at a time, no queue.
- Retry exhaustion is reported as an error line in the transcript. There is no in-UI retry
  prompt: the next prompt starts a fresh connection anyway, which is the same recovery
  with none of the machinery. The terminal question stays, but is now headless-only.
- `--prompt` still works, as an opening message run at startup.

### Deliberately not in this phase

Per-turn cancellation (`Esc` stopping a generation) is **its own phase**, because doing it
properly reopens the threading model: either a message-queue interface between the two
threads, or collapsing to a single thread that polls curl. Quitting mid-turn already works
through the latching `CancelToken`, so nothing regresses meanwhile.

Also out: context-window guards (the assumption is that a modern context dwarfs this
tool's use), session persistence (wanted eventually, as a `session.json` next to the
shader), undo (the premise is that the model itself should revert when asked), and the
read-only source view.

## 8. Known hazards

- **GPU hang.** An AI-authored `for(;;)` or a pathologically heavy loop will hang the GPU
  — TDR on Windows, a wedged compositor on Linux. Accepted risk for now. When it becomes
  a problem, the first move is a `GL_KHR_robustness` context plus reset detection so the
  app can recover instead of rendering garbage forever.

## 9. Testing

`scripts/test.sh` (see `README.md`). Two layers, deliberately:

- **Unit** tests link the libraries directly and touch neither GL nor a socket. The agent
  loop is tested through a scripted `HttpTransport`, which is what that interface exists
  for: tool dispatch, the synthetic compile nudge, retry classification, the resume, the
  iteration stop and cancellation are all exercised with no I/O at all.
- **Integration** tests drive the real binaries against a mock endpoint on an ephemeral
  local port. No test reaches the network.

Two deliberate choices worth knowing:

- **No golden images.** Byte-exact comparison is hostage to the driver and its version.
  The image assertions instead use flat-colour shaders and check exact pixels, plus one
  asymmetric shader that pins vertical orientation — driver-independent, and they fail for
  a real reason rather than because Mesa changed a rounding mode.
- **Cancellation tests signal with SIGTERM, not SIGINT.** A shell hands background
  children an inherited `SIG_IGN` for SIGINT, so a SIGINT-based test would pass without
  proving anything.

The suite was mutation-checked when written: breaking the screenshot downscale, deleting
`strip_images()`, and removing the ambiguous-edit guard each failed exactly the tests that
name that behaviour, and nothing else.

## 10. Deferred — do not decide unilaterally

- Phase 3 (overlay/chat UI): toolkit choice, toggle key, input capture, whether the
  source is shown read-only, queuing input while the agent works. All open. Note that
  phase 1 provisionally took Escape as "quit"; phase 3 will probably want it for the
  overlay, so that binding is up for grabs (Ctrl-Q also quits).
- Recorded HTTP fixtures against a real provider. The suite uses hand-written scripts
  (a fake transport for unit tests, a mock server for integration), which is enough to
  pin behaviour but does not catch a provider changing its wire format.
- Context growth, cancellation, retry limits, rate limiting.
- Multipass / framebuffer feedback, external textures, audio FFT. Build the simplest
  single-pass thing now and refactor when these land; do not pre-generalize beyond
  keeping uniform binding in a small table.
- Windows support.
