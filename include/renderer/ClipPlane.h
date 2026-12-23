#pragma once

#include <array>
#include <cmath>

#include <glm/glm.hpp>

#include "WorldCoord.h"

/**
 * @file ClipPlane.h
 * @brief World-space clip planes for cutaway views (roadmap Task 6).
 *
 * WHY: a logistics/factory game needs to slice the world open ("show me the
 * underground at y < 40", a cross-section of a machine hall). Doing it in the
 * fragment shader needs no re-meshing and costs one dot product per vertex.
 *
 * CONVENTION: a point is KEPT when signedDistance >= 0 (the side the normal points
 * to) and discarded when it is negative.
 *
 * FLOATING ORIGIN: planes are authored in double-precision WorldCoord like every
 * other world position. They only become floats in ClipPlaneSet::pack(), after the
 * camera origin is subtracted — the same rule chunk origins follow — so a plane
 * 1 m from a camera 1e9 m from the origin keeps millimetre accuracy.
 *
 * No bgfx types here: the renderer uploads the packed vec4s as a uniform array.
 */

/// How many planes the shader evaluates. Fixed because the shader loops over a
/// compile-time uniform array and the vertex shader interpolates one value per plane
/// through a single vec4 varying.
inline constexpr int kMaxClipPlanes = 4;

/// One clipping plane. A zero normal means "disabled" (the default).
struct ClipPlane {
    WorldCoord point{};                         ///< any point on the plane
    glm::vec3  normal{0.0f, 0.0f, 0.0f};        ///< points toward the KEPT side; need not be unit length

    bool enabled() const { return normal.x != 0.0f || normal.y != 0.0f || normal.z != 0.0f; }

    /// Signed distance in metres from the plane to `p` (positive = kept side).
    /// A disabled plane returns 0 for every point, i.e. it never clips.
    double signedDistance(const WorldCoord& p) const {
        if (!enabled()) return 0.0;
        const glm::dvec3 n = glm::normalize(glm::dvec3(normal));
        return glm::dot(n, p.value - point.value);
    }
};

/// The renderer's fixed set of clip-plane slots, plus the GPU packing.
/// Kept separate from BgfxRenderer so slot rules and the packing math are testable
/// without a GPU.
class ClipPlaneSet {
public:
    /// Define (or, with a zero normal, disable) slot `slot`.
    /// @return false and change nothing if `slot` is outside [0, kMaxClipPlanes).
    bool set(int slot, const WorldCoord& pointOnPlane, const glm::vec3& normal) {
        if (slot < 0 || slot >= kMaxClipPlanes) return false;
        planes_[static_cast<size_t>(slot)] = ClipPlane{pointOnPlane, normal};
        return true;
    }

    /**
     * @brief Plane equations in camera-local space, ready for the `u_clipPlane[4]` uniform.
     *
     * Each entry is (nx, ny, nz, w) with n a unit normal and w = -dot(n, p_local),
     * so for a camera-local point q the shader's signed distance is dot(n,q)+w.
     * Disabled slots pack to all zeros => distance 0 => never discard, which keeps
     * an unclipped scene byte-identical to the renderer before clip planes existed.
     */
    std::array<glm::vec4, kMaxClipPlanes> pack(const WorldCoord& cameraOrigin) const {
        std::array<glm::vec4, kMaxClipPlanes> out{};
        for (size_t i = 0; i < out.size(); ++i) {
            const ClipPlane& p = planes_[i];
            if (!p.enabled()) continue;                       // stays (0,0,0,0)
            const glm::vec3 n = glm::normalize(p.normal);
            // Subtract in double (toLocalFloat), narrow after: the floating-origin rule.
            const glm::vec3 local = p.point.toLocalFloat(cameraOrigin);
            out[i] = glm::vec4(n, -glm::dot(n, local));
        }
        return out;
    }

private:
    std::array<ClipPlane, kMaxClipPlanes> planes_{};
};
