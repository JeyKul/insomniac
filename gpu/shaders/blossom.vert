#version 450
#include "common.glsl"
// Per-instance flower (shape 0) or falling petal (shape 1, generated here).
layout(location = 0) in vec4 inPosScale;
layout(location = 1) in vec4 inNormalTwist;
layout(location = 2) in vec4 inTint;
layout(location = 0) out vec3 vWorld;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec2 vLocal;
layout(location = 3) out vec3 vTint;

const vec2 corners[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));

void main() {
    vec3 center;
    vec3 normal;
    float scale;
    float twist;
    vTint = inTint.rgb;
    center = inPosScale.xyz;
    scale = inPosScale.w;
    normal = normalize(inNormalTwist.xyz);
    twist = inNormalTwist.w;
    // Gentle canopy sway.
    float t = U.misc.x;
    center.x += sin(t * 0.9 + center.y * 0.5 + center.z * 0.3) * 0.03 * max(center.y - 4.0, 0.0) * 0.15;
    vec3 helper = abs(normal.y) < 0.95 ? vec3(0, 1, 0) : vec3(1, 0, 0);
    vec3 tx = normalize(cross(helper, normal));
    vec3 ty = cross(normal, tx);
    float c = cos(twist), s = sin(twist);
    vec3 ax = tx * c + ty * s;
    vec3 ay = -tx * s + ty * c;
    vec2 corner = corners[gl_VertexIndex];
    vLocal = corner;
    vWorld = center + (ax * corner.x + ay * corner.y) * scale;
    vNormal = normal;
    gl_Position = (P.pass == 0 ? U.lightViewProj : U.viewProj) * vec4(vWorld, 1.0);
}
