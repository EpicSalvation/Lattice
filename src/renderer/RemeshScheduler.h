#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "renderer/ChunkMeshData.h"
#include "world/Chunk.h"

/**
 * @file RemeshScheduler.h
 * @brief Budgeted, revision-checked background meshing of chunks (roadmap Task 8).
 *
 * THE PROBLEM: meshing a dense chunk costs on the order of a millisecond or more. A
 * game that edits many chunks in one frame (an explosion, a large build) and remeshes
 * them all synchronously stalls the frame.
 *
 * THE DESIGN, in one paragraph: the main thread enqueues a chunk; the scheduler copies
 * its voxels (a SNAPSHOT) and records its revision; worker threads build CPU-side mesh
 * data from the snapshot only, never touching the live chunk; each frame the main
 * thread calls drain(), which returns finished meshes that are still current (revision
 * matches) and fit this frame's upload and GPU-handle budgets. Uploading to the GPU
 * (ChunkMesh::upload) stays on the main thread because bgfx requires it. The scheduler
 * itself contains no bgfx code, so it is unit-testable headless.
 *
 * WHAT THE ENGINE DOES NOT DO: it does not own chunk meshes today (each game keeps its
 * own ChunkMesh map), so this is an opt-in building block, not wired into BgfxRenderer.
 *
 * KNOWN LIMITS (be aware when integrating):
 *  - Lighting: workers mesh with no light query, because LightingSystem is not
 *    thread-safe. Lit meshes would need light pre-sampled on the main thread.
 *  - Palette: the mesher reads the global palette (palette::color). Do not call
 *    palette::setColor while jobs are in flight; call waitIdle() first.
 *  - Cross-chunk lookups: the current mesher looks at no neighbouring chunk, so an edit
 *    never forces a neighbour remesh today. neighboursToRemesh() exists as the policy
 *    hook (translucent border faces) should that change.
 */

/// A finished CPU-side mesh, ready for ChunkMesh::upload on the main thread.
struct ReadyMesh {
    ChunkCoord             coord;
    uint64_t               revision = 0;   ///< chunk revision the voxels were copied at
    int                    sizeVoxels = 0;
    double                 voxelSizeM = 1.0;
    std::vector<MeshVertex> vertices;
    std::vector<uint32_t>   opaqueIndices;
    std::vector<uint32_t>   translucentIndices;
};

class RemeshScheduler {
public:
    /// GPU buffer handles one uploaded chunk mesh can use: vertex + opaque index +
    /// translucent index buffer.
    static constexpr size_t kHandlesPerMesh = 3;
    /// Uploading a replacement creates the new buffers BEFORE the old ones are destroyed,
    /// so keep this many meshes' worth of handles free as swap headroom.
    static constexpr size_t kSwapHeadroomMeshes = 2;

    /**
     * @param workerThreads   background threads; 0 = run jobs inline inside drain()
     *                        (deterministic, used by tests and tiny tools).
     * @param maxJobsPerFrame how many queued jobs may START per drain() call, so a burst
     *                        of edits spreads over frames instead of saturating the CPU.
     * @param handleBudget    the GPU buffer-handle cap (bgfx static buffers; the engine
     *                        builds with 16384, see CMakeLists.txt).
     */
    RemeshScheduler(int workerThreads, size_t maxJobsPerFrame, size_t handleBudget = 16384);
    ~RemeshScheduler();
    RemeshScheduler(const RemeshScheduler&) = delete;
    RemeshScheduler& operator=(const RemeshScheduler&) = delete;

    /// Snapshot `chunk` (voxels + revision) and queue a meshing job for it. A job
    /// already queued for the same coordinate is replaced (only the latest state matters).
    void enqueue(const Chunk& chunk, double voxelSizeM);

    /**
     * @brief Once-per-frame call from the main thread.
     * @param maxUploads     upper bound on meshes returned (the caller's upload budget)
     * @param currentRevision live revision of a chunk, or 0 if it is no longer resident;
     *                        results whose revision differs are discarded
     * @param handlesInUse   GPU handles the caller's chunk meshes currently hold; the
     *                       result count is further capped so the total stays within
     *                       the handle budget minus swap headroom
     * Also refills this frame's job-start budget (and, with 0 workers, runs jobs inline).
     */
    std::vector<ReadyMesh> drain(size_t maxUploads,
                                 const std::function<uint64_t(ChunkCoord)>& currentRevision,
                                 size_t handlesInUse = 0);

    /// Block until every queued job has finished (ignoring the per-frame job budget).
    /// For tests, shutdown, and before changing the palette.
    void waitIdle();

    size_t pendingCount() const;   ///< jobs queued but not started
    size_t readyCount() const;     ///< finished meshes not yet returned by drain()

private:
    struct Job {
        std::shared_ptr<const Chunk> snapshot;   // private copy; the worker's only input
        double                       voxelSizeM;
    };

    void workerLoop();
    ReadyMesh runJob(const Job& job) const;
    bool takeJob(Job& out, ChunkCoord& coord);   // requires mutex held; honours dispatch budget

    const size_t maxJobsPerFrame_;
    const size_t handleBudget_;

    mutable std::mutex                       mutex_;
    std::condition_variable                  wake_;    // workers wait here for work/budget
    std::condition_variable                  idle_;    // waitIdle waits here
    std::unordered_map<ChunkCoord, Job, ChunkCoordHash> pending_;
    std::deque<ChunkCoord>                   order_;   // FIFO of coords with a pending job
    std::vector<ReadyMesh>                   ready_;
    size_t                                   inFlight_ = 0;
    size_t                                   dispatchBudget_;   // jobs that may still start this frame
    bool                                     unlimited_ = false;// waitIdle lifts the budget
    bool                                     stopping_ = false;
    std::vector<std::thread>                 workers_;
};

/// The six faces of a chunk, named by the axis direction they face.
enum class ChunkFace { NegX, PosX, NegY, PosY, NegZ, PosZ };

/// True if any voxel in the outermost layer on `face` is translucent (e.g. water).
/// Translucent border faces are deliberately not meshed (see ChunkMeshData.h), so this
/// is the only case where a neighbouring chunk's appearance could depend on this one.
bool borderHasTranslucent(const Chunk& chunk, ChunkFace face);

/// Coordinates of the neighbouring chunks that share a border carrying translucent
/// voxels. The conservative policy for "who else might need remeshing after this edit".
std::vector<ChunkCoord> neighboursToRemesh(const Chunk& chunk);
