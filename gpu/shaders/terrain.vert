#version 450
#include "common.glsl"
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(location = 0) out vec3 vWorld;
layout(location = 1) out vec3 vNormal;
void main() {
    vWorld = inPos;
    vNormal = inNormal;
    gl_Position = (P.pass == 0 ? U.lightViewProj : U.viewProj) * vec4(inPos, 1.0);
}
