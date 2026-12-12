#version 450
#include "common.glsl"
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
void main() {
    vec4 farPoint = U.invViewProj * vec4(vUv * 2.0 - 1.0, 1.0, 1.0);
    vec3 dir = normalize(farPoint.xyz / farPoint.w - U.camPos.xyz);
    vec3 sun = U.sunDir.xyz;
    float elev = dir.y;
    // Sunset gradient: violet zenith, rose band, orange horizon.
    vec3 zenith = vec3(0.10, 0.12, 0.36);
    vec3 band = vec3(0.78, 0.40, 0.58);
    vec3 horizon = vec3(1.45, 0.62, 0.30);
    vec3 col = mix(horizon, band, smoothstep(0.0, 0.12, elev));
    col = mix(col, zenith, smoothstep(0.08, 0.55, elev));
    float sd = max(dot(dir, sun), 0.0);
    col += vec3(1.4, 0.75, 0.35) * pow(sd, 12.0) * 0.8 + vec3(1.0, 0.6, 0.3) * pow(sd, 3.0) * 0.25;
    col += vec3(30.0, 18.0, 9.0) * smoothstep(0.9993, 0.9997, sd);  // sun disk
    // Clouds on a plane, lit from the low sun.
    if (elev > 0.0) {
        vec2 cp = dir.xz / (elev + 0.08) * 6.0 + vec2(U.misc.x * 0.02, 0.0);
        float c = smoothstep(0.48, 0.78, fbm3(cp * 0.35));
        vec3 cloudCol = mix(vec3(0.55, 0.40, 0.55), vec3(1.35, 0.78, 0.55), pow(sd, 2.0));
        col = mix(col, cloudCol, c * smoothstep(0.0, 0.15, elev) * 0.85);
    }
    // Distant mountain ranges as layered silhouettes with haze.
    float az = atan(dir.z, dir.x);
    for (int i = 0; i < 3; ++i) {
        float fi = float(i);
        float ridge = 0.025 + 0.06 * (fbm3(vec2(az * (3.0 + fi * 2.0) + fi * 13.0, fi)) - 0.3) / (1.0 + fi * 0.6);
        vec3 haze = mix(vec3(0.42, 0.36, 0.52), vec3(0.78, 0.56, 0.60), fi / 2.0);
        col = mix(col, haze, step(elev, ridge - fi * 0.01) * 0.9);
    }
    if (elev < 0.0) col = mix(col, vec3(0.45, 0.36, 0.42), smoothstep(0.0, -0.2, elev));
    outColor = vec4(col, 1.0);
}
