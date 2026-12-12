#version 450
#include "common.glsl"
// Falling petals, fully procedural from the instance id and frame time.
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
    uint id = uint(gl_InstanceIndex);
    float t = U.misc.x;
    float speed = 0.55 + hash1(id * 3u) * 0.35;
    float top = 13.0;
    float bottom = -1.0;
    float period = (top - bottom) / speed;
    float phase = hash1(id * 7u + 1u) * period;
    float life = mod(t + phase, period);
    float ang = hash1(id * 11u + 2u) * 2.0 * PI;
    float rad = sqrt(hash1(id * 13u + 3u)) * 9.0;
    center = vec3(cos(ang) * rad, top - life * speed, sin(ang) * rad);
    center.x += life * 0.45 + sin(life * 1.7 + ang) * 0.6;   // wind drift and flutter
    center.z += cos(life * 1.3 + ang * 2.0) * 0.5;
    scale = 0.05;
    float spin = life * (2.0 + hash1(id * 17u) * 3.0);
    normal = normalize(vec3(sin(spin), cos(spin * 0.7) + 0.2, sin(spin * 1.3 + ang)));
    twist = spin * 0.5 + ang;
    vTint = vec3(1.0, 0.78 + hash1(id * 19u) * 0.10, 0.88);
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
