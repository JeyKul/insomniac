#version 450
#include "common.glsl"
layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in float vHeight;
layout(location = 3) in float vShade;
layout(location = 0) out vec4 outColor;
void main() {
    clipReflection(vWorld);
    vec3 n = normalize(vNormal);
    if (!gl_FrontFacing) n = -n;
    vec3 albedo = mix(vec3(0.05, 0.12, 0.03), mix(vec3(0.20, 0.40, 0.08), vec3(0.38, 0.50, 0.12), vShade), vHeight);
    vec3 color = shade(albedo, n, vWorld, 0.8, 0.5) * mix(0.5, 1.0, vHeight);
    outColor = vec4(applyFog(color, vWorld), 1.0);
}
