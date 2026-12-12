#version 450
// Shader math test: a procedural signed-distance scene raymarched at a fixed
// 64 steps per pixel (no early exit, so every GPU does the same work), then
// shaded with a 4-tap normal and a short soft shadow. Pure 32-bit float ALU.
layout(push_constant) uniform Push { vec2 resolution; float time; } P;
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;

float smin(float a, float b, float k) {
    float h = clamp(0.5 + 0.5 * (b - a) / k, 0.0, 1.0);
    return mix(b, a, h) - k * h * (1.0 - h);
}

float sdf(vec3 p) {
    vec3 q = p;
    q.xz = mod(q.xz + 2.0, 4.0) - 2.0;
    vec2 cell = floor((p.xz + 2.0) / 4.0);
    float bob = sin(P.time + cell.x * 1.3 + cell.y * 0.7) * 0.3;
    float sphere = length(q - vec3(0.0, 1.0 + bob, 0.0)) - 0.9;
    vec3 b = abs(q - vec3(0.0, 0.35, 0.0)) - vec3(1.2, 0.35, 1.2);
    float box = length(max(b, 0.0)) + min(max(b.x, max(b.y, b.z)), 0.0) - 0.08;
    float torus = length(vec2(length(q.xz) - 1.35, q.y - 0.9 - bob)) - 0.12;
    float ground = p.y + 0.05 * sin(p.x * 2.0) * sin(p.z * 2.0);
    return smin(smin(sphere, box, 0.35), min(torus, ground), 0.25);
}

vec3 normal(vec3 p) {
    const vec2 e = vec2(0.002, -0.002);
    return normalize(e.xyy * sdf(p + e.xyy) + e.yyx * sdf(p + e.yyx) + e.yxy * sdf(p + e.yxy) + e.xxx * sdf(p + e.xxx));
}

void main() {
    vec2 ndc = vUv * 2.0 - 1.0;
    ndc.x *= P.resolution.x / P.resolution.y;
    vec3 ro = vec3(sin(P.time * 0.2) * 3.0, 3.2, -6.0 + P.time * 0.5);
    vec3 fw = normalize(vec3(0.0, -0.35, 1.0));
    vec3 rt = normalize(cross(vec3(0.0, 1.0, 0.0), fw));
    vec3 rd = normalize(fw * 1.6 + rt * ndc.x - cross(fw, rt) * ndc.y);
    float t = 0.0;
    for (int i = 0; i < 64; ++i) t += clamp(sdf(ro + rd * t), 0.0, 1.5);
    vec3 p = ro + rd * t;
    vec3 n = normal(p);
    vec3 l = normalize(vec3(0.6, 0.8, -0.3));
    float shadow = 1.0, s = 0.05;
    for (int i = 0; i < 12; ++i) {
        float h = sdf(p + n * 0.01 + l * s);
        shadow = min(shadow, 8.0 * max(h, 0.0) / s);
        s += clamp(h, 0.05, 0.5);
    }
    vec3 albedo = mix(vec3(0.85, 0.55, 0.6), vec3(0.4, 0.6, 0.45), step(p.y, 0.1));
    vec3 col = albedo * (0.15 + 0.85 * max(dot(n, l), 0.0) * clamp(shadow, 0.0, 1.0));
    col = mix(col, vec3(0.75, 0.8, 0.9), 1.0 - exp(-0.004 * t * t));
    outColor = vec4(col, 1.0);
}
