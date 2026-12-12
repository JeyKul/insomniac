#version 450
#include "common.glsl"
#include "blossom_mask.glsl"
// Alpha-tested flowers (reflection pass) and falling petals (shape 1).
// The main pass uses blossom_depth.frag + blossom_lit.frag instead.
layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec2 vLocal;
layout(location = 3) in vec3 vTint;
layout(location = 0) out vec4 outColor;
#include "blossom_shade.glsl"

void main() {
    clipReflection(vWorld);
    float mask = P.shape == 0 ? flowerMask(vLocal) : petalMask(vec2(vLocal.x * 0.8, vLocal.y * 0.5 + 0.5));
    if (mask < 0.5) discard;
    outColor = blossomColor();
}
