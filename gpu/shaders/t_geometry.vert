#version 450
// Geometry test: 256 instances of a bumpy 5120-triangle sphere per draw, each
// with its own rotation, so the vertex stage and primitive setup dominate.
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNormal;
layout(push_constant) uniform Push { float aspect; float time; } P;
layout(location = 0) out vec3 vNormal;
layout(location = 1) out vec3 vTint;

mat3 rotation(vec3 axis, float a) {
    float s = sin(a), c = cos(a), oc = 1.0 - c;
    return mat3(oc * axis.x * axis.x + c, oc * axis.x * axis.y + axis.z * s, oc * axis.z * axis.x - axis.y * s,
                oc * axis.x * axis.y - axis.z * s, oc * axis.y * axis.y + c, oc * axis.y * axis.z + axis.x * s,
                oc * axis.z * axis.x + axis.y * s, oc * axis.y * axis.z - axis.x * s, oc * axis.z * axis.z + c);
}

void main() {
    int i = gl_InstanceIndex;
    vec2 cell = vec2(i % 16, i / 16) - 7.5;
    float h = fract(sin(float(i) * 12.9898) * 43758.5453);
    vec3 axis = normalize(vec3(sin(h * 6.283), cos(h * 6.283), h - 0.5));
    mat3 r = rotation(axis, P.time * (0.5 + h) + h * 6.283);
    // Per-vertex wobble: a little extra ALU like a skinned or morphing mesh.
    vec3 p = inPos * (1.0 + 0.04 * sin(dot(inPos, vec3(7.0, 5.0, 3.0)) + P.time * 3.0));
    vec3 w = r * p * 0.075 + vec3(cell * 0.125, 0.0);
    gl_Position = vec4(w.x / P.aspect, w.y, 0.5 + w.z * 2.0, 1.0);
    vNormal = r * inNormal;
    vTint = vec3(0.55 + 0.45 * h, 0.6, 1.0 - 0.4 * h);
}
