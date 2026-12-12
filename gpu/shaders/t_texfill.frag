#version 450
// Texture & fill test: one full-screen layer, four filtered samples per pixel
// from mipmapped 1024x1024 textures, blended additively over the layers below.
layout(set = 0, binding = 0) uniform sampler2D tex0;
layout(set = 0, binding = 1) uniform sampler2D tex1;
layout(set = 0, binding = 2) uniform sampler2D tex2;
layout(set = 0, binding = 3) uniform sampler2D tex3;
layout(push_constant) uniform Push { vec2 offset; } P;
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
void main() {
    vec2 uv = vUv * vec2(1.875, 1.0547) + P.offset;
    vec4 a = texture(tex0, uv);
    vec4 b = texture(tex1, uv * 1.31 + vec2(0.13, 0.71));
    vec4 c = texture(tex2, uv.yx * 0.77 + vec2(0.37, 0.05));
    vec4 d = texture(tex3, uv * 1.93 - P.offset * 2.0);
    outColor = (a * b + c * d) * 0.05;
}
