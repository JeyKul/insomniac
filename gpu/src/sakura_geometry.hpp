// Deterministic procedural geometry for the Sakura GPU scene. Same seed, same
// float math, same output on every platform: no asset files.
#pragma once
#include <cstdint>
#include <vector>

namespace insgpu {

struct TerrainVertex {
    float pos[3];
    float normal[3];
};

struct MeshVertex {
    float pos[3];
    float normal[3];
    float uv[2];
    float material;  // 0 bark, 1 stone, 2 lantern light
};

struct BlossomInstance {
    float posScale[4];
    float normalTwist[4];
    float tint[4];
};

// Grass blade placed on the CPU once, so the vertex shader does no terrain noise.
struct GrassInstance {
    float baseHeight[4];  // x, ground y, z, blade height
    float facingShade[4]; // facing angle, colour variation, unused, unused
};

struct SceneGeometry {
    std::vector<TerrainVertex> terrainVertices;
    std::vector<uint32_t> terrainIndices;
    std::vector<MeshVertex> meshVertices;
    std::vector<uint32_t> meshIndices;
    std::vector<BlossomInstance> blossoms;
    std::vector<GrassInstance> grass;
    float treeBase[3];
};

// Must match terrainHeight() in gpu/shaders/common.glsl.
float terrain_height(float x, float z);

// grassCandidates: blades scattered over the meadow before culling (water, tree trunk).
SceneGeometry build_sakura_scene(uint32_t grassCandidates);

} // namespace insgpu
