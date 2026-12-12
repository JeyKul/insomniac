#version 450
layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec3 vTint;
layout(location = 0) out vec4 outColor;
void main() {
    float d = max(dot(normalize(vNormal), normalize(vec3(0.4, 0.7, -0.6))), 0.0);
    outColor = vec4(vTint * (0.2 + 0.8 * d), 1.0);
}
