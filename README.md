> [!WARNING]  
> This is a shitpost.

# slopomatic

Shader live-vibe-coding environment. Bonzomatic for sloperators: the GLSL editor is
disabled, only the AI prompt is enabled.

Tested on Linux with llama.cpp engine.

## Building

Depends on a bunch of regular desktop dev dependencies plus libcurl. E.g. for Ubuntu:
```sh
sudo apt install -y libegl1-mesa-dev mesa-common-dev libegl-mesa0 libgl1-mesa-dri \
  libcurl4-openssl-dev libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev \
  libxfixes-dev libxss-dev libxtst-dev libxkbcommon-dev libwayland-dev libwayland-bin \
  wayland-protocols libdecor-0-dev libudev-dev libasound2-dev libdrm-dev libgbm-dev
```

Also uses SDL3, nlohmann/json, and Dear ImGui. These are fetched by CMake at build time if they're it not installed.

To build it, run:
```sh
cmake -Bbuild -GNinja
cmake --build build
```

## Running
1. Start your favorite inference engine with your favorite model *with vision*. Models beginning from something as small and old as Qwen3.8-27B (Aug 2026) are pretty good at it.

2. Set up inference URL and model name, and start the app
```sh
export SLOPOMATIC_API_URL=https://localhost:9931/v1    # or OPENAI_BASE_URL
export SLOPOMATIC_MODEL=some-model                     # or OPENAI_MODEL

./build/slopomatic
```

3. Ask it to make something, and see it go.

You can interrupt ongoing task by pressing `<Esc>`. When it is done, or interrupted, you can give it more instructions.

Second `<Esc>` closes the app.

Resulting shader is written into `shader.glsl` file by-default. Context window is volatile and is not stored anywhere.

Run `slopomatic --help` to see extra tuning options.

### Request parameters

Almost all models require pretty specific sampling parameters to behave properly, and this is often omitted in online tutorials. Either specify proper sampling params at your inference engine level,
or use  `--params '<json>'` like this:
```sh
./build/slopomatic --params '{"temperature":0.7,"reasoning":{"effort":"high"}}'
```

## How it works

The entire program has been 100% vibe-coded in Claude Code with default Opus 5 model (no local models available to me at the time in early 2026-08, were good enough to one-shot something like this). I have not looked at the code at all, and have no idea what is going on there.

On an architectural level, it behaves the same was as any other AI coding tool. It has:
- builtin system prompt that instructs it to behave as a GLSL shader live coder performer
- `read`, `edit` tools to edit the shader
- `compile` tool to commit edits to current program and check for compilation errors
- `screenshot` tool to "see" what the user is currently seeing
- A loop that drives it from user prompt through tool calls and results

There are some guardrails to steer it from one-shotting the entire shader in a single edit, and make it build the shader iteratively to be closer to what you might see during a real corporeal shader livecodind performance/competition.

Otherwise it's pretty minimalistic, there's only one long context, no clever context management or compaction or anything like that.

## Examples
- Qwen3.6-35B-A3B (Apr 2026) running on a "gaming" laptop from 2021 with 8G of VRAM can barely make it: <img width="1280" alt="image" src="https://github.com/user-attachments/assets/65c81c6d-2344-48d6-b06e-b24d4a1cbc46" />
- Qwen3.8-27B (Aug 2026) when asked to draw literally just "утро в сосновом лесу" ("morning in a pine forest"), after a few minutes: <img width="1280" alt="image" src="https://github.com/user-attachments/assets/384c00f7-9218-40f6-8014-0a4c6ad62d34" />
- See it in action with Qwen4-35B-A3B here: [2026-12-04 livestream; RU](https://www.youtube.com/live/apfJdD_nHbY?t=8633)

## Further work

There are so many ways to tune and impove it, but it is also completely meaningless, so no further work is planned.

## Apologies

I am so sorry.
