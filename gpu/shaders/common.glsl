// Shared by every scene shader. Animation is driven by the frame index
// (U.misc.y), never wall-clock time, so all devices render identical frames.
layout(set = 0, binding = 0, std140) uniform Scene {
    mat4 viewProj;
    mat4 invViewProj;
    mat4 lightViewProj;
    vec4 camPos;     // xyz
    vec4 sunDir;     // xyz towards the sun
    vec4 sunColor;   // rgb * intensity
    vec4 misc;       // x: time in seconds (frame / 60), y: frame, z: reflection pass, w: unused
    vec4 screen;     // render-target width, height, 1/width, 1/height
} U;
layout(set = 0, binding = 1) uniform sampler2DShadow shadowMap;
layout(set = 0, binding = 2) uniform sampler2D reflectionTex;
// CC0 photo textures (see assets/textures): colour (sRGB) and normal XY maps.
layout(set = 0, binding = 3) uniform sampler2D barkColor;
layout(set = 0, binding = 4) uniform sampler2D barkNormal;
layout(set = 0, binding = 5) uniform sampler2D grassColor;
layout(set = 0, binding = 6) uniform sampler2D grassNormal;
layout(set = 0, binding = 7) uniform sampler2D rockColor;
layout(set = 0, binding = 8) uniform sampler2D rockNormal;
layout(set = 0, binding = 9) uniform sampler2D mudColor;
layout(set = 0, binding = 10) uniform sampler2D mudNormal;

layout(push_constant) uniform Push {
    int pass;   // 0 shadow, 1 reflection, 2 main
    int shape;  // blossom shader: 0 flower, 1 single petal
} P;

const float PI = 3.14159265;

uint pcg(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}
float hash1(uint v) { return float(pcg(v)) * (1.0 / 4294967295.0); }
float hash2i(ivec2 p) { return hash1(uint(p.x) * 1597334677u ^ uint(p.y) * 3812015801u ^ 0x9E3779B9u); }

float vnoise(vec2 p) {
    ivec2 i = ivec2(floor(p));
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = hash2i(i), b = hash2i(i + ivec2(1, 0)), c = hash2i(i + ivec2(0, 1)), d = hash2i(i + ivec2(1, 1));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}
float fbm(vec2 p) {
    float sum = 0.0, amp = 0.5;
    for (int i = 0; i < 5; ++i) {
        sum += amp * vnoise(p);
        p = p * 2.03 + vec2(17.1, 9.7);
        amp *= 0.5;
    }
    return sum;
}

// Three octaves: surface detail in fragment shaders (terrainHeight keeps five).
float fbm3(vec2 p) {
    float sum = 0.0, amp = 0.5;
    for (int i = 0; i < 3; ++i) {
        sum += amp * vnoise(p);
        p = p * 2.03 + vec2(17.1, 9.7);
        amp *= 0.5;
    }
    return sum / 0.875;
}

// Must match terrain_height() in sakura_geometry.cpp.
float terrainHeight(vec2 p) {
    float r = length(p);
    float hill = 3.2 * exp(-dot(p, p) / (2.0 * 18.0 * 18.0));
    float rolling = (fbm(p * 0.035) - 0.5) * 4.0 * (0.6 + 0.4 * smoothstep(10.0, 40.0, r));
    vec2 pd = p - vec2(16.0, 9.0);
    float pond = -3.4 * exp(-dot(pd, pd) / (2.0 * 7.0 * 7.0));
    float far = smoothstep(55.0, 110.0, r) * (8.0 + fbm(p * 0.02) * 18.0);
    return hill + rolling + pond + far - 0.4;
}

vec3 skyAmbient(vec3 n) {
    vec3 up = vec3(0.30, 0.38, 0.62);
    vec3 down = vec3(0.32, 0.22, 0.20);
    return mix(down, up, n.y * 0.5 + 0.5) * 0.55;
}

float shadowAt(vec3 worldPos, vec3 n) {
    vec4 lp = U.lightViewProj * vec4(worldPos + n * 0.05, 1.0);
    vec3 s = lp.xyz / lp.w;
    vec2 uv = s.xy * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))) || s.z > 1.0) return 1.0;
    // Four bilinear compare taps (each filters 2x2 in hardware): soft 4x4 footprint.
    float texel = 1.0 / 2048.0;
    float sum = 0.0;
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
            sum += texture(shadowMap, vec3(uv + (vec2(x, y) - 0.5) * texel * 1.5, s.z - 0.0005));
    return sum * 0.25;
}

vec3 applyFog(vec3 color, vec3 worldPos) {
    vec3 toPoint = worldPos - U.camPos.xyz;
    float dist = length(toPoint);
    vec3 dir = toPoint / max(dist, 1e-4);
    float heightFalloff = exp(-max(worldPos.y, 0.0) * 0.10);
    float fog = 1.0 - exp(-dist * 0.0032 * heightFalloff);
    float sunAmount = max(dot(dir, U.sunDir.xyz), 0.0);
    vec3 fogColor = mix(vec3(0.52, 0.48, 0.62), vec3(1.10, 0.66, 0.42), pow(sunAmount, 5.0));
    return mix(color, fogColor, clamp(fog, 0.0, 1.0));
}

// Drifting cloud shadows sweeping over the scene.
float cloudShadow(vec3 worldPos) {
    vec2 p = worldPos.xz * 0.018 + vec2(U.misc.x * 0.035, U.misc.x * 0.012);
    return mix(1.0, 0.42, smoothstep(0.45, 0.70, fbm3(p)));
}

vec3 unpackNormalXY(vec2 xy) {
    vec3 n = vec3(xy * 2.0 - 1.0, 0.0);
    n.z = sqrt(max(1.0 - dot(n.xy, n.xy), 0.0));
    return n;
}

#ifdef STAGE_FRAG
// Normal mapping without stored tangents: cotangent frame from derivatives.
vec3 perturbNormal(vec3 N, vec3 p, vec2 uv, vec3 tangentNormal) {
    vec3 dp1 = dFdx(p), dp2 = dFdy(p);
    vec2 duv1 = dFdx(uv), duv2 = dFdy(uv);
    vec3 dp2perp = cross(dp2, N), dp1perp = cross(N, dp1);
    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float invmax = inversesqrt(max(max(dot(T, T), dot(B, B)), 1e-12));
    return normalize(mat3(T * invmax, B * invmax, N) * tangentNormal);
}
#endif

vec3 triplanarWeights(vec3 n) {
    vec3 w = pow(abs(n), vec3(4.0));
    return w / (w.x + w.y + w.z);
}

vec3 shade(vec3 albedo, vec3 n, vec3 worldPos, float roughness, float translucency) {
    vec3 l = U.sunDir.xyz;
    vec3 v = normalize(U.camPos.xyz - worldPos);
    float sh = shadowAt(worldPos, n) * cloudShadow(worldPos);
    float ndl = dot(n, l);
    float diffuse = max(ndl, 0.0) + translucency * max(-ndl, 0.0) * 0.8;
    vec3 h = normalize(l + v);
    float specPow = mix(64.0, 4.0, roughness);
    float spec = pow(max(dot(n, h), 0.0), specPow) * (1.0 - roughness) * 0.4;
    // Light passing through thin petals/leaves towards the viewer.
    float backlit = translucency * pow(max(dot(-v, l), 0.0), 4.0) * 0.9;
    vec3 direct = U.sunColor.rgb * sh * (albedo * (diffuse + backlit) + spec);
    return direct + albedo * skyAmbient(n);
}

#ifdef STAGE_FRAG
void clipReflection(vec3 worldPos) {
    if (P.pass == 1 && worldPos.y < 0.0) discard;
}
#endif
