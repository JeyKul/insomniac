#version 450
// Bandwidth test: one direction of a 9-tap Gaussian (5 bilinear fetches) over
// a 3840x2160 RGBA16F target. Two passes (horizontal + vertical) per iteration.
layout(set = 0, binding = 0) uniform sampler2D src;
layout(push_constant) uniform Push { vec2 step; } P;
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
void main() {
    vec4 c = texture(src, vUv) * 0.2270270270;
    c += (texture(src, vUv + P.step * 1.3846153846) + texture(src, vUv - P.step * 1.3846153846)) * 0.3162162162;
    c += (texture(src, vUv + P.step * 3.2307692308) + texture(src, vUv - P.step * 3.2307692308)) * 0.0702702703;
    // A faint injected pattern keeps the image from blurring to a constant.
    c.rgb += 0.002 * sin(vUv.xyx * vec3(311.0, 197.0, 263.0));
    outColor = c;
}
