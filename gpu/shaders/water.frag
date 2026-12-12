#version 450
#include "common.glsl"
layout(location = 0) in vec3 vWorld;
layout(location = 0) out vec4 outColor;
void main() {
    float t = U.misc.x;
    vec2 p = vWorld.xz;
    // Ripples: two drifting noise layers give a perturbed normal.
    float e = 0.15;
    float h0 = fbm3(p * 0.9 + vec2(t * 0.25, t * 0.1)) + fbm3(p * 2.3 - vec2(t * 0.15, t * 0.32)) * 0.5;
    float hx = fbm3((p + vec2(e, 0)) * 0.9 + vec2(t * 0.25, t * 0.1)) + fbm3((p + vec2(e, 0)) * 2.3 - vec2(t * 0.15, t * 0.32)) * 0.5;
    float hz = fbm3((p + vec2(0, e)) * 0.9 + vec2(t * 0.25, t * 0.1)) + fbm3((p + vec2(0, e)) * 2.3 - vec2(t * 0.15, t * 0.32)) * 0.5;
    vec3 n = normalize(vec3(-(hx - h0) / e * 0.12, 1.0, -(hz - h0) / e * 0.12));
    vec3 v = normalize(U.camPos.xyz - vWorld);
    vec2 uv = gl_FragCoord.xy * U.screen.zw + n.xz * 0.03;
    vec3 refl = texture(reflectionTex, clamp(uv, vec2(0.001), vec2(0.999))).rgb;
    float fresnel = 0.03 + 0.97 * pow(1.0 - max(dot(n, v), 0.0), 5.0);
    float depth = clamp(-terrainHeight(p), 0.0, 3.0);
    vec3 deep = mix(vec3(0.10, 0.16, 0.14), vec3(0.02, 0.06, 0.08), depth / 3.0);
    vec3 shallow = vec3(0.28, 0.26, 0.20);
    vec3 body = mix(shallow, deep, smoothstep(0.0, 0.8, depth)) * (skyAmbient(vec3(0, 1, 0)) + U.sunColor.rgb * 0.15);
    vec3 h = normalize(U.sunDir.xyz + v);
    vec3 sun = U.sunColor.rgb * pow(max(dot(n, h), 0.0), 400.0) * 3.0;
    vec3 color = mix(body, refl, fresnel) + sun;
    float shoreFade = smoothstep(0.0, 0.12, depth);
    outColor = vec4(applyFog(mix(shallow * 0.6, color, shoreFade), vWorld), 1.0);
}
