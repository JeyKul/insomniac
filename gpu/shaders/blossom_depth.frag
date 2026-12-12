#version 450
#include "common.glsl"
#include "blossom_mask.glsl"
// Main-pass depth prepass for flowers: only the shape test.
layout(location = 2) in vec2 vLocal;
void main() {
    if (flowerMask(vLocal) < 0.5) discard;
}
