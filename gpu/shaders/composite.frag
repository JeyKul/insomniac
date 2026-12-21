#version 450
// Bloom, ACES tonemap, warm grade, vignette and frame-seeded grain.
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
layout(set = 0, binding = 0) uniform sampler2D hdr;
layout(set = 0, binding = 1) uniform sampler2D bloom;
layout(set = 0, binding = 2) uniform sampler2D scatter;
layout(push_constant) uniform Push {
    int encodeSrgb;
    int frame;
    float fps;
    int showFps;
    float targetWidth, targetHeight;  // physical render target
    int rotation;                     // quarter turns: phone swapchains in native orientation
} P;

// Physical target position (0..1) to upright image position.
vec2 upright(vec2 uv) {
    if (P.rotation == 1) return vec2(uv.y, 1.0 - uv.x);
    if (P.rotation == 2) return 1.0 - uv;
    if (P.rotation == 3) return vec2(1.0 - uv.y, uv.x);
    return uv;
}
vec3 aces(vec3 x) {
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}
uint pcg(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}
// 3x5 pixel font: digits 0-9, then F, P, S. Rows top to bottom, 3 bits each.
const int kGlyphs[13] = int[](
    0x7B6F, 0x2C97, 0x73E7, 0x72CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249, 0x7BEF, 0x7BCF, 0x7D24, 0x6BA4, 0x79CF);

float glyphPixel(int glyph, ivec2 cell) {
    if (cell.x < 0 || cell.x > 2 || cell.y < 0 || cell.y > 4) return 0.0;
    int bit = 14 - (cell.y * 3 + cell.x);
    return float((kGlyphs[glyph] >> bit) & 1);
}

// Small "123 FPS" counter, top centre so phone camera cutouts never hide it (onscreen only).
vec3 fpsOverlay(vec3 col) {
    vec2 size = (P.rotation == 1 || P.rotation == 3) ? vec2(P.targetHeight, P.targetWidth) : vec2(P.targetWidth, P.targetHeight);
    vec2 frag = upright(gl_FragCoord.xy / vec2(P.targetWidth, P.targetHeight)) * size;
    float px = max(2.0, floor(float(textureSize(hdr, 0).y) / 270.0));
    vec2 origin = vec2(floor(size.x * 0.5 - 14.0 * px), 14.0);
    vec2 local = (frag - origin) / px;
    int value = int(P.fps + 0.5);
    int digits = value >= 1000 ? 4 : (value >= 100 ? 3 : (value >= 10 ? 2 : 1));
    int chars = digits + 4;  // digits, space, F, P, S
    if (local.x < -1.0 || local.y < -1.0 || local.x > float(chars * 4) || local.y > 6.0) return col;
    col *= 0.45;  // dark backing box
    int index = int(floor(local.x / 4.0));
    ivec2 cell = ivec2(floor(local.x) - float(index * 4), floor(local.y));
    int glyph = -1;
    if (index < digits) {
        int div = 1;
        for (int i = 0; i < digits - 1 - index; ++i) div *= 10;
        glyph = (value / div) % 10;
    } else if (index > digits) {
        glyph = 10 + (index - digits - 1);
    }
    if (glyph >= 0 && glyphPixel(glyph, cell) > 0.5) col = vec3(1.0, 0.93, 0.96);
    return col;
}

void main() {
    vec2 uv = upright(vUv);
    vec4 shafts = texture(scatter, uv);
    vec3 col = texture(hdr, uv).rgb * mix(1.0, shafts.a, 0.15) + shafts.rgb + texture(bloom, uv).rgb * 0.12;
    col = aces(col * 0.95);
    float luma = dot(col, vec3(0.2126, 0.7152, 0.0722));
    col = clamp(mix(vec3(luma), col, 1.18), 0.0, 1.0);
    col = mix(col, col * vec3(1.04, 0.98, 1.02), 0.6);
    vec2 d = uv - 0.5;
    col *= 1.0 - dot(d, d) * 0.55;
    uvec2 px = uvec2(gl_FragCoord.xy);
    float grain = float(pcg(px.x * 1973u + px.y * 9277u + uint(P.frame) * 26699u)) / 4294967295.0 - 0.5;
    col += grain * 0.012;
    if (P.showFps != 0) col = fpsOverlay(col);
    if (P.encodeSrgb != 0) col = pow(clamp(col, 0.0, 1.0), vec3(1.0 / 2.2));
    outColor = vec4(col, 1.0);
}
