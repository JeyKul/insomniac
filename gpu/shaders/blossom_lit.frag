#version 450
#include "common.glsl"
// Main-pass flowers after the depth prepass: depth test EQUAL, no discard,
// so every visible canopy pixel is lit exactly once.
layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec2 vLocal;
layout(location = 3) in vec3 vTint;
layout(location = 0) out vec4 outColor;
#include "blossom_shade.glsl"

void main() { outColor = blossomColor(); }
