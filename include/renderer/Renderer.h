#pragma once

#include "WorldCoord.h"
#include "renderer/ClipPlane.h"
#include "renderer/Fog.h"
#include "renderer/Instancing.h"
#include "renderer/Sky.h"
#include "renderer/Overlay.h"
#include "platform/NativeWindowHandles.h"

#include <cstdint>
#include <span>

/**
 * @brief Abstract renderer interface.
 *
 * Camera position uses WorldCoord so the renderer can implement floating-origin
 * GPU submission. See docs/ARCHITECTURE.md §9.
 */
class Renderer {
public:
    virtual ~Renderer() = default;

    /**
     * @brief Initialize the graphics device against an existing native window surface.
     * @param handles native window handles supplied by the platform layer
     * @param width   initial framebuffer width in pixels
     * @param height  initial framebuffer height in pixels
     */
    virtual void initialize(const platform::NativeWindowHandles& handles,
                            uint32_t width, uint32_t height) = 0;
    virtual void render() = 0;

    /**
     * @brief Submit a voxel at world-space position for rendering this frame.
     *
     * The renderer converts position to camera-local float internally via
     * toLocalFloat().
     * @param position world-space position of the voxel
     * @param abgr     packed ABGR color (0xAABBGGRR); defaults to white
     */
    virtual void drawVoxel(const WorldCoord& position, uint32_t abgr = 0xffffffff) = 0;

    virtual void setViewport(int width, int height) = 0;
    virtual void setCameraPosition(const WorldCoord& pos) = 0;
    virtual void setCameraRotation(float pitch, float yaw, float roll) = 0;

    /**
     * @brief Set the world-space "up" direction the camera's pitch/yaw/roll are interpreted against.
     *
     * E.g. the local -gravity up on an arbitrary surface, so a player standing
     * on the +X face of a body sees a level horizon (M17, surface-normal
     * camera orientation; docs/ARCHITECTURE.md §9/§18). The vector need not be
     * normalized. The default (0,1,0) reproduces the historical Y-up basis
     * byte-for-byte; an implementation that does not support reorientation
     * may leave this a no-op (and stay Y-up).
     */
    virtual void setCameraUp(const glm::vec3& worldUp) { (void)worldUp; }

    /**
     * @brief Set the distance-obscurance (atmospheric fog) parameters applied per pixel by the chunk shader.
     *
     * The depth cue that lets streamed geometry emerge out of murk as it
     * refines, hiding the coarse→fine LOD pop and the view-distance
     * chunk-load boundary (M17; docs/ARCHITECTURE.md §9/§18). This is a
     * POLICY the game drives each frame (typically from a content plugin),
     * not a baked engine force — see FogParams. The default (density 0)
     * disables fog so every existing scene renders byte-identically; an
     * implementation may leave this a no-op.
     */
    virtual void setFog(const FogParams& fog) { (void)fog; }

    /**
     * @brief Upload a triangle mesh that can later be drawn many times with submitInstances.
     *
     * `vertices` are in mesh-local space; `indices` are 32-bit triangle indices (a
     * multiple of 3, all < vertices.size()). Returns MeshHandle::Invalid on bad data,
     * when GPU buffers are exhausted, or when the backend has no instancing (the default).
     * Free it with destroyMesh. See Instancing.h.
     */
    virtual MeshHandle createMesh(std::span<const InstancedMeshVertex> vertices,
                                  std::span<const uint32_t> indices) {
        (void)vertices; (void)indices; return MeshHandle::Invalid;
    }

    /// Release a mesh. Unknown/Invalid handles are ignored.
    virtual void destroyMesh(MeshHandle mesh) { (void)mesh; }

    /**
     * @brief Draw `mesh` once per entry of `instances` this frame (immediate mode, like
     * drawVoxel: resubmit every frame). Invalid/unknown handles and empty spans draw
     * nothing. Any number of instances is accepted. `flags` is reserved (pass 0).
     */
    virtual void submitInstances(MeshHandle mesh, std::span<const InstanceDesc> instances,
                                 uint32_t flags = 0) {
        (void)mesh; (void)instances; (void)flags;
    }

    /**
     * @brief Define a world-space clip plane for cutaway views (Task 6; see ClipPlane.h).
     *
     * Geometry on the negative side of the plane (opposite `normal`) is discarded;
     * the positive side is kept. `slot` is in [0, kMaxClipPlanes); out-of-range slots
     * are ignored. A zero `normal` disables the slot, which is also the default for
     * every slot, so a game that never calls this renders exactly as before.
     * `pointOnPlane` is a full-precision WorldCoord (floating origin is handled
     * internally). Applies to chunk, macro-voxel and highlight geometry, not the sky
     * or the 2D overlays. A backend without clipping may leave this a no-op.
     */
    virtual void setClipPlane(int slot, const WorldCoord& pointOnPlane, const glm::vec3& normal) {
        (void)slot; (void)pointOnPlane; (void)normal;
    }

    /**
     * @brief Set the background (clear) color the framebuffer is cleared to each frame.
     *
     * Distance fog should fade geometry toward this same color so far
     * geometry dissolves seamlessly into the background instead of leaving a
     * halo at the far plane — i.e. a game pairs setClearColor(c) with a fog
     * color of c. The default (0x303030 dark gray) reproduces the historical
     * clear byte-for-byte; an implementation may leave this a no-op.
     */
    virtual void setClearColor(const glm::vec3& rgb) { (void)rgb; }

    /**
     * @brief Set the procedural-sky (background) parameters.
     *
     * A view-direction gradient the renderer paints behind the scene,
     * distinct from the flat clear color above (M17; docs/architecture.md
     * §9). This is groundwork for the M19 "No Man's Voxel" demo, where flying
     * out of a world's bounds needs a convincing sky/space backdrop rather
     * than a flat fill. Like fog, this is a POLICY the game drives (typically
     * from the procedural-sky content plugin) — see SkyParams. The default
     * (enabled == false) draws no sky so every existing scene renders
     * byte-identically; an implementation may leave this a no-op.
     */
    virtual void setSky(const SkyParams& sky) { (void)sky; }

    /**
     * @brief Register an overlay pass drawn after the 3D scene (UI seam).
     *
     * Lets RmlUi, ImGui, or both draw on top of the scene without the engine
     * depending on either (see renderer/Overlay.h). Each pass receives its own
     * bgfx view id (>= kFirstOverlayViewId) in ascending OverlayPass::order, once
     * per render(), before the frame is presented. Returns 0 if the renderer has no
     * overlay support (the default) or the pass is rejected.
     */
    virtual OverlayHandle addOverlayPass(OverlayPass pass) { (void)pass; return 0; }

    /// Remove a pass registered with addOverlayPass. Unknown handles are ignored.
    virtual void removeOverlayPass(OverlayHandle handle) { (void)handle; }

    virtual void cleanup() = 0;
    virtual void shutdown() = 0;
};
