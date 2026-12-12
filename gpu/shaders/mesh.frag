#version 450
#include "common.glsl"
layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec2 vUv;
layout(location = 3) flat in int vMaterial;
layout(location = 0) out vec4 outColor;
void main() {
    clipReflection(vWorld);
    vec3 n = normalize(vNormal);
    vec3 color;
    if (vMaterial == 0) {
        // Photo bark tinted towards sakura's dark red-brown, plus faint
        // horizontal lenticel bands that cherry bark is known for.
        vec2 uv = vec2(vUv.x * 2.0, vUv.y * 2.0);
        vec3 tex = texture(barkColor, uv).rgb;
        float bands = smoothstep(0.42, 0.5, abs(fract(vUv.y * 7.0 + fbm3(vUv * vec2(3.0, 20.0)) * 0.5) - 0.5));
        vec3 albedo = tex * vec3(0.85, 0.62, 0.58);
        albedo = mix(albedo, albedo * vec3(1.35, 1.2, 1.15), bands * 0.35);
        albedo *= mix(0.7, 1.0, smoothstep(0.0, 2.5, vWorld.y - 2.0));  // darker near the roots
        n = perturbNormal(n, vWorld, uv, unpackNormalXY(texture(barkNormal, uv).rg));
        color = shade(albedo, n, vWorld, 0.85, 0.0);
    } else if (vMaterial == 1) {
        // Triplanar mossy stone.
        vec3 tw = triplanarWeights(n);
        vec3 albedo = texture(rockColor, vWorld.yz * 0.6).rgb * tw.x + texture(rockColor, vWorld.xz * 0.6).rgb * tw.y +
                      texture(rockColor, vWorld.xy * 0.6).rgb * tw.z;
        float moss = smoothstep(0.5, 0.95, n.y);
        albedo = mix(albedo * 0.9, albedo * vec3(0.6, 0.85, 0.45), moss * 0.6);
        color = shade(albedo, n, vWorld, 0.95, 0.0);
    } else {
        // Lantern light box: warm emissive paper.
        color = vec3(4.0, 2.4, 1.1) * (0.85 + 0.15 * fbm3(vUv * 8.0));
    }
    outColor = vec4(applyFog(color, vWorld), 1.0);
}
