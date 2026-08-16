#!/usr/bin/env python3
"""Integration tests: drive the real binaries against a local mock endpoint.

Usage:  run.py <scenario> <path-to-binary>

No network and no external API: the mock binds 127.0.0.1 on an ephemeral port.
Every scenario is self-bounded -- a hung binary must fail the test, not wedge
the run. Exit 0 pass, 1 fail, 77 skip (ctest SKIP_RETURN_CODE).
"""
import json
import os
import signal
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

SKIP = 77
MINIMAL = """#version 330 core
uniform float fTime;
uniform vec2 v2Resolution;
layout(location = 0) out vec4 v4FragColor;
void main() { v4FragColor = vec4(%s, 1.0); }
"""


class Failure(Exception):
    pass


def check(condition, message):
    if not condition:
        raise Failure(message)


# --------------------------------------------------------------- PNG decoding

def read_png(path):
    """Returns (width, height, rows) with rows as RGB byte strings."""
    data = open(path, "rb").read()
    check(data[:8] == b"\x89PNG\r\n\x1a\n", f"{path} is not a PNG")
    pos, idat, width, height = 8, b"", 0, 0
    while pos < len(data):
        length = struct.unpack(">I", data[pos:pos + 4])[0]
        kind = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            width, height, depth, colour = (*struct.unpack(">II", body[:8]), body[8], body[9])
            check(depth == 8 and colour == 2, "expected 8-bit RGB")
        elif kind == b"IDAT":
            idat += body
        pos += 12 + length

    raw = zlib.decompress(idat)
    stride, rows, previous, at = width * 3, [], bytearray(width * 3), 0
    for _ in range(height):
        filt = raw[at]
        line = bytearray(raw[at + 1:at + 1 + stride])
        at += 1 + stride
        for x in range(stride):
            a = line[x - 3] if x >= 3 else 0
            b = previous[x]
            c = previous[x - 3] if x >= 3 else 0
            if filt == 1:
                line[x] = (line[x] + a) & 255
            elif filt == 2:
                line[x] = (line[x] + b) & 255
            elif filt == 3:
                line[x] = (line[x] + (a + b) // 2) & 255
            elif filt == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pred = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[x] = (line[x] + pred) & 255
        rows.append(bytes(line))
        previous = line
    return width, height, rows


# ------------------------------------------------------------------ mock API

class MockAPI:
    """OpenAI-compatible /chat/completions speaking SSE, driven by a script.

    `script` is a callable taking the request index and returning either a list
    of SSE payload dicts, or ("status", code, body) to fail.
    """

    def __init__(self, script):
        self.script = script
        self.seen = []
        outer = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_POST(self):
                body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                index = len(outer.seen)
                images, roles = [], []
                for message in body.get("messages", []):
                    roles.append(message.get("role"))
                    content = message.get("content")
                    if isinstance(content, list):
                        for part in content:
                            if part.get("type") == "image_url":
                                images.append(part["image_url"]["url"][:24])
                outer.seen.append({
                    "path": self.path,
                    "auth": self.headers.get("Authorization"),
                    "stream": body.get("stream"),
                    "model": body.get("model"),
                    "tools": [t["function"]["name"] for t in body.get("tools", [])],
                    "roles": roles,
                    "images": images,
                    # Long enough to hold a tool result plus whatever the edit
                    # budget appended to it, which is what several cases check.
                    "last": str(body["messages"][-1].get("content"))[:600],
                    "body": body,  # for whatever a case wants that is not above
                })

                plan = outer.script(index)
                if isinstance(plan, tuple) and plan[0] == "truncated":
                    # A response that promises more body than it sends and then
                    # hangs up. curl calls that a transport failure, which is
                    # what a connection dying mid-tool-call looks like here.
                    body = b"".join(sse(chunk) for chunk in plan[1])
                    self.send_response(200)
                    self.send_header("Content-Type", "text/event-stream")
                    self.send_header("Content-Length", str(len(body) + 100000))
                    self.end_headers()
                    self.wfile.write(body)
                    self.wfile.flush()
                    self.close_connection = True
                    return
                if isinstance(plan, tuple):
                    _, code, text = plan
                    payload = text.encode()
                    self.send_response(code)
                    self.send_header("Content-Length", str(len(payload)))
                    self.end_headers()
                    self.wfile.write(payload)
                    return

                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.end_headers()
                try:
                    for chunk in plan:
                        if chunk == "SLOW":
                            while True:
                                self.wfile.write(sse(delta({"content": "tick "})))
                                self.wfile.flush()
                                time.sleep(0.2)
                        self.wfile.write(sse(chunk))
                        self.wfile.flush()
                    self.wfile.write(b"data: [DONE]\n\n")
                    self.wfile.flush()
                except (BrokenPipeError, ConnectionResetError):
                    pass

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port = self.server.server_address[1]
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *args):
        self.server.shutdown()
        self.server.server_close()

    @property
    def url(self):
        return f"http://127.0.0.1:{self.port}/v1"


def sse(obj):
    return f"data: {json.dumps(obj)}\n\n".encode()


def delta(body, finish=None):
    return {"choices": [{"index": 0, "delta": body, "finish_reason": finish}]}


def say(text, finish="stop"):
    return delta({"role": "assistant", "content": text}, finish)


def call(name, args, call_id="c1"):
    return delta({"tool_calls": [{"index": 0, "id": call_id, "type": "function",
                                  "function": {"name": name, "arguments": args}}]}, "tool_calls")


# --------------------------------------------------------------- run helpers

BINARY = None
WORK = None


def shader(colour="0.0, 0.0, 0.0", name="s.glsl", body=None):
    path = os.path.join(WORK, name)
    with open(path, "w") as handle:
        handle.write(body if body is not None else MINIMAL % colour)
    return path


def run(args, env=None, timeout=90, stdin=subprocess.DEVNULL):
    environment = dict(os.environ)
    environment.setdefault("SLOPOMATIC_MODEL", "mock-model")
    if env:
        environment.update(env)
    try:
        done = subprocess.run([BINARY] + args, env=environment, stdin=stdin,
                              capture_output=True, text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        raise Failure(f"timed out after {timeout}s: {' '.join(args)}")
    return done


def png_for(path):
    return os.path.splitext(path)[0] + ".png"


# ------------------------------------------------------------------ scenarios

SCENARIOS = {}


def scenario(fn):
    SCENARIOS[fn.__name__] = fn
    return fn


@scenario
def render_basic():
    path = shader("0.2, 0.4, 0.6")
    done = run(["--size", "160x90", path])
    check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-400:]}")
    width, height, _ = read_png(png_for(path))
    check((width, height) == (160, 90), f"expected 160x90, got {width}x{height}")


@scenario
def orientation():
    # gl_FragCoord.y grows upward, so the TOP row of the PNG must be white.
    body = """#version 330 core
uniform float fTime;
uniform vec2 v2Resolution;
layout(location = 0) out vec4 v4FragColor;
void main() {
    float top = step(0.5, gl_FragCoord.y / v2Resolution.y);
    v4FragColor = vec4(top, top, top, 1.0);
}
"""
    path = shader(body=body, name="flip.glsl")
    check(run(["--size", "32x32", path]).returncode == 0, "render failed")
    _, _, rows = read_png(png_for(path))
    check(rows[0][0] > 200, "top row is not white: the PNG is upside down")
    check(rows[-1][0] < 50, "bottom row is not black: the PNG is upside down")


@scenario
def flat_colour():
    # Flat colours are exact on any rasteriser, unlike a golden image.
    path = shader("1.0, 0.0, 0.0")
    check(run(["--size", "16x16", path]).returncode == 0, "render failed")
    _, _, rows = read_png(png_for(path))
    for row in rows:
        for x in range(0, len(row), 3):
            check(row[x:x + 3] == b"\xff\x00\x00", f"expected pure red, got {row[x:x+3]!r}")


@scenario
def compile_error_lines():
    body = ("#version 330 core\n"
            "uniform float fTime;\n"
            "layout(location = 0) out vec4 v4FragColor;\n"
            "void main() {\n"
            "    v4FragColor = vec4(bogus_symbol, 0.0, 0.0, 1.0);\n"
            "}\n")
    path = shader(body=body, name="err.glsl")
    done = run(["--size", "16x16", path])
    check(done.returncode == 1, f"expected exit 1, got {done.returncode}")
    # No preamble is injected, so the driver's line number is the file's.
    check("0:5(" in done.stderr, f"error not reported on line 5:\n{done.stderr[-400:]}")
    check(not os.path.exists(png_for(path)), "wrote an image for a broken shader")


@scenario
def time_behaviour():
    body = """#version 330 core
uniform float fTime;
uniform vec2 v2Resolution;
layout(location = 0) out vec4 v4FragColor;
void main() { v4FragColor = vec4(fract(fTime), 0.0, 0.0, 1.0); }
"""
    path = shader(body=body, name="t.glsl")

    def frame(t):
        check(run(["--size", "16x16", "--time", t, path]).returncode == 0, "render failed")
        return open(png_for(path), "rb").read()

    first, again, later = frame("0.25"), frame("0.25"), frame("0.75")
    check(first == again, "--time is not deterministic")
    check(first != later, "--time does not change the frame")


@scenario
def cli_matrix():
    path = shader()
    cases = [
        (["--help"], 0, "usage:"),
        (["--bogus"], 2, "unknown option"),
        (["--size", "nonsense", path], 2, "bad --size"),
        (["--retries", "-3", path], 2, "bad --retries"),
        (["--max-iterations", "-1", path], 2, "bad --max-iterations"),
        (["--size"], 2, "needs a value"),
        ([path, path], 2, "unexpected extra argument"),
    ]
    for args, expected, needle in cases:
        done = run(args)
        output = done.stdout + done.stderr
        check(done.returncode == expected,
              f"{args}: expected exit {expected}, got {done.returncode}")
        check(needle in output, f"{args}: missing {needle!r} in output")


@scenario
def missing_file_uses_builtin():
    """A missing shader is a fresh start, not an error -- and nothing is written
    to disk until an edit has compiled."""
    path = os.path.join(WORK, "absent.glsl")
    done = run(["--size", "64x36", path])
    check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-300:]}")
    check("built-in" in done.stderr, "did not say it was falling back")
    check(not os.path.exists(path), "created the shader file without any edit")
    width, height, rows = read_png(png_for(path))
    check((width, height) == (64, 36), f"expected 64x36, got {width}x{height}")
    check(any(row != rows[0] for row in rows), "the built-in shader rendered a flat image")


@scenario
def builtin_saved_after_first_edit():
    """The built-in shader reaches disk on the first compiled edit, at the path
    that was asked for."""
    path = os.path.join(WORK, "fresh.glsl")
    replacement = MINIMAL % "0.0, 1.0, 1.0"

    def script(n):
        return [call("write", json.dumps({"content": replacement}))] if n == 0 else \
               ([call("compile", "{}")] if n == 1 else [say("Started you off.")])

    with MockAPI(script) as api:
        done = run(["--size", "32x32", "--enable-write", "--prompt", "make it cyan", path],
                   env={"SLOPOMATIC_API_URL": api.url})
        check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-400:]}")
    check(os.path.exists(path), "the edit was never written to disk")
    check("0.0, 1.0, 1.0" in open(path).read(), "wrong contents written")


@scenario
def broken_no_prompt():
    path = shader(body="#version 330 core\nvoid main() { nonsense }\n", name="b.glsl")
    done = run(["--size", "16x16", path])
    check(done.returncode == 1, f"expected exit 1, got {done.returncode}")
    check(not os.path.exists(png_for(path)), "wrote an image for a broken shader")


@scenario
def agent_turn():
    path = shader("0.0, 0.0, 1.0", name="agent.glsl")
    original = open(path).read()

    def script(n):
        return {
            0: [say("Looking. ", None), call("read", "{}")],
            # Arguments split across chunks, as a real stream does.
            1: [delta({"tool_calls": [{"index": 0, "id": "e1", "type": "function",
                                       "function": {"name": "edit", "arguments": ""}}]}),
                delta({"tool_calls": [{"index": 0, "function": {"arguments":
                       '{"old_string":"0.0, 0.0, 1.0","new_'}}]}),
                delta({"tool_calls": [{"index": 0, "function": {"arguments":
                       'string":"1.0, 1.0, 0.0"}'}}]}),
                delta({}, "tool_calls")],
            2: [say("Done!")],            # stops without compiling -> nudge
            3: [call("compile", "{}")],
            4: [call("screenshot", "{}")],
        }.get(n, [say("Now it is yellow.")])

    with MockAPI(script) as api:
        done = run(["--size", "64x36", "--prompt", "make it yellow", path],
                   env={"SLOPOMATIC_API_URL": api.url, "SLOPOMATIC_API_KEY": "secret"})
        check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-600:]}")

        first = api.seen[0]
        check(first["path"].endswith("/chat/completions"), f"bad path {first['path']}")
        check(first["auth"] == "Bearer secret", "auth header not sent")
        check(first["stream"] is True, "stream flag not set")
        check(first["tools"] == ["read", "edit", "move", "compile", "screenshot"],
              f"unexpected tools {first['tools']}")
        check(any("not compiled it" in s["last"] for s in api.seen),
              "no synthetic compile nudge after the model stopped dirty")
        check(any(s["images"] for s in api.seen), "screenshot never reached the model")
        check(any(i.startswith("data:image/png;base64") for s in api.seen for i in s["images"]),
              "screenshot was not a PNG data URL")

    check(open(path).read() != original, "edit was not saved to disk")
    check("1.0, 1.0, 0.0" in open(path).read(), "edit did not apply")
    check("Now it is yellow." in done.stderr, "assistant text never reached the sink")
    _, _, rows = read_png(png_for(path))
    check(rows[0][:3] == b"\xff\xff\x00", f"expected yellow, got {rows[0][:3]!r}")


@scenario
def agent_request_params():
    """--params reaches the wire on every request, and a malformed one stops the
    program before it sends anything at all."""
    path = shader(name="params.glsl")

    with MockAPI(lambda n: [say("ok")]) as api:
        done = run(["--size", "16x16",
                    "--params", '{"temperature":0.25,"reasoning":{"effort":"low"}}',
                    "--params", '{"top_p":0.9}',
                    "--prompt", "hi", path],
                   env={"SLOPOMATIC_API_URL": api.url})
        check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-300:]}")
        body = api.seen[0]["body"]
        check(body.get("temperature") == 0.25, f"temperature not sent: {body.get('temperature')}")
        check(body.get("reasoning") == {"effort": "low"}, f"reasoning not sent: {body!r}")
        check(body.get("top_p") == 0.9, "the second --params was dropped")
        check(body.get("model") == "mock-model", "the merge clobbered the model")

    with MockAPI(lambda n: [say("ok")]) as api:
        done = run(["--size", "16x16", "--params", "{nope", "--prompt", "hi", path],
                   env={"SLOPOMATIC_API_URL": api.url})
        check(done.returncode != 0, "malformed parameters were accepted")
        check("valid JSON" in done.stderr, f"unhelpful complaint: {done.stderr[-300:]}")
        check(not api.seen, "sent a request despite the bad parameters")


@scenario
def agent_move_block():
    """Reordering the shader goes through `move`, and what lands on disk is the
    rearranged file rather than something retyped."""
    body = ("#version 330 core\n"
            "uniform float fTime;\n"
            "uniform vec2 v2Resolution;\n"
            "layout(location = 0) out vec4 v4FragColor;\n"
            "vec3 tint() { return vec3(1.0, 0.0, 0.0); }\n"
            "void main() { v4FragColor = vec4(tint(), 1.0); }\n")
    path = shader(body=body, name="move.glsl")

    def script(n):
        # Put the helper straight after the #version line: pointless as GLSL,
        # unambiguous on disk.
        return {
            0: [call("move", json.dumps({"first": 5, "last": 5, "before": 2}))],
            1: [call("compile", "{}")],
        }.get(n, [say("Moved it.")])

    with MockAPI(script) as api:
        done = run(["--size", "16x16", "--prompt", "move the helper up", path],
                   env={"SLOPOMATIC_API_URL": api.url})
        check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-400:]}")
        check(any("moved 1 line(s)" in s["last"] for s in api.seen),
              "the move result never reached the model")

    lines = open(path).read().splitlines()
    check(lines[1] == "vec3 tint() { return vec3(1.0, 0.0, 0.0); }",
          f"the helper is not where it was moved to: {lines[:3]}")
    check(len(lines) == 6, f"lines were lost or gained: {len(lines)}")


@scenario
def agent_edit_budget():
    """Editing past the budget compiles the shader without being asked, and the
    result -- driver output and all -- comes back with the edit that spent it."""
    path = shader("0.0, 0.0, 1.0", name="budget.glsl")

    def script(n):
        return {
            0: [call("edit", json.dumps({"old_string": "0.0, 0.0, 1.0",
                                         "new_string": "0.0, 1.0, 0.0"}))],
            # The second edit is one too many, so the compile happens here.
            1: [call("edit", json.dumps({"old_string": "0.0, 1.0, 0.0",
                                         "new_string": "1.0, 0.0, 0.0"}))],
        }.get(n, [say("Made it red.")])

    with MockAPI(script) as api:
        done = run(["--size", "16x16", "--max-edits", "2", "--prompt", "make it red", path],
                   env={"SLOPOMATIC_API_URL": api.url})
        check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-400:]}")
        check(any("compiled for you" in s["last"] for s in api.seen),
              "the forced compile never reached the model")
        check(any("more edit(s)" in s["last"] for s in api.seen),
              "the remaining budget was never reported")

    # Saving is what compiling does, so the file proves it ran unasked.
    check("1.0, 0.0, 0.0" in open(path).read(), "the forced compile did not save the shader")


@scenario
def agent_write_refused():
    """Without --enable-write the tool is not offered, and calling it anyway is
    answered with a refusal the model can act on rather than a silent success."""
    path = shader("0.0, 0.0, 1.0", name="nowrite.glsl")
    replacement = MINIMAL % "1.0, 0.0, 0.0"

    def script(n):
        return {
            0: [call("write", json.dumps({"content": replacement}))],
            1: [call("edit", json.dumps({"old_string": "0.0, 0.0, 1.0",
                                         "new_string": "1.0, 0.0, 0.0"}))],
            2: [call("compile", "{}")],
        }.get(n, [say("Edited it instead.")])

    with MockAPI(script) as api:
        done = run(["--size", "16x16", "--prompt", "make it red", path],
                   env={"SLOPOMATIC_API_URL": api.url})
        check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-400:]}")
        check("write" not in api.seen[0]["tools"], f"write was offered: {api.seen[0]['tools']}")
        check(any("not available" in s["last"] for s in api.seen),
              "the refusal never reached the model")

    check("1.0, 0.0, 0.0" in open(path).read(), "the edit that followed did not land")


@scenario
def agent_edit_size_refused():
    """An edit bigger than --max-edit-size is refused outright: the shader keeps
    its old contents, the model is told the size it may have, and the limit was
    in the tool description before it ever tried."""
    path = shader("0.0, 0.0, 1.0", name="bigedit.glsl")
    # Four lines of code against a limit of three. All four have to be code:
    # whole-line comments are not counted.
    too_much = ("vec3 c = vec3(1.0, 0.0, 0.0);\n"
                "c.r += 0.0;\nc.g += 0.0;\nc.b += 0.0")

    def script(n):
        return {
            0: [call("edit", json.dumps({"old_string": "0.0, 0.0, 1.0",
                                         "new_string": too_much}))],
            1: [call("edit", json.dumps({"old_string": "0.0, 0.0, 1.0",
                                         "new_string": "1.0, 0.0, 0.0"}))],
            2: [call("compile", "{}")],
        }.get(n, [say("Smaller step instead.")])

    with MockAPI(script) as api:
        done = run(["--size", "16x16", "--max-edit-size", "3", "--prompt", "make it red", path],
                   env={"SLOPOMATIC_API_URL": api.url})
        check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-400:]}")

        edit = next(t["function"] for t in api.seen[0]["body"]["tools"]
                    if t["function"]["name"] == "edit")
        check("at most 3 lines" in edit["description"],
              f"the limit was not advertised: {edit['description']}")
        check(any("the limit is 3" in s["last"] for s in api.seen),
              "the refusal never reached the model")

    saved = open(path).read()
    check("1.0, 0.0, 0.0" in saved, "the smaller edit that followed did not land")
    check("c.b += 0.0" not in saved, "the oversized edit was applied anyway")


@scenario
def agent_strict_edit():
    """--strict makes one edit the whole cycle: it is compiled, saved, on screen
    and photographed before the tool answers, and there is no compile tool."""
    path = shader("0.0, 0.0, 1.0", name="strict.glsl")

    def script(n):
        return {
            0: [call("edit", json.dumps({"old_string": "0.0, 0.0, 1.0",
                                         "new_string": "1.0, 0.0, 0.0"}))],
        }.get(n, [say("Red now.")])

    with MockAPI(script) as api:
        done = run(["--size", "16x16", "--strict", "--prompt", "make it red", path],
                   env={"SLOPOMATIC_API_URL": api.url})
        check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-400:]}")
        check(api.seen[0]["tools"] == ["read", "edit", "move", "screenshot"],
              f"compile should be gone in strict mode, got {api.seen[0]['tools']}")

        edit = next(t["function"] for t in api.seen[0]["body"]["tools"]
                    if t["function"]["name"] == "edit")
        for promised in ("at most 20 lines", "120 characters", "compiles with the change"):
            check(promised in edit["description"],
                  f"the rule was not advertised ({promised}): {edit['description']}")

        # Two requests only: the edit did its own compiling, so nothing had to
        # nudge the model into one.
        check(len(api.seen) == 2, f"expected 2 requests, got {len(api.seen)}")
        # `last` is the message the image rides on, so the edit's own result is
        # the tool message before it.
        replies = [str(m.get("content")) for m in api.seen[1]["body"]["messages"]
                   if m.get("role") == "tool"]
        check(any("live on screen" in reply for reply in replies),
              f"the edit did not report itself live: {replies}")
        check(api.seen[1]["images"], "no screenshot came back with the accepted edit")

    check("1.0, 0.0, 0.0" in open(path).read(), "the edit was never saved")
    _, _, rows = read_png(png_for(path))
    check(rows[0][:3] == b"\xff\x00\x00", f"expected red, got {rows[0][:3]!r}")


@scenario
def agent_strict_refuses():
    """A strict edit that would not compile is undone: the shader keeps what it
    had, the model is handed the driver's complaint, and the retry lands."""
    path = shader("0.0, 0.0, 1.0", name="strictbad.glsl")

    def script(n):
        return {
            0: [call("edit", json.dumps({"old_string": "0.0, 0.0, 1.0",
                                         "new_string": "no_such_symbol, 0.0, 0.0"}))],
            1: [call("edit", json.dumps({"old_string": "0.0, 0.0, 1.0",
                                         "new_string": "0.0, 1.0, 0.0"}))],
        }.get(n, [say("Green instead.")])

    with MockAPI(script) as api:
        done = run(["--size", "16x16", "--strict", "--prompt", "make it red", path],
                   env={"SLOPOMATIC_API_URL": api.url})
        check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-400:]}")

        refusal = api.seen[1]["last"]
        check("REFUSED" in refusal, f"the refusal never reached the model: {refusal}")
        check("no_such_symbol" in refusal, f"the driver's log was not passed on: {refusal}")
        check(not api.seen[1]["images"], "a refused edit should have nothing to show")

    saved = open(path).read()
    check("no_such_symbol" not in saved, "the rejected edit was saved anyway")
    check("0.0, 1.0, 0.0" in saved, "the edit that followed did not land")
    _, _, rows = read_png(png_for(path))
    check(rows[0][:3] == b"\x00\xff\x00", f"expected green, got {rows[0][:3]!r}")


@scenario
def agent_strict_line_length():
    """A line longer than --max-line-length is refused before the compiler is
    ever asked, and the shader is left exactly as it was."""
    path = shader("0.0, 0.0, 1.0", name="strictlong.glsl")
    long_line = "1.0, 0.0, 0.0 /* " + "x" * 60 + " */"

    def script(n):
        return {
            0: [call("edit", json.dumps({"old_string": "0.0, 0.0, 1.0",
                                         "new_string": long_line}))],
            1: [call("edit", json.dumps({"old_string": "0.0, 0.0, 1.0",
                                         "new_string": "1.0, 0.0, 0.0"}))],
        }.get(n, [say("Shorter."), ])

    with MockAPI(script) as api:
        done = run(["--size", "16x16", "--strict", "--max-line-length", "60",
                    "--prompt", "make it red", path],
                   env={"SLOPOMATIC_API_URL": api.url})
        check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-400:]}")
        refusal = api.seen[1]["last"]
        check("60-character limit" in refusal, f"the limit was not named: {refusal}")

    saved = open(path).read()
    check("xxx" not in saved, "the over-long line was applied anyway")
    check("1.0, 0.0, 0.0" in saved, "the edit that followed did not land")


@scenario
def agent_no_vision():
    path = shader(name="nv.glsl")
    with MockAPI(lambda n: [say("ok")]) as api:
        done = run(["--size", "16x16", "--no-vision", "--prompt", "hi", path],
                   env={"SLOPOMATIC_API_URL": api.url})
        check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-300:]}")
        check(api.seen[0]["tools"] == ["read", "edit", "move", "compile"],
              f"screenshot should be withheld, got {api.seen[0]['tools']}")


@scenario
def agent_repairs_shader():
    # Broken at startup: fatal without a prompt, fixable with one.
    body = "#version 330 core\nvoid main() { nonsense }\n"
    path = shader(body=body, name="fix.glsl")
    good = MINIMAL % "0.0, 1.0, 0.0"

    def script(n):
        return [call("write", json.dumps({"content": good}))] if n == 0 else \
               ([call("compile", "{}")] if n == 1 else [say("Fixed.")])

    with MockAPI(script) as api:
        done = run(["--size", "16x16", "--enable-write", "--prompt", "fix it", path],
                   env={"SLOPOMATIC_API_URL": api.url})
        check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-600:]}")
        check("does not compile" in done.stderr, "did not report the broken startup shader")
    _, _, rows = read_png(png_for(path))
    check(rows[0][:3] == b"\x00\xff\x00", f"expected green, got {rows[0][:3]!r}")


@scenario
def agent_http_400():
    path = shader(name="e400.glsl")
    with MockAPI(lambda n: ("status", 400, '{"error":{"message":"nope"}}')) as api:
        start = time.time()
        done = run(["--size", "16x16", "--prompt", "hi", path],
                   env={"SLOPOMATIC_API_URL": api.url})
        elapsed = time.time() - start
        check(done.returncode == 1, f"expected exit 1, got {done.returncode}")
        check(elapsed < 15, f"a 4xx must fail fast, took {elapsed:.1f}s")
        check(len(api.seen) == 1, f"a 4xx must not be retried, saw {len(api.seen)} requests")
    check(not os.path.exists(png_for(path)), "wrote an image after a failed turn")


@scenario
def agent_retry_503():
    path = shader(name="e503.glsl")

    def script(n):
        return ("status", 503, "busy") if n == 0 else [say("recovered")]

    with MockAPI(script) as api:
        done = run(["--size", "16x16", "--prompt", "hi", path],
                   env={"SLOPOMATIC_API_URL": api.url})
        check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-400:]}")
        check(len(api.seen) == 2, f"expected a retry, saw {len(api.seen)} requests")
        check("recovered" in done.stderr, "did not recover")


@scenario
def agent_non_streaming():
    path = shader(name="ns.glsl")
    body = json.dumps({"choices": [{"index": 0, "finish_reason": "stop",
                                    "message": {"role": "assistant",
                                                "content": "whole body reply"}}]})
    with MockAPI(lambda n: ("status", 200, body)) as api:
        done = run(["--size", "16x16", "--prompt", "hi", path],
                   env={"SLOPOMATIC_API_URL": api.url})
        check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-400:]}")
        check("whole body reply" in done.stderr, "non-streaming fallback did not parse")


@scenario
def agent_call_streams():
    """A tool call reaches the log while it is still being typed, and its
    readable form lands once it is whole."""
    path = shader("0.0, 0.0, 1.0", name="stream.glsl")
    arguments = '{"old_string": "0.0, 0.0, 1.0", "new_string": "1.0, 0.5, 0.0"}'

    def script(n):
        if n == 0:
            chunks = [delta({"tool_calls": [{"index": 0, "id": "e1", "type": "function",
                                             "function": {"name": "edit", "arguments": ""}}]})]
            # One character per chunk: the point is that the pieces are not
            # JSON on their own, and the log has to cope with that.
            chunks += [delta({"tool_calls": [{"index": 0,
                                              "function": {"arguments": piece}}]})
                       for piece in arguments]
            return chunks + [delta({}, "tool_calls")]
        if n == 1:
            return [call("compile", "{}")]
        return [say("Orange now.")]

    with MockAPI(script) as api:
        # NO_COLOR because this case matches on the text: a developer with
        # FORCE_COLOR set would otherwise get an escape sequence per fragment,
        # which is fine to look at and impossible to grep.
        done = run(["--size", "16x16", "--prompt", "make it orange", path],
                   env={"SLOPOMATIC_API_URL": api.url, "NO_COLOR": "1"})

    check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-400:]}")
    # The arguments as they streamed, escapes and all...
    check(f"-> edit {arguments}" in done.stderr, "the call was not echoed as it arrived")
    # ...and the diff, once there was a whole call to make one from.
    check("- 0.0, 0.0, 1.0" in done.stderr and "+ 1.0, 0.5, 0.0" in done.stderr,
          "the finished edit was not shown as a diff")
    check(done.stderr.count("-> edit") == 2, "expected the echo and the diff, and no more")
    check("1.0, 0.5, 0.0" in open(path).read(), "the edit did not apply")


@scenario
def agent_call_abandoned():
    """A stream that dies half way through a tool call: the log says the call
    was never made, and the retry replays it from the start."""
    path = shader("0.0, 0.0, 1.0", name="abandon.glsl")
    arguments = '{"old_string": "0.0, 0.0, 1.0", "new_string": "1.0, 0.5, 0.0"}'

    def edit_chunks():
        chunks = [delta({"tool_calls": [{"index": 0, "id": "e1", "type": "function",
                                         "function": {"name": "edit", "arguments": ""}}]})]
        return chunks + [delta({"tool_calls": [{"index": 0,
                                                "function": {"arguments": arguments[at:at + 6]}}]})
                         for at in range(0, len(arguments), 6)]

    def script(n):
        if n == 0:
            return ("truncated", edit_chunks()[:5])  # cut off mid-arguments
        if n == 1:
            return edit_chunks() + [delta({}, "tool_calls")]
        if n == 2:
            return [call("compile", "{}")]
        return [say("Orange now.")]

    with MockAPI(script) as api:
        done = run(["--size", "16x16", "--prompt", "make it orange", path],
                   env={"SLOPOMATIC_API_URL": api.url, "NO_COLOR": "1"})

    check(done.returncode == 0, f"exit {done.returncode}: {done.stderr[-400:]}")
    check(len(api.seen) >= 4, f"the request was not retried, saw {len(api.seen)}")
    check("never made" in done.stderr, "an abandoned call was left looking like a real one")
    # The half echo, the whole one after the retry, and the diff.
    check(done.stderr.count("-> edit") == 3, f"unexpected edit lines:\n{done.stderr[-600:]}")
    check("1.0, 0.5, 0.0" in open(path).read(), "the replayed edit did not apply")


@scenario
def agent_retry_budget():
    path = shader(name="budget.glsl")
    with MockAPI(lambda n: ("status", 503, "still busy")) as api:
        start = time.time()
        done = run(["--size", "16x16", "--retries", "1", "--prompt", "hi", path],
                   env={"SLOPOMATIC_API_URL": api.url}, timeout=60)
        elapsed = time.time() - start
        check(done.returncode == 1, f"expected exit 1, got {done.returncode}")
        check(elapsed < 30, f"budget of 1 should give up quickly, took {elapsed:.1f}s")
        check(len(api.seen) == 2, f"expected 2 attempts, saw {len(api.seen)}")
        # stdin is not a tty here, so it must not block waiting for an answer.
        check("resume" in done.stderr, "no guidance on how to resume")
    check(not os.path.exists(png_for(path)), "wrote an image after giving up")


def _cancel(extra_env=None, allow_skip=False):
    path = shader(name="cancel.glsl")
    with MockAPI(lambda n: ["SLOW"]) as api:
        env = dict(os.environ)
        env.update({"SLOPOMATIC_API_URL": api.url, "SLOPOMATIC_MODEL": "m"})
        if extra_env:
            env.update(extra_env)
        child = subprocess.Popen([BINARY, "--size", "32x32", "--prompt", "go", path],
                                 env=env, stdin=subprocess.DEVNULL,
                                 stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        time.sleep(3)
        if child.poll() is not None:
            # It is safe to read only now: the process has exited, so this
            # cannot deadlock on a pipe nobody is draining.
            early = child.stderr.read() or ""
            if allow_skip and "No available video device" in early:
                print("no usable video driver here", file=sys.stderr)
                sys.exit(SKIP)
            raise Failure(f"exited before it could be cancelled: {early[-300:]}")

        # SIGTERM, not SIGINT: a shell hands background children an inherited
        # SIG_IGN for SIGINT, which would make this test lie.
        start = time.time()
        child.send_signal(signal.SIGTERM)
        try:
            child.communicate(timeout=15)
        except subprocess.TimeoutExpired:
            child.kill()
            raise Failure("did not stop within 15s of SIGTERM: cancellation is broken")
        elapsed = time.time() - start
        check(elapsed < 10, f"took {elapsed:.1f}s to stop; the request was not aborted")
    check(not os.path.exists(png_for(path)), "wrote an image for a cancelled turn")


@scenario
def cancel_midstream():
    _cancel()


@scenario
def windowed_turn():
    """A full turn through the overlay build: the window has no exit of its own,
    so it is run for a while and then asked to quit."""
    path = shader("0.0, 0.0, 1.0", name="win.glsl")
    good = MINIMAL % "1.0, 0.0, 1.0"

    def script(n):
        return [call("write", json.dumps({"content": good}))] if n == 0 else \
               ([call("compile", "{}")] if n == 1 else [say("Made it magenta.")])

    with MockAPI(script) as api:
        env = dict(os.environ)
        env.update({"SLOPOMATIC_API_URL": api.url, "SLOPOMATIC_MODEL": "m",
                    "SDL_VIDEODRIVER": "offscreen"})
        child = subprocess.Popen([BINARY, "--size", "320x180", "--enable-write",
                                  "--prompt", "make it magenta", path],
                                 env=env, stdin=subprocess.DEVNULL,
                                 stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        # Give the turn time to finish, then ask the window to close.
        for _ in range(60):
            time.sleep(0.25)
            if len(api.seen) >= 3:
                break
        if child.poll() is not None:
            early = child.stderr.read() or ""
            if "No available video device" in early:
                print("no usable video driver here", file=sys.stderr)
                sys.exit(SKIP)
            raise Failure(f"exited early: {early[-300:]}")

        time.sleep(1.0)
        child.send_signal(signal.SIGTERM)
        try:
            _, err = child.communicate(timeout=15)
        except subprocess.TimeoutExpired:
            child.kill()
            raise Failure("window did not close within 15s of SIGTERM")

    check(len(api.seen) >= 3, f"turn did not complete, saw {len(api.seen)} requests")
    check("1.0, 0.0, 1.0" in open(path).read(), "the shader was never written to disk")
    check(api.seen[0]["tools"] == ["read", "edit", "move", "write", "compile", "screenshot"],
          f"unexpected tools {api.seen[0]['tools']}")


@scenario
def windowed_strict_turn():
    """Strict mode through the windowed build. Worth its own case: an accepted
    edit compiles and then captures, which is two separate round trips to the
    render thread inside one tool call, and the frame loop has to serve both."""
    path = shader("0.0, 0.0, 1.0", name="winstrict.glsl")

    def script(n):
        return [call("edit", json.dumps({"old_string": "0.0, 0.0, 1.0",
                                         "new_string": "1.0, 0.0, 1.0"}))] if n == 0 else \
               [say("Made it magenta.")]

    with MockAPI(script) as api:
        env = dict(os.environ)
        env.update({"SLOPOMATIC_API_URL": api.url, "SLOPOMATIC_MODEL": "m",
                    "SDL_VIDEODRIVER": "offscreen"})
        child = subprocess.Popen([BINARY, "--size", "320x180", "--strict",
                                  "--prompt", "make it magenta", path],
                                 env=env, stdin=subprocess.DEVNULL,
                                 stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        for _ in range(60):
            time.sleep(0.25)
            if len(api.seen) >= 2:
                break
        if child.poll() is not None:
            early = child.stderr.read() or ""
            if "No available video device" in early:
                print("no usable video driver here", file=sys.stderr)
                sys.exit(SKIP)
            raise Failure(f"exited early: {early[-300:]}")

        time.sleep(1.0)
        child.send_signal(signal.SIGTERM)
        try:
            child.communicate(timeout=15)
        except subprocess.TimeoutExpired:
            child.kill()
            raise Failure("window did not close within 15s of SIGTERM")

    check(len(api.seen) >= 2, f"turn did not complete, saw {len(api.seen)} requests")
    check("1.0, 0.0, 1.0" in open(path).read(), "the edit never reached disk")
    check(api.seen[1]["images"], "the capture after the compile never happened")


@scenario
def windowed_font():
    """A font asked for by name must load. Drawing something else instead is the
    one outcome nobody asked for, so it is a startup failure -- while a font
    nobody named is best-effort and falls back quietly."""
    path = shader(name="font.glsl")
    env = {"SDL_VIDEODRIVER": "offscreen"}
    absent = os.path.join(WORK, "no-such.ttf")
    junk = os.path.join(WORK, "junk.ttf")
    with open(junk, "w") as handle:
        handle.write("this is not a font, and must not reach ImGui's own assert")

    cases = [
        (["--font", absent], None),          # not there at all
        (["--font", junk], None),            # there, but not a font
        ([], {"SLOPOMATIC_FONT": absent}),   # the environment makes the same promise
    ]
    for args, extra in cases:
        done = run(["--size", "64x36", *args, path], env={**env, **(extra or {})}, timeout=60)
        output = done.stdout + done.stderr
        if "No available video device" in output:
            print("no usable video driver here", file=sys.stderr)
            sys.exit(SKIP)
        check(done.returncode == 1, f"{args}{extra or ''}: expected exit 1, got "
                                    f"{done.returncode}: {output[-300:]}")
        check("cannot load font" in output, f"{args}{extra or ''}: no reason given: "
                                            f"{output[-300:]}")

    # And a real one is picked up and reported. Skipped where there is no font
    # to point at, which is a plausible state for a build container.
    real = next((os.path.join(root, name)
                 for root, _, names in os.walk("/usr/share/fonts")
                 for name in sorted(names) if name.lower().endswith((".ttf", ".otf"))), None)
    if real is None:
        return

    child = subprocess.Popen([BINARY, "--size", "64x36", "--font", real, "--font-size", "24",
                              path],
                             env={**os.environ, **env}, stdin=subprocess.DEVNULL,
                             stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    time.sleep(2.0)
    if child.poll() is not None:
        raise Failure(f"exited early with a usable font: {(child.stderr.read() or '')[-300:]}")
    child.send_signal(signal.SIGTERM)
    try:
        _, err = child.communicate(timeout=15)
    except subprocess.TimeoutExpired:
        child.kill()
        raise Failure("window did not close within 15s of SIGTERM")
    check(f"overlay font: {real}" in err, f"did not report the font it loaded: {err[-300:]}")


@scenario
def cancel_windowed():
    # slopomatic never exits on its own, so availability cannot be smoke-tested
    # by running it: _cancel detects a missing video driver from an early exit.
    _cancel(extra_env={"SDL_VIDEODRIVER": "offscreen"}, allow_skip=True)


# ----------------------------------------------------------------------- main

def main():
    global BINARY, WORK
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    name, BINARY = sys.argv[1], sys.argv[2]
    if name not in SCENARIOS:
        print(f"unknown scenario {name}", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="slop-it-") as work:
        WORK = work
        try:
            SCENARIOS[name]()
        except Failure as failure:
            print(f"FAIL {name}: {failure}", file=sys.stderr)
            return 1
    print(f"ok {name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
