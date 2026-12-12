#version 450
#include "common.glsl"
layout(location = 0) out vec3 vWorld;
const vec2 corners[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));
void main() {
    vec2 c = corners[gl_VertexIndex] * 200.0;
    vWorld = vec3(c.x, 0.0, c.y);
    gl_Position = U.viewProj * vec4(vWorld, 1.0);
}
