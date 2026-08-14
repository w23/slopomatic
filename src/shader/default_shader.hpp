#pragma once

#include <string_view>

namespace slop {

// The shader you get when there is no file to load: a Bonzomatic-style tunnel.
// Built into the binary rather than shipped as a file so that slopomatic starts
// with something on screen anywhere, and so there is only one copy of it.
//
// It is not written to disk until an edit has been compiled -- running the tool
// and quitting leaves the filesystem exactly as it was found.
inline constexpr std::string_view kDefaultShader = R"GLSL(#version 330 core

uniform float fTime;        // seconds since start, wraps at ~1073.7
uniform vec2 v2Resolution;  // framebuffer size in pixels

layout(location = 0) out vec4 v4FragColor;

const float PI = 3.14159265;

void main() {
    // Aspect-corrected, centred, y in [-1, 1].
    vec2 p = (2.0 * gl_FragCoord.xy - v2Resolution) / v2Resolution.y;

    float r = max(length(p), 1e-3);
    float a = atan(p.y, p.x);

    // Classic tunnel unwrap: depth runs as 1/r, angle wraps around the walls.
    vec2 uv = vec2(0.35 / r + fTime * 0.4, a / PI);

    float checker = mod(floor(uv.x * 8.0) + floor(uv.y * 8.0), 2.0);
    vec3 col = mix(vec3(0.10, 0.25, 0.55), vec3(0.95, 0.60, 0.25), checker);

    // Rings running away down the tunnel.
    col += 0.20 * vec3(0.6, 0.8, 1.0) * pow(0.5 + 0.5 * sin(uv.x * 4.0 * PI - fTime * 3.0), 8.0);

    // Fog: small r is far away.
    col *= smoothstep(0.0, 0.6, r);

    v4FragColor = vec4(col, 1.0);
}
)GLSL";

}  // namespace slop
