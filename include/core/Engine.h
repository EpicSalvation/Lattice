#pragma once

#include <atomic>
#include <chrono>
#include <string>
#include <memory>
#include <thread>

#include "WorldCoord.h"
#include "core/EngineMetrics.h"
#include "plugin_api.h"  // PlayerId, kLocalPlayer, Voxel (for applyEdit)

class BgfxRenderer;
class EditPipeline;
class DecompositionManager;
class PluginManager;
class World;
namespace net   { class NetworkManager; }
namespace audio { class AudioManager;   }
namespace sim   { class FluidSystem; class ThermalSystem; class LightingSystem; }

/**
 * @brief Top-level engine object owning the game loop and subsystem wiring.
 *
 * Embeds import/export dispatch, the fixed/variable-timestep game loop, and
 * accessors for the optional subsystems (networking, audio, fluid/thermal/
 * lighting fields, renderer, decomposition manager) that a host application
 * attaches.
 */
class Engine {
public:
    Engine();
    ~Engine();

    /**
     * @brief Bind the engine's I/O dispatch to a plugin manager and world.
     *
     * Also registers the built-in .vox import/export handlers (lower priority
     * than any plugin-registered handler for the same extension).
     */
    void init(PluginManager& pm, World& world);

    /**
     * @brief Import a .vox file into the named layer at anchor.
     *
     * Prefers a plugin-registered importer for ".vox" if one exists;
     * otherwise falls back to the built-in VoxImporter.
     * @return true on success; logs warnings on failure.
     */
    bool importVox(const std::string& path,
                   const std::string& layerName,
                   const WorldCoord&  anchor);

    /**
     * @brief Export the named layer's region [minCorner, maxCorner) to path.
     *
     * Prefers a plugin-registered exporter for ".vox" if one exists;
     * otherwise falls back to VoxExporter and emits a LOG_WARN when any
     * voxel in the region carries non-default extended properties (i.e. the
     * .vox format would silently drop them).
     * @return true on success; logs warnings on failure.
     */
    bool exportVox(const std::string& layerName,
                   const WorldCoord&  minCorner,
                   const WorldCoord&  maxCorner,
                   const std::string& path);

    /**
     * @brief Import a .qb (Qubicle Binary) file into the named layer at anchor.
     *
     * Prefers a plugin-registered importer for ".qb" if one exists;
     * otherwise falls back to the built-in QbImporter.
     * @return true on success; logs warnings on failure.
     */
    bool importQb(const std::string& path,
                  const std::string& layerName,
                  const WorldCoord&  anchor);

    /**
     * @brief Export the named layer's region [minCorner, maxCorner) to a .qb file.
     *
     * Prefers a plugin-registered exporter for ".qb" if one exists;
     * otherwise falls back to QbExporter and emits a LOG_WARN when any
     * voxel in the region carries non-default extended properties.
     * @return true on success; logs warnings on failure.
     */
    bool exportQb(const std::string& layerName,
                  const WorldCoord&  minCorner,
                  const WorldCoord&  maxCorner,
                  const std::string& path);

    void start();
    void stop();
    void update(double dt);

    bool   getIsRunning()      const { return isRunning; }
    double getDeltaTime()      const { return deltaTime; }
    void   setTargetFrameRate(int fps) { desiredFrameRate = fps; }
    int    getTargetFrameRate() const { return desiredFrameRate; }

    /**
     * @brief Apply a voxel edit through the full engine edit pipeline.
     *
     * Runs authority policies, on_edit_received, the world write and
     * on_voxel_modified (see core/EditPipeline.h). With a NetworkManager attached the
     * edit is routed through it (client: forwarded to the server; authority:
     * broadcast after commit); otherwise it is applied locally. This is the player-edit
     * entry point; plugin writes via ctx.apply_edit take the same pipeline as
     * Simulation-origin edits. Returns true if committed or forwarded, false if
     * rejected or the target chunk is not resident. Requires init().
     */
    bool applyEdit(WorldCoord pos, const Voxel& voxel, PlayerId source = kLocalPlayer);

    /**
     * @brief Attach a NetworkManager to receive per-tick updates.
     *
     * Null (the default) disables networking; existing single-player demos
     * are unaffected.
     */
    void                  setNetworkManager(net::NetworkManager* nm) { nm_ = nm; }
    net::NetworkManager*  networkManager() const { return nm_; }

    /**
     * @brief Attach an AudioManager to receive per-tick updates.
     *
     * Null (the default) disables audio; existing demos and tests are
     * unaffected (ARCHITECTURE §16).
     */
    void                   setAudioManager(audio::AudioManager* am) { am_ = am; }
    audio::AudioManager*   audioManager() const { return am_; }

    /**
     * @brief Attach the M14 field systems for read-only query access.
     *
     * Like PhysicsSystem, FluidSystem/ThermalSystem are driven by the host's
     * own frame loop (not by Engine::update) — these setters exist purely so
     * temperatureAt/fluidAmountAt can forward to them, the read analog of how
     * the renderer receives camera data directly rather than through the
     * plugin ABI (§13).
     */
    void                  setFluidSystem(sim::FluidSystem* fs) { fluid_ = fs; }
    sim::FluidSystem*     fluidSystem() const { return fluid_; }
    void                  setThermalSystem(sim::ThermalSystem* ts) { thermal_ = ts; }
    sim::ThermalSystem*   thermalSystem() const { return thermal_; }
    void                  setLightingSystem(sim::LightingSystem* ls) { lighting_ = ls; }
    sim::LightingSystem*  lightingSystem() const { return lighting_; }

    /// Attach a BgfxRenderer for metrics queries (draw-call count).
    void           setRenderer(BgfxRenderer* r) { renderer_ = r; }
    BgfxRenderer*  renderer() const { return renderer_; }

    /// Attach a DecompositionManager for metrics queries (queue depth, per-layer counts).
    void                    setDecompositionManager(DecompositionManager* dm) { decompMgr_ = dm; }
    DecompositionManager*   decompositionManager() const { return decompMgr_; }

    /**
     * @brief Snapshot of engine-wide performance metrics.
     *
     * Replaces ad-hoc per-demo HUD stat recomputation (ARCHITECTURE §17,
     * M17 sanity-check D2).
     */
    EngineMetrics getMetrics() const;

    /**
     * @brief Read-only field query accessors (M14/M17, docs/ARCHITECTURE.md §17).
     *
     * Return the sparse overlays' ambient/absent-cell default when no system
     * is attached. No write path is exposed here — only the engine-owned
     * solver writes its own overlay.
     */
    float temperatureAt(const WorldCoord& pos) const;
    float fluidAmountAt(const WorldCoord& pos) const;
    float lightAt(const WorldCoord& pos) const;

private:
    void gameLoop();

    std::unique_ptr<EditPipeline> editPipeline_;  // offline edit path; NetworkManager has its own
    PluginManager*        pm_      = nullptr;
    World*                world_   = nullptr;
    net::NetworkManager*  nm_      = nullptr;
    audio::AudioManager*  am_      = nullptr;
    sim::FluidSystem*     fluid_   = nullptr;
    sim::ThermalSystem*   thermal_  = nullptr;
    sim::LightingSystem*  lighting_ = nullptr;
    BgfxRenderer*         renderer_  = nullptr;
    DecompositionManager* decompMgr_ = nullptr;

    std::atomic<bool>  isRunning      = false;
    std::thread        gameLoopThread;
    int                desiredFrameRate = 60;
    double             fixedTimeStep    = 0.0;
    double             deltaTime        = 0.0;

    using Clock = std::chrono::high_resolution_clock;
    Clock::time_point previousTime;
};
