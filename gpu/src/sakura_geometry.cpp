#include "sakura_geometry.hpp"

#include <cmath>

namespace insgpu {
namespace {

constexpr float kPi = 3.14159265f;

// ---- noise identical to common.glsl ----
uint32_t pcg(uint32_t v) {
    uint32_t state = v * 747796405u + 2891336453u;
    uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}
float hash1(uint32_t v) { return static_cast<float>(pcg(v)) * (1.0f / 4294967295.0f); }
float hash2i(int x, int y) {
    return hash1(static_cast<uint32_t>(x) * 1597334677u ^ static_cast<uint32_t>(y) * 3812015801u ^ 0x9E3779B9u);
}
float mixf(float a, float b, float t) { return a + (b - a) * t; }
float smoothstepf(float e0, float e1, float x) {
    float t = (x - e0) / (e1 - e0);
    t = t < 0.f ? 0.f : (t > 1.f ? 1.f : t);
    return t * t * (3.f - 2.f * t);
}
float vnoise(float px, float py) {
    const float fx0 = std::floor(px), fy0 = std::floor(py);
    const int ix = static_cast<int>(fx0), iy = static_cast<int>(fy0);
    const float fx = px - fx0, fy = py - fy0;
    const float ux = fx * fx * (3.f - 2.f * fx), uy = fy * fy * (3.f - 2.f * fy);
    const float a = hash2i(ix, iy), b = hash2i(ix + 1, iy), c = hash2i(ix, iy + 1), d = hash2i(ix + 1, iy + 1);
    return mixf(mixf(a, b, ux), mixf(c, d, ux), uy);
}
float fbm(float px, float py) {
    float sum = 0.f, amp = 0.5f;
    for (int i = 0; i < 5; ++i) {
        sum += amp * vnoise(px, py);
        px = px * 2.03f + 17.1f;
        py = py * 2.03f + 9.7f;
        amp *= 0.5f;
    }
    return sum;
}

struct V3 {
    float x, y, z;
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float length(V3 a) { return std::sqrt(dot(a, a)); }
V3 normalize(V3 a) {
    const float l = length(a);
    return l > 1e-8f ? a * (1.f / l) : V3{0, 1, 0};
}

// Small deterministic RNG for scene layout.
struct Rng {
    uint32_t state;
    float next() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<float>(state) * (1.0f / 4294967296.0f);
    }
    float range(float a, float b) { return a + (b - a) * next(); }
    V3 unit() {
        const float z = range(-1.f, 1.f), a = range(0.f, 2.f * kPi), r = std::sqrt(1.f - z * z);
        return {r * std::cos(a), z, r * std::sin(a)};
    }
};

void perpendiculars(V3 n, V3& a, V3& b) {
    const V3 helper = std::fabs(n.y) < 0.95f ? V3{0, 1, 0} : V3{1, 0, 0};
    a = normalize(cross(helper, n));
    b = cross(n, a);
}

void push_vertex(SceneGeometry& g, V3 p, V3 n, float u, float v, float material) {
    g.meshVertices.push_back({{p.x, p.y, p.z}, {n.x, n.y, n.z}, {u, v}, material});
}

// Tapered tube between two rings.
void add_tube(SceneGeometry& g, V3 a, V3 b, float ra, float rb, float v0, float v1, int sides) {
    const V3 axis = normalize(b - a);
    V3 px, py;
    perpendiculars(axis, px, py);
    const uint32_t base = static_cast<uint32_t>(g.meshVertices.size());
    for (int ring = 0; ring < 2; ++ring) {
        const V3 c = ring ? b : a;
        const float r = ring ? rb : ra;
        for (int s = 0; s <= sides; ++s) {
            const float ang = 2.f * kPi * static_cast<float>(s) / static_cast<float>(sides);
            const V3 n = px * std::cos(ang) + py * std::sin(ang);
            push_vertex(g, c + n * r, n, static_cast<float>(s) / static_cast<float>(sides), ring ? v1 : v0, 0.f);
        }
    }
    const uint32_t row = static_cast<uint32_t>(sides + 1);
    for (uint32_t s = 0; s < static_cast<uint32_t>(sides); ++s) {
        const uint32_t i0 = base + s, i1 = base + s + 1, i2 = base + row + s, i3 = base + row + s + 1;
        g.meshIndices.insert(g.meshIndices.end(), {i0, i2, i1, i1, i2, i3});
    }
}

void add_box(SceneGeometry& g, V3 c, V3 half, float material) {
    const V3 normals[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (const V3& n : normals) {
        V3 u, v;
        perpendiculars(n, u, v);
        const uint32_t base = static_cast<uint32_t>(g.meshVertices.size());
        const V3 hu = {u.x * half.x, u.y * half.y, u.z * half.z};
        const V3 hv = {v.x * half.x, v.y * half.y, v.z * half.z};
        const V3 center = c + V3{n.x * half.x, n.y * half.y, n.z * half.z};
        const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
        for (const auto& k : corners)
            push_vertex(g, center + hu * k[0] + hv * k[1], n, k[0] * 0.5f + 0.5f, k[1] * 0.5f + 0.5f, material);
        g.meshIndices.insert(g.meshIndices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }
}

// Frustum of a regular polygon (cylinder when r0 == r1, pyramid roof when r1 ~ 0).
void add_frustum(SceneGeometry& g, V3 bottom, float height, float r0, float r1, int sides, float material) {
    const uint32_t base = static_cast<uint32_t>(g.meshVertices.size());
    const float slope = (r0 - r1) / height;
    for (int s = 0; s < sides; ++s) {
        const float a0 = 2.f * kPi * s / sides, a1 = 2.f * kPi * (s + 1) / sides;
        const float am = 0.5f * (a0 + a1);
        const V3 n = normalize({std::cos(am), slope, std::sin(am)});
        const uint32_t b = static_cast<uint32_t>(g.meshVertices.size());
        push_vertex(g, bottom + V3{std::cos(a0) * r0, 0, std::sin(a0) * r0}, n, 0, 0, material);
        push_vertex(g, bottom + V3{std::cos(a1) * r0, 0, std::sin(a1) * r0}, n, 1, 0, material);
        push_vertex(g, bottom + V3{std::cos(a1) * r1, height, std::sin(a1) * r1}, n, 1, 1, material);
        push_vertex(g, bottom + V3{std::cos(a0) * r1, height, std::sin(a0) * r1}, n, 0, 1, material);
        g.meshIndices.insert(g.meshIndices.end(), {b, b + 2, b + 1, b, b + 3, b + 2});
    }
    // Caps.
    for (int cap = 0; cap < 2; ++cap) {
        const float r = cap ? r1 : r0;
        if (r < 1e-3f) continue;
        const V3 n = {0, cap ? 1.f : -1.f, 0};
        const V3 c = bottom + V3{0, cap ? height : 0.f, 0};
        const uint32_t center = static_cast<uint32_t>(g.meshVertices.size());
        push_vertex(g, c, n, 0.5f, 0.5f, material);
        for (int s = 0; s <= sides; ++s) {
            const float a = 2.f * kPi * s / sides;
            push_vertex(g, c + V3{std::cos(a) * r, 0, std::sin(a) * r}, n, 0, 0, material);
        }
        for (int s = 0; s < sides; ++s) {
            const uint32_t i0 = center + 1 + s, i1 = center + 2 + s;
            if (cap) g.meshIndices.insert(g.meshIndices.end(), {center, i1, i0});
            else g.meshIndices.insert(g.meshIndices.end(), {center, i0, i1});
        }
    }
    (void)base;
}

void add_rock(SceneGeometry& g, V3 c, float radius, float squash, uint32_t seed) {
    const int rings = 8, sides = 12;
    const uint32_t base = static_cast<uint32_t>(g.meshVertices.size());
    for (int r = 0; r <= rings; ++r) {
        const float phi = kPi * r / rings;
        for (int s = 0; s <= sides; ++s) {
            const float th = 2.f * kPi * s / sides;
            V3 n = {std::sin(phi) * std::cos(th), std::cos(phi), std::sin(phi) * std::sin(th)};
            const float bump = 0.75f + 0.5f * hash1(seed + static_cast<uint32_t>((r % rings) * 31 + (s % sides)));
            const V3 p = c + V3{n.x * radius * bump, n.y * radius * squash * bump, n.z * radius * bump};
            push_vertex(g, p, n, static_cast<float>(s) / sides, static_cast<float>(r) / rings, 1.f);
        }
    }
    for (int r = 0; r < rings; ++r)
        for (int s = 0; s < sides; ++s) {
            const uint32_t i0 = base + r * (sides + 1) + s, i1 = i0 + 1, i2 = i0 + (sides + 1), i3 = i2 + 1;
            g.meshIndices.insert(g.meshIndices.end(), {i0, i1, i2, i1, i3, i2});
        }
}

struct TreeBuilder {
    SceneGeometry& g;
    Rng rng;

    void blossom_cluster(V3 at, V3 outward, int count, float spread) {
        // Fewer, larger flowers: same canopy coverage at under a third of the overdraw.
        count = count / 4;
        for (int i = 0; i < count; ++i) {
            V3 offset = rng.unit() * (spread * std::cbrt(rng.next()));
            offset.y = offset.y * 0.6f + spread * 0.15f;
            const V3 p = at + offset;
            const V3 n = normalize(outward * 0.6f + normalize(offset) * 0.6f + rng.unit() * 0.6f + V3{0, 0.35f, 0});
            const float scale = rng.range(0.16f, 0.24f);
            const float deep = rng.next();
            g.blossoms.push_back({{p.x, p.y, p.z, scale},
                                  {n.x, n.y, n.z, rng.range(0.f, 2.f * kPi)},
                                  {1.f, 0.92f - deep * 0.10f, 0.95f - deep * 0.06f, 1.f}});
        }
    }

    // A branch is drawn as several slightly bent tube sections.
    void branch(V3 start, V3 dir, float len, float radius, int depth, float v) {
        const int sections = depth < 2 ? 4 : (depth < 4 ? 3 : 2);
        V3 p = start;
        V3 d = dir;
        const float endRadius = radius * 0.68f;
        for (int s = 0; s < sections; ++s) {
            const float t0 = static_cast<float>(s) / sections, t1 = static_cast<float>(s + 1) / sections;
            d = normalize(d + rng.unit() * 0.18f + V3{0, depth >= 3 ? -0.05f : 0.02f, 0});
            const float segLen = len / sections;
            const V3 q = p + d * segLen;
            const float r0 = mixf(radius, endRadius, t0), r1 = mixf(radius, endRadius, t1);
            add_tube(g, p, q, r0, r1, v, v + segLen / (2.f * kPi * std::fmax(radius, 0.05f)), depth < 3 ? 8 : (depth < 5 ? 5 : 4));
            v += segLen / (2.f * kPi * std::fmax(radius, 0.05f));
            if (depth >= 4) {
                const V3 out = normalize(V3{q.x - g.treeBase[0], 0.3f, q.z - g.treeBase[2]});
                blossom_cluster(q, out, depth >= 6 ? 46 : 26, depth >= 6 ? 0.6f : 0.5f);
            }
            p = q;
        }
        if (depth >= 7 || endRadius < 0.02f) {
            const V3 out = normalize(V3{p.x - g.treeBase[0], 0.4f, p.z - g.treeBase[2]});
            blossom_cluster(p, out, 80, 0.85f);
            return;
        }
        const int children = depth == 0 ? 3 : (rng.next() < 0.55f ? 2 : 3);
        V3 a, b;
        perpendiculars(d, a, b);
        const float base = rng.range(0.f, 2.f * kPi);
        for (int c = 0; c < children; ++c) {
            const float ang = base + 2.f * kPi * c / children + rng.range(-0.4f, 0.4f);
            const float tilt = depth == 0 ? rng.range(0.55f, 0.8f) : rng.range(0.35f, 0.7f);
            V3 nd = normalize(d * std::cos(tilt) + (a * std::cos(ang) + b * std::sin(ang)) * std::sin(tilt));
            // Sakura canopies spread wide: push limbs outward and let them droop with depth.
            const V3 radial = normalize(V3{p.x - g.treeBase[0] + nd.x, 0, p.z - g.treeBase[2] + nd.z});
            nd = normalize(nd + radial * (0.25f + 0.05f * depth) + V3{0, -0.04f * depth, 0});
            branch(p, nd, len * rng.range(0.70f, 0.82f), endRadius * rng.range(0.85f, 1.0f), depth + 1, v);
        }
    }
};

} // namespace

float terrain_height(float x, float z) {
    const float r = std::sqrt(x * x + z * z);
    const float hill = 3.2f * std::exp(-(x * x + z * z) / (2.f * 18.f * 18.f));
    const float rolling = (fbm(x * 0.035f, z * 0.035f) - 0.5f) * 4.f * (0.6f + 0.4f * smoothstepf(10.f, 40.f, r));
    const float dx = x - 16.f, dz = z - 9.f;
    const float pond = -3.4f * std::exp(-(dx * dx + dz * dz) / (2.f * 7.f * 7.f));
    const float far = smoothstepf(55.f, 110.f, r) * (8.f + fbm(x * 0.02f, z * 0.02f) * 18.f);
    return hill + rolling + pond + far - 0.4f;
}

SceneGeometry build_sakura_scene(uint32_t grassCandidates) {
    SceneGeometry g;

    // Terrain grid.
    const int n = 160;
    const float extent = 130.f;
    const float step = 2.f * extent / n;
    g.terrainVertices.reserve(static_cast<size_t>((n + 1) * (n + 1)));
    for (int j = 0; j <= n; ++j)
        for (int i = 0; i <= n; ++i) {
            const float x = -extent + i * step, z = -extent + j * step;
            const float h = terrain_height(x, z);
            const float hx = terrain_height(x + 0.25f, z) - terrain_height(x - 0.25f, z);
            const float hz = terrain_height(x, z + 0.25f) - terrain_height(x, z - 0.25f);
            const V3 nrm = normalize({-hx / 0.5f, 1.f, -hz / 0.5f});
            g.terrainVertices.push_back({{x, h, z}, {nrm.x, nrm.y, nrm.z}});
        }
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            const uint32_t i0 = j * (n + 1) + i, i1 = i0 + 1, i2 = i0 + (n + 1), i3 = i2 + 1;
            g.terrainIndices.insert(g.terrainIndices.end(), {i0, i2, i1, i1, i2, i3});
        }

    // The sakura tree on the hilltop.
    const float baseY = terrain_height(0.f, 0.f) - 0.3f;
    g.treeBase[0] = 0.f;
    g.treeBase[1] = baseY;
    g.treeBase[2] = 0.f;
    TreeBuilder tree{g, Rng{0x5A4B7A11u}};
    tree.branch({0.f, baseY, 0.f}, normalize({0.08f, 1.f, -0.05f}), 3.4f, 0.48f, 0, 0.f);

    // Stone lantern (tōrō) on the pond bank, between the tree and the water.
    V3 lantern = {9.5f, 0.f, 5.2f};
    for (float t = 0.f; t < 1.f; t += 0.02f) {
        const float x = 16.f * (1.f - t) + 0.f * t, z = 9.f * (1.f - t) + 0.f * t;
        if (terrain_height(x, z) > 0.45f) {
            lantern = {x - 1.2f, terrain_height(x - 1.2f, z - 0.6f), z - 0.6f};
            break;
        }
    }
    const V3 L = lantern;
    add_frustum(g, L + V3{0, -0.2f, 0}, 0.35f, 0.75f, 0.65f, 6, 1.f);         // foot
    add_frustum(g, L + V3{0, 0.15f, 0}, 1.1f, 0.22f, 0.2f, 8, 1.f);           // pillar
    add_frustum(g, L + V3{0, 1.25f, 0}, 0.22f, 0.62f, 0.55f, 6, 1.f);         // platform
    add_box(g, L + V3{0, 1.72f, 0}, {0.36f, 0.26f, 0.36f}, 2.f);               // light box
    for (int c = 0; c < 4; ++c) {                                              // stone corner posts
        const float sx = (c & 1) ? 0.38f : -0.38f, sz = (c & 2) ? 0.38f : -0.38f;
        add_box(g, L + V3{sx, 1.72f, sz}, {0.07f, 0.27f, 0.07f}, 1.f);
    }
    add_frustum(g, L + V3{0, 1.99f, 0}, 0.45f, 0.95f, 0.08f, 6, 1.f);         // roof
    add_frustum(g, L + V3{0, 2.44f, 0}, 0.18f, 0.1f, 0.02f, 8, 1.f);          // finial

    // Rocks along the shore.
    Rng rocks{0xC0FFEEu};
    for (int i = 0; i < 9; ++i) {
        const float ang = rocks.range(0.f, 2.f * kPi);
        const float rad = rocks.range(6.0f, 9.0f);
        const float x = 16.f + std::cos(ang) * rad, z = 9.f + std::sin(ang) * rad;
        add_rock(g, {x, terrain_height(x, z) - 0.1f, z}, rocks.range(0.35f, 0.9f), rocks.range(0.45f, 0.7f),
                 static_cast<uint32_t>(i) * 977u);
    }

    // Meadow: denser towards the tree (sqrt radius), none under water or in the trunk.
    Rng meadow{0x6A55u};
    g.grass.reserve(grassCandidates);
    for (uint32_t i = 0; i < grassCandidates; ++i) {
        const float ang = meadow.range(0.f, 2.f * kPi);
        const float rad = std::sqrt(meadow.next()) * 52.f;
        const float x = std::cos(ang) * rad, z = std::sin(ang) * rad;
        const float height = meadow.range(0.16f, 0.42f);
        const float facing = meadow.range(0.f, 2.f * kPi);
        const float shade = meadow.next();
        const float ground = terrain_height(x, z);
        if (ground < 0.25f || rad < 1.2f) continue;
        g.grass.push_back({{x, ground, z, height}, {facing, shade, 0.f, 0.f}});
    }
    return g;
}

} // namespace insgpu
