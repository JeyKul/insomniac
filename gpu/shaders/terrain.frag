#version 450
#include "common.glsl"
layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 0) out vec4 outColor;
void main() {
    clipReflection(vWorld);
    vec3 n = normalize(vNormal);
    vec2 p = vWorld.xz;
    float r = length(p);
    float variation = fbm3(p * 0.25);
    // Two scales of the same photo, the large one rotated: hides tiling.
    vec2 uvA = p * 0.32;
    vec2 uvB = mat2(0.8, -0.6, 0.6, 0.8) * p * 0.061;
    vec3 grassTex = texture(grassColor, uvA).rgb * texture(grassColor, uvB).rgb * 2.2;
    // Push the photo towards a lush spring green, keep its detail.
    float lum = dot(grassTex, vec3(0.3, 0.59, 0.11));
    vec3 albedo = mix(vec3(0.10, 0.22, 0.05), vec3(0.26, 0.40, 0.10), variation) * (0.55 + lum * 1.4);
    vec3 tn = unpackNormalXY(texture(grassNormal, uvA).rg);
    n = normalize(n + vec3(tn.x, 0.0, -tn.y) * 0.55);
    // Fallen-petal carpet under the canopy.
    float carpet = smoothstep(13.0, 3.0, r) * 0.85;
    float speck = step(1.0 - carpet * 0.55, hash2i(ivec2(floor(p * 9.0))));
    albedo = mix(albedo, vec3(0.95, 0.70, 0.78), speck);
    // Damp earth and sand around the waterline, rock on steep slopes and far hills.
    float shore = smoothstep(0.7, 0.05, vWorld.y + (fbm3(p * 1.3) - 0.5) * 0.4);
    vec3 mud = texture(mudColor, p * 0.28).rgb * 0.9;
    albedo = mix(albedo, mud, shore);
    float rock = smoothstep(0.75, 0.55, n.y) + smoothstep(60.0, 100.0, r);
    vec3 tw = triplanarWeights(n);
    vec3 rockTex = texture(rockColor, vWorld.yz * 0.08).rgb * tw.x + texture(rockColor, vWorld.xz * 0.08).rgb * tw.y +
                   texture(rockColor, vWorld.xy * 0.08).rgb * tw.z;
    vec3 rockCol = mix(rockTex, vec3(0.36, 0.38, 0.46), smoothstep(70.0, 120.0, r) * 0.6);
    albedo = mix(albedo, rockCol, clamp(rock, 0.0, 1.0));
    vec3 color = shade(albedo, n, vWorld, 0.9, 0.0);
    outColor = vec4(applyFog(color, vWorld), 1.0);
}
