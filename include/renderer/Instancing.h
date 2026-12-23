#pragma once

#include <cstddef>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "WorldCoord.h"

/**
 * @file Instancing.h
 * @brief Draw many copies of one arbitrary mesh efficiently (roadmap Task 7).
 *
 * WHY: voxel chunks cover blocks, but a game also needs things that are not blocks —
 * conveyor belts, machines, trees, drones, debris — often hundreds or thousands of
 * the same shape. One draw call per copy would drown the CPU; instancing sends the
 * mesh once and a small per-copy record.
 *
 * DESIGN: deliberately GENERIC, not tuned to any one game. Each instance carries the
 * three things every engine's instancing API offers — a full transform (position,
 * rotation, per-axis scale) and a colour tint — so games need no engine change to
 * use rotation, non-uniform scale or per-copy colour; they simply leave defaults.
 * The API itself has no cap on instance or vertex counts and BgfxRenderer splits a large
 * span into several draws, but there IS a per-frame ceiling: instance data lives in
 * bgfx's transient buffer pool (32 MB as configured, roughly 500,000 instances per
 * frame at 64 bytes each). Instances beyond it are dropped and a warning is logged once.
 *
 * FLOATING ORIGIN: InstanceDesc::position is a double-precision WorldCoord like every
 * other world position; it is converted to camera-local float (after subtracting the
 * camera in double) only inside packInstances().
 *
 * Meshes use the engine's voxel vertex format, so instanced meshes get the texture
 * atlas, distance fog and clip planes (Task 6) with no extra shader work.
 *
 * RENDERING RULES: instances draw in the OPAQUE pass with back-face culling, so give
 * triangles counter-clockwise winding when seen from outside. The tint's alpha channel
 * is carried through but not blended (translucent instances are not supported yet).
 * Instances are not frustum-culled; submit only what you want drawn.
 * Each mesh costs one GPU vertex buffer + one index buffer (see the buffer-cap note
 * in docs/architecture.md, "Decomposed-Mesh Budget").
 */

/// Opaque id of a mesh uploaded with Renderer::createMesh. 0 is never issued.
enum class MeshHandle : uint32_t { Invalid = 0 };

/// One vertex of an instanced mesh. Mirrors the renderer's voxel vertex so the same
/// fragment shader (atlas + fog + clip planes) applies. Positions are in the mesh's
/// own local space, in metres.
struct InstancedMeshVertex {
    glm::vec3 position{0.0f};
    uint32_t  abgr = 0xffffffffu;               ///< vertex colour, 0xAABBGGRR; multiplied by the instance tint
    glm::vec2 uv{0.0f};                         ///< tile-local UV (repeats via frac() in the shader)
    glm::vec4 atlasRect{0.0f, 0.0f, 1.0f, 1.0f};///< atlas sub-rect (u0,v0,u1,v1); default = whole atlas (white tile)
};

/// One placed copy of a mesh. All fields default so `InstanceDesc{}` is "identity,
/// white, at the origin".
struct InstanceDesc {
    WorldCoord position{};                      ///< world position of the mesh origin
    glm::quat  rotation{1.0f, 0.0f, 0.0f, 0.0f};///< orientation (w,x,y,z); renormalised when packed
    glm::vec3  scale{1.0f};                     ///< per-axis scale, applied BEFORE rotation (M = R * S)
    uint32_t   abgr = 0xffffffffu;              ///< per-instance tint, 0xAABBGGRR, multiplied with vertex colour
};

/// Floats per packed instance: three matrix rows (3x4 affine) + an RGBA colour = 16 floats
/// = 64 bytes. bgfx requires the instance stride to be a multiple of 16 bytes. The 4th
/// matrix row of an affine transform is always (0,0,0,1), so it is not sent.
inline constexpr size_t kInstanceStrideFloats = 16;

namespace instancing_detail {
inline glm::quat safeNormalize(const glm::quat& q) {
    const float len2 = q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z;
    // A zero quaternion (e.g. memset-initialised) has no direction; treat as identity
    // rather than letting NaNs reach the GPU and blank the whole batch.
    if (!(len2 > 1e-12f)) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    return q * (1.0f / std::sqrt(len2));
}
}  // namespace instancing_detail

/**
 * @brief Pack instances into the float stream the instanced vertex shader reads.
 *
 * Per instance, 16 floats: row0, row1, row2 of M = [R*S | t] (each row is
 * (m_i0, m_i1, m_i2, t_i), with t the CAMERA-LOCAL translation), then (r,g,b,a) in [0,1].
 * The translation is computed as `position - cameraOrigin` in double, then narrowed:
 * the floating-origin rule that keeps precision at large world coordinates.
 */
inline std::vector<float> packInstances(std::span<const InstanceDesc> instances,
                                        const WorldCoord& cameraOrigin) {
    std::vector<float> out;
    out.reserve(instances.size() * kInstanceStrideFloats);
    for (const InstanceDesc& d : instances) {
        const glm::mat3 r = glm::mat3_cast(instancing_detail::safeNormalize(d.rotation));
        // glm is column-major: r[c] is column c. M = R*S scales column c by scale[c].
        const glm::vec3 col0 = r[0] * d.scale.x;
        const glm::vec3 col1 = r[1] * d.scale.y;
        const glm::vec3 col2 = r[2] * d.scale.z;
        const glm::vec3 t    = d.position.toLocalFloat(cameraOrigin);
        // Emit ROW-major 3x4 (what the shader dots against).
        out.insert(out.end(), {col0.x, col1.x, col2.x, t.x});
        out.insert(out.end(), {col0.y, col1.y, col2.y, t.y});
        out.insert(out.end(), {col0.z, col1.z, col2.z, t.z});
        // ABGR packs R in the lowest byte (same as the voxel vertex colour attribute).
        out.insert(out.end(), {float( d.abgr        & 0xFFu) / 255.0f,
                               float((d.abgr >>  8) & 0xFFu) / 255.0f,
                               float((d.abgr >> 16) & 0xFFu) / 255.0f,
                               float((d.abgr >> 24) & 0xFFu) / 255.0f});
    }
    return out;
}

/// True when `indices` can safely index a vertex buffer of `vertexCount` vertices:
/// non-empty, a whole number of triangles, and every index in range. Checked before
/// upload because an out-of-range index makes the GPU read past the buffer.
inline bool isValidMeshData(size_t vertexCount, std::span<const uint32_t> indices) {
    if (vertexCount == 0 || indices.empty() || indices.size() % 3 != 0) return false;
    for (uint32_t i : indices)
        if (i >= vertexCount) return false;
    return true;
}
