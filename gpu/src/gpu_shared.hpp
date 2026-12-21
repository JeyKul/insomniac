// Shared by the Vulkan and OpenGL GPU backends: everything that defines what
// is measured (tests, sizes, scene animation, references) lives here, so both
// APIs run the same workloads. Included once per backend inside
// namespace insgpu { namespace { ... } }.
//
// Needs: <algorithm> <atomic> <chrono> <cmath> <cstring> <stdexcept> <string>
// <vector>, <zlib.h>, "sakura_geometry.hpp" and "gpu_backends.hpp".

using Clock = std::chrono::steady_clock;

struct GpuError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Texture pack written by tools/pack_textures.py (see that file for the layout).
struct PackedTexture {
    std::string name;
    uint32_t width, height, mips, channels;
    std::vector<std::vector<uint8_t>> levels;  // expanded to 4 (colour) or 2 (normal) channels
};

std::vector<PackedTexture> load_texture_pack() {
    const unsigned char* p = ins_sakura_pack;
    if (ins_sakura_pack_size < 12 || std::memcmp(p, "INSPACK1", 8) != 0) throw GpuError("texture pack corrupt");
    uint32_t count;
    std::memcpy(&count, p + 8, 4);
    size_t offset = 12;
    std::vector<PackedTexture> textures(count);
    size_t rawTotal = 0;
    for (auto& t : textures) {
        char name[17] = {};
        std::memcpy(name, p + offset, 16);
        uint32_t fields[4];
        std::memcpy(fields, p + offset + 16, 16);
        offset += 32;
        t.name = name;
        t.width = fields[0];
        t.height = fields[1];
        t.mips = fields[2];
        t.channels = fields[3];
        for (uint32_t m = 0, w = t.width, h = t.height; m < t.mips; ++m, w = std::max(1u, w / 2), h = std::max(1u, h / 2))
            rawTotal += static_cast<size_t>(w) * h * t.channels;
    }
    std::vector<uint8_t> raw(rawTotal);
    uLongf rawLen = static_cast<uLongf>(rawTotal);
    if (uncompress(raw.data(), &rawLen, p + offset, static_cast<uLong>(ins_sakura_pack_size - offset)) != Z_OK || rawLen != rawTotal)
        throw GpuError("texture pack decompression failed");
    size_t cursor = 0;
    for (auto& t : textures) {
        for (uint32_t m = 0, w = t.width, h = t.height; m < t.mips; ++m, w = std::max(1u, w / 2), h = std::max(1u, h / 2)) {
            const size_t px = static_cast<size_t>(w) * h;
            std::vector<uint8_t> level(px * (t.channels == 3 ? 4 : 2));
            for (size_t i = 0; i < px; ++i) {
                if (t.channels == 3) {
                    level[i * 4 + 0] = raw[cursor + i * 3 + 0];
                    level[i * 4 + 1] = raw[cursor + i * 3 + 1];
                    level[i * 4 + 2] = raw[cursor + i * 3 + 2];
                    level[i * 4 + 3] = 255;
                } else {
                    level[i * 2 + 0] = raw[cursor + i * 2 + 0];
                    level[i * 2 + 1] = raw[cursor + i * 2 + 1];
                }
            }
            cursor += px * t.channels;
            t.levels.push_back(std::move(level));
        }
    }
    return textures;
}


std::string json_escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        if (static_cast<unsigned char>(c) >= 0x20) out += c;
    }
    return out;
}

// ---------------------------------------------------------------- math

struct Mat4 {
    float m[16];  // column-major
};

Mat4 mul(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row) {
            float s = 0;
            for (int k = 0; k < 4; ++k) s += a.m[k * 4 + row] * b.m[c * 4 + k];
            r.m[c * 4 + row] = s;
        }
    return r;
}

Mat4 identity() {
    Mat4 r{};
    r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1;
    return r;
}

Mat4 inverse(const Mat4& mat) {
    const float* m = mat.m;
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    det = det != 0.f ? 1.f / det : 0.f;
    Mat4 r;
    for (int i = 0; i < 16; ++i) r.m[i] = inv[i] * det;
    return r;
}

struct Vec3 {
    float x, y, z;
};
Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 cross3(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 norm3(Vec3 a) {
    const float l = std::sqrt(dot3(a, a));
    return {a.x / l, a.y / l, a.z / l};
}

Mat4 look_at(Vec3 eye, Vec3 target, Vec3 up) {
    const Vec3 f = norm3(sub(target, eye));
    const Vec3 s = norm3(cross3(f, up));
    const Vec3 u = cross3(s, f);
    Mat4 r = identity();
    r.m[0] = s.x; r.m[4] = s.y; r.m[8] = s.z;
    r.m[1] = u.x; r.m[5] = u.y; r.m[9] = u.z;
    r.m[2] = -f.x; r.m[6] = -f.y; r.m[10] = -f.z;
    r.m[12] = -dot3(s, eye);
    r.m[13] = -dot3(u, eye);
    r.m[14] = dot3(f, eye);
    return r;
}

// Vulkan clip space: y down, depth 0..1. The OpenGL backend uses the same
// matrices; its translated vertex shaders remap depth (see compile_shaders_gl.py).
Mat4 perspective(float fovy, float aspect, float zn, float zf) {
    const float f = 1.f / std::tan(fovy * 0.5f);
    Mat4 r{};
    r.m[0] = f / aspect;
    r.m[5] = -f;
    r.m[10] = zf / (zn - zf);
    r.m[11] = -1.f;
    r.m[14] = zn * zf / (zn - zf);
    return r;
}

Mat4 ortho(float l, float rr, float b, float t, float zn, float zf) {
    Mat4 r = identity();
    r.m[0] = 2.f / (rr - l);
    r.m[5] = 2.f / (t - b);
    r.m[10] = -1.f / (zf - zn);
    r.m[12] = -(rr + l) / (rr - l);
    r.m[13] = -(t + b) / (t - b);
    r.m[14] = -zn / (zf - zn);
    return r;
}

struct SceneUniforms {
    Mat4 viewProj;
    Mat4 invViewProj;
    Mat4 lightViewProj;
    float camPos[4];
    float sunDir[4];
    float sunColor[4];
    float misc[4];
    float screen[4];
};

// ---------------------------------------------------------------- scene

constexpr uint32_t kShadowSize = 2048;
constexpr int kBloomLevels = 6;
constexpr uint32_t kPetalCount = 6000;
constexpr uint32_t kGrassCandidates = 110000;
constexpr int kDumpFrame = 300;
// Camera path and animation loop: 600 frames (10 s of scene time).
constexpr int kLoopFrames = 600;
constexpr int kStamps = 7;
constexpr const char* kPassNames[kStamps - 1] = {"shadow", "reflection", "main", "sunShafts", "bloom", "composite"};

// Camera, sun and shadow matrices for one scene frame. reflection: the
// mirrored camera for the pond's planar reflection pass.
SceneUniforms scene_uniforms(float treeBaseY, uint32_t width, uint32_t height, double sceneFrame, bool reflection) {
    const float time = static_cast<float>(sceneFrame / 60.0);
    const float loop = static_cast<float>(std::fmod(sceneFrame, static_cast<double>(kLoopFrames)) / kLoopFrames);
    const float ang = 0.6f + loop * 2.f * 3.14159265f;
    // Orbit a point between the tree and the pond so both stay in frame.
    const float radius = 13.5f + 2.5f * std::sin(loop * 4.f * 3.14159265f);
    const float base = treeBaseY;
    const Vec3 center = {3.f, 0.f, 2.f};
    const Vec3 eye = {center.x + std::cos(ang) * radius, base + 3.0f + 1.3f * std::sin(loop * 2.f * 3.14159265f + 1.f),
                      center.z + std::sin(ang) * radius};
    const Vec3 target = {1.8f, base + 4.4f, 1.2f};
    const Mat4 view = look_at(eye, target, {0, 1, 0});
    const Mat4 proj = perspective(0.85f, static_cast<float>(width) / static_cast<float>(height), 0.1f, 600.f);
    Mat4 mirror = identity();
    mirror.m[5] = -1.f;  // reflect across the water plane y = 0

    const Vec3 sun = norm3({-0.55f, 0.24f, -0.80f});
    const Vec3 lightCenter = {2.f, base + 3.f, 2.f};
    const Mat4 lightView = look_at({lightCenter.x + sun.x * 80.f, lightCenter.y + sun.y * 80.f, lightCenter.z + sun.z * 80.f},
                                   lightCenter, {0, 1, 0});
    const Mat4 lightProj = ortho(-34.f, 34.f, -34.f, 34.f, 1.f, 200.f);

    SceneUniforms u{};
    u.viewProj = reflection ? mul(proj, mul(view, mirror)) : mul(proj, view);
    u.invViewProj = inverse(u.viewProj);
    u.lightViewProj = mul(lightProj, lightView);
    u.camPos[0] = eye.x;
    u.camPos[1] = reflection ? -eye.y : eye.y;
    u.camPos[2] = eye.z;
    u.sunDir[0] = sun.x;
    u.sunDir[1] = sun.y;
    u.sunDir[2] = sun.z;
    u.sunColor[0] = 3.1f;
    u.sunColor[1] = 2.2f;
    u.sunColor[2] = 1.45f;
    u.misc[0] = time;
    u.misc[1] = static_cast<float>(sceneFrame);
    u.misc[2] = reflection ? 1.f : 0.f;
    u.screen[0] = static_cast<float>(width);
    u.screen[1] = static_cast<float>(height);
    u.screen[2] = 1.f / static_cast<float>(width);
    u.screen[3] = 1.f / static_cast<float>(height);
    return u;
}

// Offscreen frames sample the animation loop with a golden-ratio sequence:
// after any number of frames the camera positions are spread evenly over the
// loop, so a slow GPU (few frames) and a fast GPU (many frames) measure the
// same average scene cost. Onscreen plays the loop smoothly instead, at 30
// scene frames per second independent of frame rate, so one loop is 20 s.
double scene_frame_for(uint64_t n, bool onscreen, double elapsedSeconds) {
    if (onscreen) return elapsedSeconds * 30.0;  // half speed: one calm 20 s flight
    const double golden = 0.6180339887498949;
    const double f = std::fmod(static_cast<double>(n) * golden, 1.0);
    return std::floor(f * kLoopFrames);
}

void clamp_scene_args(int& width, int& height, int& warmupMs, int& durationMs) {
    width = std::max(64, std::min(7680, width)) & ~1;
    height = std::max(64, std::min(4320, height)) & ~1;
    warmupMs = std::max(0, std::min(10000, warmupMs));
    durationMs = std::max(1000, std::min(120000, durationMs));
}

// ---------------------------------------------------------------- synthetic tests

enum GpuTest { kTestGeometry = 0, kTestTexture, kTestShaderMath, kTestCompute, kTestBandwidth, kTestScene, kTestCount };

struct GpuTestInfo {
    const char* id;
    const char* name;
    const char* unit;
};

const GpuTestInfo kGpuTests[kTestCount] = {
    {"geometry", "Geometry", "triangles/s"},
    {"texture", "Texture & fill", "texels/s"},
    {"shader", "Shader math", "pixels/s"},
    {"compute", "Compute", "interactions/s"},
    {"bandwidth", "Bandwidth", "bytes/s"},
    {"scene", "Sakura scene", "frames/s"},
};

constexpr uint32_t kTestWidth = 1920, kTestHeight = 1080;
constexpr uint32_t kGeometryInstances = 256;
constexpr uint32_t kTextureLayersPerPass = 16;
constexpr uint32_t kBodies = 8192;
// Two 4K RGBA16F targets, 133 MB together: larger than any GPU cache (the
// RX 6000 Infinity Cache is 96-128 MB), so this measures memory, not cache.
constexpr uint32_t kBlurWidth = 3840, kBlurHeight = 2160;
// Each test repeats one fixed unit of GPU work (an "iteration"). Iterations
// are batched so one submit takes about 8 ms on the device being measured: a
// fast GPU stays busy, and a slow one never gets a long submit that a driver
// watchdog could mistake for a hang.
constexpr double kBatchTargetMs = 8.0;
constexpr uint32_t kMaxBatch = 4096;
// The scene colour maps sampled by the texture test.
const char* const kTextureTestMaps[4] = {"bark_c", "grass_c", "rock_c", "mud_c"};
// Scene texture slots (shader bindings 3..10).
const char* const kSceneTextureOrder[8] = {"bark_c", "bark_n", "grass_c", "grass_n", "rock_c", "rock_n", "mud_c", "mud_n"};

// Geometry test mesh: icosphere, 4 subdivisions (2562 vertices, 5120
// triangles), bumped so it is not a perfect sphere. 6 floats per vertex:
// position, normal.
void build_test_icosphere(std::vector<float>& verts, std::vector<uint32_t>& idx) {
    std::vector<Vec3> v;
    const float t = (1.f + std::sqrt(5.f)) / 2.f;
    for (Vec3 p : {Vec3{-1, t, 0}, Vec3{1, t, 0}, Vec3{-1, -t, 0}, Vec3{1, -t, 0}, Vec3{0, -1, t}, Vec3{0, 1, t},
                   Vec3{0, -1, -t}, Vec3{0, 1, -t}, Vec3{t, 0, -1}, Vec3{t, 0, 1}, Vec3{-t, 0, -1}, Vec3{-t, 0, 1}})
        v.push_back(norm3(p));
    idx = {0, 11, 5, 0, 5, 1, 0, 1, 7, 0, 7, 10, 0, 10, 11, 1, 5, 9, 5, 11, 4, 11, 10, 2, 10, 7, 6, 7, 1, 8,
           3, 9, 4, 3, 4, 2, 3, 2, 6, 3, 6, 8, 3, 8, 9, 4, 9, 5, 2, 4, 11, 6, 2, 10, 8, 6, 7, 9, 8, 1};
    for (int level = 0; level < 4; ++level) {
        std::vector<uint32_t> next;
        std::vector<std::pair<uint64_t, uint32_t>> cache;
        auto mid = [&](uint32_t a, uint32_t b) {
            const uint64_t key = (static_cast<uint64_t>(std::min(a, b)) << 32) | std::max(a, b);
            for (const auto& c : cache)
                if (c.first == key) return c.second;
            const Vec3 m = norm3({(v[a].x + v[b].x) * .5f, (v[a].y + v[b].y) * .5f, (v[a].z + v[b].z) * .5f});
            v.push_back(m);
            cache.push_back({key, static_cast<uint32_t>(v.size() - 1)});
            return static_cast<uint32_t>(v.size() - 1);
        };
        for (size_t i = 0; i < idx.size(); i += 3) {
            const uint32_t a = idx[i], b = idx[i + 1], c = idx[i + 2];
            const uint32_t ab = mid(a, b), bc = mid(b, c), ca = mid(c, a);
            next.insert(next.end(), {a, ab, ca, b, bc, ab, c, ca, bc, ab, bc, ca});
        }
        idx.swap(next);
    }
    verts.clear();
    for (const Vec3& p : v) {
        const float bump = 1.f + 0.08f * std::sin(p.x * 9.f) * std::sin(p.y * 7.f) * std::sin(p.z * 8.f);
        verts.insert(verts.end(), {p.x * bump, p.y * bump, p.z * bump, p.x, p.y, p.z});
    }
}

// Compute test start: a cold disc of bodies, fixed seed. vec4 position+mass, vec4 velocity.
void build_test_bodies(std::vector<float>& pos, std::vector<float>& vel) {
    pos.assign(kBodies * 4, 0.f);
    vel.assign(kBodies * 4, 0.f);
    uint32_t seed = 12345u;
    auto rnd = [&]() {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / 16777216.f;
    };
    for (uint32_t i = 0; i < kBodies; ++i) {
        const float r = 2.f + 18.f * std::sqrt(rnd()), a = rnd() * 6.2831853f;
        pos[i * 4 + 0] = std::cos(a) * r;
        pos[i * 4 + 1] = (rnd() - 0.5f) * 1.5f;
        pos[i * 4 + 2] = std::sin(a) * r;
        pos[i * 4 + 3] = (0.5f + rnd()) * (4000.f / kBodies);  // mass
        const float speed = 0.2f * std::sqrt(1.f / r);
        vel[i * 4 + 0] = -std::sin(a) * speed;
        vel[i * 4 + 2] = std::cos(a) * speed;
    }
}

// Per-iteration push constants, identical on both APIs.
inline float geometry_time(uint64_t n) { return static_cast<float>(n % 4096) * 0.02f; }
inline void texture_offset(uint64_t n, float out[2]) {
    const double k = static_cast<double>(n % 100003);
    out[0] = static_cast<float>(std::fmod(k * 0.6180339887, 1.0));
    out[1] = static_cast<float>(std::fmod(k * 0.3819660113, 1.0));
}
inline float raymarch_time(uint64_t n) { return static_cast<float>(n % 600) * (1.f / 30.f); }

std::string geometry_detail(uint32_t trianglesPerMesh) {
    return "{\"trianglesPerMesh\":" + std::to_string(trianglesPerMesh) + ",\"instancesPerDraw\":" +
           std::to_string(kGeometryInstances) + ",\"width\":" + std::to_string(kTestWidth) + ",\"height\":" +
           std::to_string(kTestHeight) + "}";
}
std::string texture_detail() {
    return "{\"samplesPerPixel\":4,\"layersPerPass\":" + std::to_string(kTextureLayersPerPass) +
           ",\"width\":" + std::to_string(kTestWidth) + ",\"height\":" + std::to_string(kTestHeight) + "}";
}
std::string shader_detail() {
    return "{\"marchSteps\":64,\"shadowSteps\":12,\"width\":" + std::to_string(kTestWidth) + ",\"height\":" +
           std::to_string(kTestHeight) + "}";
}
std::string compute_detail() { return "{\"bodies\":" + std::to_string(kBodies) + ",\"workgroup\":256}"; }
std::string bandwidth_detail() {
    return "{\"width\":" + std::to_string(kBlurWidth) + ",\"height\":" + std::to_string(kBlurHeight) +
           ",\"format\":\"RGBA16F\",\"passesPerIteration\":2,\"taps\":9}";
}

// Batched measurement loop shared by both APIs. submit(n) queues n
// iterations and keeps at most two batches in flight; wait_all() drains.
struct SyntheticTiming {
    uint64_t iterations = 0;
    double seconds = 0.0;
    uint32_t batch = 1;
};

template <class Submit, class WaitAll>
SyntheticTiming time_synthetic(int warmupMs, int durationMs, Submit&& submit, WaitAll&& wait_all) {
    SyntheticTiming r;
    auto ms_since = [](Clock::time_point t0) { return std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); };
    const double totalMs = warmupMs + durationMs;
    const auto runStart = Clock::now();
    uint64_t issued = 0;
    auto queue = [&](uint32_t n) {
        submit(n, issued);
        issued += n;
    };
    // Calibrate: one batch at a time, doubling until a batch takes 2 ms.
    uint32_t batch = 1;
    for (;;) {
        const auto t0 = Clock::now();
        queue(batch);
        wait_all();
        const double ms = ms_since(t0);
        if (ms >= 2.0 || batch >= kMaxBatch || g_cancel) {
            batch = static_cast<uint32_t>(std::max(1.0, std::min<double>(kMaxBatch, batch * kBatchTargetMs / std::max(ms, 0.01))));
            break;
        }
        batch *= 2;
    }
    // Warm-up (clocks ramp up here); then size batches from its rate.
    const auto warmStart = Clock::now();
    const uint64_t warmIssued = issued;
    while (!g_cancel && ms_since(warmStart) < warmupMs) {
        queue(batch);
        g_progress = static_cast<int>(1000.0 * std::min(1.0, ms_since(runStart) / totalMs));
    }
    wait_all();
    const double warmMs = ms_since(warmStart);
    if (warmupMs > 0 && warmMs > 0.0 && issued > warmIssued) {
        const double perMs = static_cast<double>(issued - warmIssued) / warmMs;
        batch = static_cast<uint32_t>(std::max(1.0, std::min<double>(kMaxBatch, perMs * kBatchTargetMs)));
    }
    // Measure: two batches in flight, so the GPU never idles between them.
    const auto start = Clock::now();
    while (!g_cancel && ms_since(start) < durationMs) {
        queue(batch);
        r.iterations += batch;
        g_progress = static_cast<int>(1000.0 * std::min(1.0, (warmupMs + ms_since(start)) / totalMs));
    }
    wait_all();
    r.seconds = ms_since(start) / 1000.0;
    r.batch = batch;
    g_progress = 1000;
    return r;
}

// Reference throughputs: a stock Galaxy S24 Ultra (Snapdragon 8 Gen 3 for
// Galaxy, Adreno 750) scores 1000 on every test, measured with Vulkan. Mean
// of three full suite runs, each from a cool start; throttling during the
// suite is part of the result, as on every other device. 2026-12-13. OpenGL
// runs are scored against the same references, so the two APIs compare
// directly.
const double kGpuReference[kTestCount] = {
    894.6e6,  // geometry: triangles/s
    73.37e9,  // texture & fill: texels/s
    189.5e6,  // shader math: pixels/s
    21.11e9,  // compute: interactions/s
    128.6e9,  // bandwidth: bytes/s
    95.76,    // Sakura scene: frames/s at 1920x1080
};
