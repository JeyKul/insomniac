#version 450
#include "common.glsl"
// Grass blade from a CPU-placed instance; 5-vertex strip. Far away, blades
// thinner than a pixel are thinned out (collapsed) and the rest widened.
layout(location = 0) in vec4 inBaseHeight;   // x, ground, z, height
layout(location = 1) in vec4 inFacingShade;  // facing, shade
layout(location = 0) out vec3 vWorld;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out float vHeight;
layout(location = 3) out float vShade;
void main() {
    vec2 base = inBaseHeight.xz;
    float ground = inBaseHeight.y;
    float height = inBaseHeight.w;
    float dist = length(base - U.camPos.xz);
    float keepFraction = clamp((45.0 - dist) / 30.0, 0.12, 1.0);
    if (inFacingShade.y > keepFraction) {
        gl_Position = vec4(0.0, 0.0, -2.0, 1.0);  // outside the clip volume: no fragments
        vWorld = vec3(0.0); vNormal = vec3(0.0, 1.0, 0.0); vHeight = 0.0; vShade = 0.0;
        return;
    }
    float width = 0.04 / sqrt(keepFraction);
    float facing = inFacingShade.x;
    vec2 side = vec2(cos(facing), sin(facing));
    int v = gl_VertexIndex;
    float t = float(v / 2) / 2.0;
    if (v == 4) t = 1.0;
    float w = (v == 4) ? 0.0 : width * (1.0 - t) * ((v & 1) == 0 ? -1.0 : 1.0);
    float time = U.misc.x;
    float wind = sin(time * 1.6 + base.x * 0.35 + base.y * 0.2) * 0.5 + 0.5;
    vec2 bend = vec2(0.6, 0.25) * (0.15 + wind * 0.25) * t * t * height;
    vec3 pos = vec3(base.x + side.x * w + bend.x, ground + t * height, base.y + side.y * w + bend.y);
    vWorld = pos;
    vNormal = normalize(vec3(-side.y, 0.6, side.x));
    vHeight = t;
    vShade = fract(inFacingShade.y * 7.31);  // the keep test used .y; decorrelate colour
    gl_Position = U.viewProj * vec4(pos, 1.0);
}
