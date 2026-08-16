# slopomatic

Shader live-vibe-coding environment. Bonzomatic for sloperators: the GLSL editor is
disabled, only the AI prompt is enabled.

Two binaries:

- `slopomatic` — windowed (SDL3), vsync, the thing you actually use.
- `headslop` — display-server-less (surfaceless EGL), renders one frame to a PNG. Runs on
  a CI box with no X11 and no Wayland. Linux only.

See `AGENTS.md` for the roadmap and `DESIGN.md` for the resolved architecture.

## Status

Phases one to three are done: rendering, both context backends, the shader store, the
agent, and the interactive chat overlay. `slopomatic` is now a live tool — type at it and
the shader changes.

Not done: stopping a turn once it is running. Quitting mid-turn works, but `Esc` cannot
yet mean "abandon this generation"; that is its own phase, because doing it properly
reopens the threading model.

## Using the agent

```sh
export SLOPOMATIC_API_URL=https://api.example.com/v1   # or OPENAI_BASE_URL
export SLOPOMATIC_API_KEY=sk-...                       # or OPENAI_API_KEY; may be empty
export SLOPOMATIC_MODEL=some-model                     # or OPENAI_MODEL

./build/headslop --prompt "make the tunnel red and slower" shader.glsl
./build/slopomatic --prompt "add a pulsing glow" shader.glsl   # opening message
```

`/chat/completions` is appended to the base URL. The model must support tool calling;
there is no text-protocol fallback. It gets five tools — `read`, `edit`, `move`,
`compile`, `screenshot` — and must finish by compiling. Edits reach the screen and the
file only after a compile succeeds; a failed compile leaves the running shader alone.
With `--strict` there is no `compile` step at all: every edit is checked and compiled as
part of making it, or undone. See below.

`move` takes a block of lines and puts it somewhere else. With `edit` alone, moving code
means typing it out twice — once to delete, once to re-add — and that is exactly where a
model loses or mangles it.

There is a sixth tool, `write`, which replaces the whole shader in one call, and it is
off unless you pass `--enable-write`. Given it, models use it for everything: asked to
change two lines they re-emit the entire file, and lose or "improve" parts of it that
were never in question. Called anyway, it answers with a refusal that points at `edit`.

Screenshots are sent as downscaled PNGs and assume the model has vision. Pass
`--no-vision` to withhold the tool entirely.

### Strict mode

`--strict` is the other way to run the agent, and it is the one to reach for with a model
that keeps making a mess. Nothing is applied that has not been checked. Every `edit` and
`move` is made provisionally and then has to earn its place:

- at most `--max-edit-size` lines written (default 20),
- no line longer than `--max-line-length` characters (default 120),
- and the shader compiles with the change in it.

Fail any one of them and the shader is put back exactly as it was, and the refusal — the
driver's log included, quoted against the version that was rejected — goes to the model.
Nothing half-applied is ever left behind for it to reason about.

The point is that this *removes* steps rather than adding them. A change that passes is
compiled, saved and on screen before the tool has answered, and the answer carries a
screenshot of the result. So there is no `compile` tool in this mode (calling it anyway
says as much, politely), the edit budget has nothing left to govern and `--max-edits` /
`--max-edit-lines` are ignored, and what used to be edit → compile → screenshot is one
call. `write` is refused whatever `--enable-write` says: a whole-shader rewrite is the
thing this mode exists to prevent.

The line-length rule only judges lines the change *writes*. A long line that was already
in your shader is not the model's fault, and refusing every edit that touches such a file
would be a lock rather than a limit.

```sh
./build/slopomatic --strict shader.glsl
./build/slopomatic --strict --max-edit-size 10 --max-line-length 100 shader.glsl
```

One image per accepted change adds up. `--drop-old-screenshots` keeps only the newest one
in the history and replaces the rest with a placeholder. It is off by default on purpose:
rewriting the history invalidates the endpoint's prompt cache from the changed message
onwards, and re-reading a long conversation on every request can easily cost more time
than the stale images cost tokens.

### The edit budget

Ignored under `--strict`, which compiles every change as it makes it. Otherwise editing is
bounded between compiles: `--max-edits N` (default 3) and `--max-edit-lines N`
(default 50). Reaching either does not block the edit — it compiles the shader on the
spot and hands the model the result, errors included, along with the edit that spent the
budget. Every edit result also says how much is left, so the model can compile first.

A model that edits five times before compiling has made five changes it has never seen
the effect of, and when the compile fails it cannot tell which one broke things, so it
starts rewriting. Compiling early keeps each failure next to its cause. Pass `0` to either
flag to lift that half of the limit.

The line half is several edits' worth of the per-edit cap below, on purpose: while both
were 20, two ordinary edits ended the budget and `--max-edits` was never what stopped
anything.

### The size of one edit

Separately, `--max-edit-size N` (default 20, `0` to lift it) is a hard limit on a single
`edit`: write more lines of code than that in one call and the call is **refused**, with
the shader untouched. The count is `new_string` alone, however many occurrences the edit
replaces — `replace_all` across thirty one-line matches is one line, not thirty, and
replacing forty lines with three is a three-line edit. Only what is written counts:
charging an edit for the text it deletes made tidying up impossible under any limit worth
having.

Lines that are nothing but a `//` comment (leading whitespace aside) are not counted at
all, and the `edit` description says so. What the limit rations is code the compiler will
see and the next step has to reason about; a comment is neither, and an edit that has to
choose between explaining itself and fitting the budget will drop the explanation. A
trailing `// ...` on a line of code is not free — that line is code. `/* */` is not
understood, deliberately: recognising it means tracking whether the edit began inside a
block that started outside it, and a wrong guess there silently changes what the limit
means.

This is the same disease as `write` in a smaller form: asked for one change, a model
answers with a fifty-line block, and whatever breaks in it cannot be attributed to
anything. The current limit is part of the `edit` tool's description, so the model knows
the rule before it trips over it. `write`, being a whole-shader rewrite by definition, is
not subject to it.

### Request parameters

`--params '<json>'` merges a JSON object into every request body, and
`--params-file PATH` does the same from a file. Both are repeatable and are applied in the
order they appear, so a later one wins; top-level keys are replaced whole rather than
merged into.

```sh
./build/slopomatic --params '{"temperature":0.7,"reasoning":{"effort":"high"}}' shader.glsl
./build/slopomatic --params-file ~/.config/slopomatic/params.json shader.glsl
```

Nothing is protected — `model`, `messages`, `tools` and `stream` can all be replaced,
because the endpoints this speaks to differ in ways no flag could anticipate, and you know
yours better than this tool does. Malformed JSON is refused at startup rather than on the
first request.

### Thinking budget

`--max-thinking-seconds N` (default 0, meaning no limit) drops a request in which the
model has been thinking for N seconds without saying anything, and asks again with an
instruction to stop deliberating and take the smallest useful step. Three interruptions in
one turn and it gives up rather than burning prompts forever.

Only deliberation counts: once the first word of an answer or the first tool call arrives,
the request is never interrupted, however long it then takes.

This is a client-side blunt instrument, and worth understanding before relying on it.
Through `/chat/completions` there is no way to end a generation's thinking from here — the
closing token is the server's to emit — so all a client can do is hang up and ask again.
The thinking done so far is lost (reasoning never enters the history anyway) and the
prompt is paid for twice. If your endpoint has a thinking budget of its own — llama.cpp's
`reasoning_budget`, an OpenRouter `reasoning` block, an Anthropic `thinking` budget —
`--params` is the better way to ask, because the server can actually stop mid-thought.

### When the endpoint misbehaves

Transport failures, 408, 429 and 5xx are retried every 5 s; other 4xx (a bad key, a
malformed request) fail immediately, because no amount of retrying fixes them.

A request is *never* cut short for taking long: there is no total time limit, only
`--stall-timeout SEC` (default 300), the run of complete silence after which the
connection is presumed dead. It has to be generous, because a server that is reading the
prompt — a screenshot above all — sends nothing at all until the first token. While that
silence lasts, the overlay shows how long it has been waiting, and both it and stderr get
a note every 30 s; `-v` also logs when the first byte finally arrives. `0` means wait
forever, which only makes sense when you can cancel. `--connect-timeout SEC` (default 10)
covers getting the connection up in the first place.

`--retries N` (default 5) is the number of consecutive failures tolerated *per request*,
and it resets after every success, so a long turn survives isolated hiccups. When the
budget runs out you are asked whether to keep going. Answering yes resumes the same
request with the turn's tool calls and results intact — nothing is redone. If stdin is not
a terminal (a pipe, a CI job) there is nobody to ask, so the run fails instead of hanging;
re-run the same command to start over, with the shader file holding the last version that
compiled.

`--max-iterations N` (default 256) caps how many model turns one prompt may take, counting
every round of tool calls. It exists only to stop a model that loops forever, so the
default is well above what a genuinely hard request needs; raise it if you hit it, or pass
`0` to remove the cap — interactively you can always cancel, but a batch run with no cap
can spin indefinitely.

## Build dependencies (Ubuntu 24.04)

`headslop` — this is all you need to build and run the headless binary:

```sh
sudo apt install -y libegl1-mesa-dev mesa-common-dev libegl-mesa0 libgl1-mesa-dri \
  libcurl4-openssl-dev
```

nlohmann/json is fetched by CMake if it is not installed.

`slopomatic` — SDL3 and Dear ImGui are fetched and built from source, and SDL3 needs its
own dev dependencies:

```sh
sudo apt install -y libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev \
  libxfixes-dev libxss-dev libxtst-dev libxkbcommon-dev libwayland-dev libwayland-bin \
  wayland-protocols libdecor-0-dev libudev-dev libasound2-dev libdrm-dev libgbm-dev
```

If you would rather not install `libxss-dev` / `libxtst-dev` (screensaver inhibition and
XTest), configure with `-DSDL_X11_XSCRNSAVER=OFF -DSDL_X11_XTEST=OFF` instead.

Nothing else is fetched at build time: glad and stb are vendored under `third_party/`.

## Build

```sh
cmake -S . -B build -G Ninja
cmake --build build
```

Useful options: `-DSLOP_BUILD_WINDOWED=OFF` (skip SDL3 entirely — the fast path for CI),
`-DSLOP_BUILD_HEADLESS=OFF`, `-DSLOP_BUILD_TESTS=OFF`, `-DSLOP_WERROR=OFF`,
`-DSLOP_SANITIZER=address|thread|none`. Debug is the default build type and enables the
chosen sanitizer.

## Test

```sh
scripts/test.sh                      # everything, under ASan+UBSan
scripts/test.sh -L unit              # unit tests only (fast, no binaries)
scripts/test.sh -L integration       # drive the real binaries
scripts/test.sh -R agent             # anything matching a regex
SLOP_SANITIZER=thread scripts/test.sh    # the threading paths under TSan
SLOP_WITH_WINDOWED=1 scripts/test.sh     # also build and cover slopomatic
```

Anything after the script name goes straight to `ctest`. Nothing reaches the network:
the agent tests use a fake transport in-process, and the integration tests run a mock
OpenAI-compatible endpoint on an ephemeral local port. Every test carries its own timeout,
so a hang fails the suite rather than blocking it.

- **Unit** (126 cases) — shader store, config and env precedence, base64, UTF-8 truncation,
  image downscale, the font search, the chat wire format and stream parser, tool dispatch,
  the transcript model, the `edit` diff rendering, and the whole agent turn loop against a
  scripted fake transport.
- **Integration** (23 cases, plus 3 windowed) — rendering and PNG orientation, compiler
  line numbers, the CLI exit-code matrix, and full agent turns over real SSE, including a
  tool call arriving one character at a time and a stream that dies half way through one,
  repair of a broken shader, retry and cancellation behaviour, and turns driven through
  the windowed binary.

Leak detection is on everywhere; the driver's own allocations are suppressed by module in
`tests/lsan.supp` rather than by disabling detection.

## Run

```sh
./build/slopomatic shader.glsl              # window with the chat overlay
./build/headslop  shader.glsl               # writes shader.png, 1920x1080 at fTime=1.0
./build/headslop --size 640x360 --time 3.5 shader.glsl
```

In the window, type a request and press Enter. The shader keeps animating behind the chat
while the model works.

| Key | |
| --- | --- |
| `Enter` | send |
| `Ctrl+Enter` | newline |
| `F1` | full transcript: the model's thinking, and every tool's arguments and result — an `edit` as the same diff the log shows |
| `F11` | show/hide the overlay |
| `F12` | fullscreen |
| `Esc` | quit (twice if the text box has focus) |
| `Ctrl+Q`, `Ctrl+C` | quit, always |

Shortcuts are function keys because the input box holds focus nearly all the time, so a
printable key would only ever be typed into it.

### The overlay font

By default `slopomatic` looks for a monospace system font (DejaVu Sans Mono, Noto Sans
Mono, Liberation Mono, Consolas…) and uses the first one it finds, so Cyrillic, Greek and
box drawing render out of the box. Nothing found means the font built into ImGui, which
covers ASCII only — you get a warning saying so.

```sh
./build/slopomatic --font ~/fonts/IosevkaTerm-Regular.ttf --font-size 20 shader.glsl
export SLOPOMATIC_FONT=/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf
```

`--font` beats `SLOPOMATIC_FONT`, which beats the automatic search. A font asked for by
name is not best-effort: if it will not load, `slopomatic` says so and exits, rather than
drawing with something else. `--font-size` is in points (default 16) and is multiplied by
the display scale.

Any TTF/OTF works, including collections. Glyphs are rasterised as they are needed, so
there is no range to declare and no atlas to size up front: whatever the file covers —
CJK included — renders. What the file does not cover shows as the font's own missing-glyph
box. Text input is UTF-8 throughout, so non-ASCII prompts can be typed as well as read.

The chat panel is mostly transparent (0.28) so the shader behind it stays watchable while
you read; `--overlay-alpha A` moves that anywhere in `[0, 1]`, where `0` leaves the text
floating on the render and `1` hides the shader completely. Only the background fades —
the text is always drawn at full opacity, because a half-faded transcript over a moving
shader is unreadable.

A tool call is shown while it is still being typed, in a strip of its own just above the
input: the tool's name the instant it is known, then its raw arguments as they arrive.
Writing out a long `edit` is the longest silence in a turn, and this is what fills it.

That strip is not the log. What is being typed can still be thrown away — a retried
request, an interrupted one — so it only reaches the transcript once the call is actually
being made. Nothing that did not happen is ever written above the line.

stderr always carries the complete transcript — thinking included, nothing truncated —
whatever the overlay is currently showing. Redirect it if you don't want the noise.

### Reading the log

stderr is coloured when it is a terminal: the `[inf]`/`[wrn]`/`[err]` gutter carries the
level, the model's thinking is dimmed, tool names are cyan, and a tool result is green for
`ok` and red for a failure — including whatever the GLSL compiler said, which is the part
you actually came to read. The model's answer keeps the terminal's own colour: it is the
one thing here that is not commentary.

Tool calls are echoed as they stream in, raw: the `-> name` header appears as soon as the
model names the tool, and the arguments follow character by character, escapes and all.
They are not JSON until the call ends — a fragment is whatever the server felt like
sending — so there is nothing to prettify yet, and waiting for a whole call would mean
watching nothing during the part that takes the longest.

A log cannot go back and rewrite itself, so an abandoned response says so on a line of its
own rather than leaving arguments that never turned into a result.

Once the call is complete it is printed a second time, in the form worth reading. For
everything but `edit` that would be the same text twice, so nothing is repeated; an `edit`
becomes a diff rather than JSON arguments — `old_string` in red with a `-`, `new_string`
in green with a `+`, one marker per line:

```
[inf] -> edit {"old_string": "vec3 col = vec3(1.0);", "new_string": "vec3 col = vec3(0.4, ...
[inf] -> edit
      - vec3 col = vec3(1.0);
      + vec3 col = vec3(0.4, 0.1, 0.8);
```

There is no matching or hunking: both sides are printed in full, because that is exactly
what the model asked to happen. Arguments that are not a recognisable edit (bad JSON, a
missing field) still print raw — an unparseable call is worth seeing, not hiding.

Colour follows the usual conventions and is decided once at startup: off when stderr is
not a tty, when `TERM=dumb`, or when `NO_COLOR` is set; forced on by `FORCE_COLOR` or
`CLICOLOR_FORCE`, which is how a redirected log keeps its colours (`2> >(less -R)`). With
colour off, not a single escape byte is written, so a redirected log is the same plain
text it always was.

One turn runs at a time: you can keep typing while the model works, but sending waits
until it finishes. Quitting during a turn aborts the request in flight rather than waiting
for the model; `headslop` exits 130 and writes no image.

Mesa's software rasteriser is picked automatically when there is no GPU; force it with
`LIBGL_ALWAYS_SOFTWARE=1`.

## The shader file

There is no shader shipped with the repository: the default tunnel is built into the
binary. Run `slopomatic` anywhere and it starts from that, writing nothing — the file
appears only once an edit has compiled, at the path you asked for. Point it at an existing
file and that file is used instead.

## Shader contract

The shader is complete and self-contained — nothing is injected, so line numbers in
compiler errors are the real ones. Every shader needs:

```glsl
#version 330 core

uniform float fTime;        // seconds since start, wraps at ~1073.7
uniform vec2 v2Resolution;  // framebuffer size in pixels

layout(location = 0) out vec4 v4FragColor;
```

The vertex shader is internal and fixed: one triangle covering the screen, generated from
`gl_VertexID` with no vertex buffer.
