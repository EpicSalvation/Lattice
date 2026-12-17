#include "renderer/RemeshScheduler.h"

#include <algorithm>
#include <limits>

#include "renderer/Palette.h"

RemeshScheduler::RemeshScheduler(int workerThreads, size_t maxJobsPerFrame, size_t handleBudget)
    : maxJobsPerFrame_(maxJobsPerFrame),
      handleBudget_(handleBudget),
      dispatchBudget_(maxJobsPerFrame) {   // first frame may start work before any drain()
    for (int i = 0; i < workerThreads; ++i)
        workers_.emplace_back([this] { workerLoop(); });
}

RemeshScheduler::~RemeshScheduler() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    for (auto& t : workers_) t.join();   // in-flight jobs finish; queued ones are abandoned
}

void RemeshScheduler::enqueue(const Chunk& chunk, double voxelSizeM) {
    // The copy is made HERE, on the caller's (main) thread, before any worker can see
    // the job. That is what guarantees workers never read a chunk that is being edited.
    Job job{std::make_shared<const Chunk>(chunk), voxelSizeM};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = pending_.find(chunk.coord());
        if (it == pending_.end()) {
            pending_.emplace(chunk.coord(), std::move(job));
            order_.push_back(chunk.coord());
        } else {
            it->second = std::move(job);   // supersede: keep the queue position, newest data
        }
    }
    wake_.notify_one();
}

bool RemeshScheduler::takeJob(Job& out, ChunkCoord& coord) {
    if (order_.empty() || (!unlimited_ && dispatchBudget_ == 0)) return false;
    coord = order_.front();
    order_.pop_front();
    auto it = pending_.find(coord);
    out = std::move(it->second);
    pending_.erase(it);
    if (!unlimited_) --dispatchBudget_;
    ++inFlight_;
    return true;
}

ReadyMesh RemeshScheduler::runJob(const Job& job) const {
    ReadyMesh r;
    r.coord      = job.snapshot->coord();
    r.revision   = job.snapshot->revision();   // the snapshot kept the revision it was copied at
    r.sizeVoxels = job.snapshot->size();
    r.voxelSizeM = job.voxelSizeM;
    // light_query stays null: LightingSystem has no locking, so it must not be read
    // from a worker thread (see the header's KNOWN LIMITS).
    buildChunkMeshData(*job.snapshot, r.vertices, r.opaqueIndices, r.translucentIndices,
                       job.voxelSizeM);
    return r;
}

void RemeshScheduler::workerLoop() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        Job job; ChunkCoord coord;
        wake_.wait(lock, [&] {
            return stopping_ || (!order_.empty() && (unlimited_ || dispatchBudget_ > 0));
        });
        if (stopping_) return;
        if (!takeJob(job, coord)) continue;
        lock.unlock();                          // mesh WITHOUT holding the lock
        ReadyMesh mesh = runJob(job);
        lock.lock();
        ready_.push_back(std::move(mesh));
        --inFlight_;
        idle_.notify_all();
    }
}

std::vector<ReadyMesh> RemeshScheduler::drain(
        size_t maxUploads, const std::function<uint64_t(ChunkCoord)>& currentRevision,
        size_t handlesInUse) {
    // 1. New frame: refill the job-start budget; with no workers, run those jobs now.
    std::vector<std::pair<Job, ChunkCoord>> inlineJobs;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        dispatchBudget_ = maxJobsPerFrame_;
        if (workers_.empty()) {
            Job j; ChunkCoord c;
            while (takeJob(j, c)) inlineJobs.emplace_back(std::move(j), c);
        }
    }
    if (workers_.empty()) {
        for (auto& [job, coord] : inlineJobs) {
            ReadyMesh m = runJob(job);
            std::lock_guard<std::mutex> lock(mutex_);
            ready_.push_back(std::move(m));
            --inFlight_;
        }
    } else {
        wake_.notify_all();   // budget refilled: let workers continue
    }

    // 2. Hand back current results, within the upload and handle budgets.
    std::lock_guard<std::mutex> lock(mutex_);

    // Drop stale/evicted results, and keep only the newest result per chunk.
    std::unordered_map<ChunkCoord, size_t, ChunkCoordHash> newest;
    std::vector<ReadyMesh> keep;
    keep.reserve(ready_.size());
    for (auto& m : ready_) {
        if (m.revision != currentRevision(m.coord)) continue;   // stale or chunk gone (rev 0)
        auto it = newest.find(m.coord);
        if (it != newest.end()) { keep[it->second] = std::move(m); continue; }
        newest[m.coord] = keep.size();
        keep.push_back(std::move(m));
    }

    const size_t headroom = kSwapHeadroomMeshes * kHandlesPerMesh;
    const size_t usable = handleBudget_ > handlesInUse + headroom
                              ? handleBudget_ - handlesInUse - headroom : 0;
    const size_t allowed = std::min(maxUploads, usable / kHandlesPerMesh);

    std::vector<ReadyMesh> out;
    const size_t n = std::min(allowed, keep.size());
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) out.push_back(std::move(keep[i]));
    // Whatever did not fit stays queued for a later frame (still checked for staleness then).
    ready_.assign(std::make_move_iterator(keep.begin() + n), std::make_move_iterator(keep.end()));
    return out;
}

void RemeshScheduler::waitIdle() {
    std::unique_lock<std::mutex> lock(mutex_);
    if (workers_.empty()) {
        std::vector<std::pair<Job, ChunkCoord>> jobs;
        Job j; ChunkCoord c;
        const bool prev = unlimited_;
        unlimited_ = true;
        while (takeJob(j, c)) jobs.emplace_back(std::move(j), c);
        unlimited_ = prev;
        lock.unlock();
        std::vector<ReadyMesh> done;
        for (auto& [job, coord] : jobs) done.push_back(runJob(job));
        lock.lock();
        for (auto& m : done) { ready_.push_back(std::move(m)); --inFlight_; }
        return;
    }
    unlimited_ = true;     // lift the per-frame budget so the queue can fully drain
    wake_.notify_all();
    idle_.wait(lock, [&] { return order_.empty() && inFlight_ == 0; });
    unlimited_ = false;
}

size_t RemeshScheduler::pendingCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pending_.size();
}

size_t RemeshScheduler::readyCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ready_.size();
}

// ---- neighbour policy ----------------------------------------------------------------

bool borderHasTranslucent(const Chunk& chunk, ChunkFace face) {
    const int n = chunk.size();
    const int last = n - 1;
    for (int a = 0; a < n; ++a) {
        for (int b = 0; b < n; ++b) {
            int x = a, y = b, z = 0;
            switch (face) {
                case ChunkFace::NegX: x = 0;    y = a; z = b; break;
                case ChunkFace::PosX: x = last; y = a; z = b; break;
                case ChunkFace::NegY: y = 0;    x = a; z = b; break;
                case ChunkFace::PosY: y = last; x = a; z = b; break;
                case ChunkFace::NegZ: z = 0;    x = a; y = b; break;
                case ChunkFace::PosZ: z = last; x = a; y = b; break;
            }
            const Voxel& v = chunk.at(x, y, z);
            if (!v.isEmpty() && palette::isTranslucent(v.material.palette_index)) return true;
        }
    }
    return false;
}

std::vector<ChunkCoord> neighboursToRemesh(const Chunk& chunk) {
    struct Side { ChunkFace face; int dx, dy, dz; };
    static const Side kSides[] = {
        {ChunkFace::NegX, -1, 0, 0}, {ChunkFace::PosX, 1, 0, 0},
        {ChunkFace::NegY, 0, -1, 0}, {ChunkFace::PosY, 0, 1, 0},
        {ChunkFace::NegZ, 0, 0, -1}, {ChunkFace::PosZ, 0, 0, 1},
    };
    std::vector<ChunkCoord> out;
    const ChunkCoord c = chunk.coord();
    for (const Side& s : kSides)
        if (borderHasTranslucent(chunk, s.face))
            out.push_back({c.x + s.dx, c.y + s.dy, c.z + s.dz});
    return out;
}
