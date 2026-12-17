#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include "WorldCoord.h"
#include "world/Voxel.h"

// Integer coordinate of a chunk in the chunk grid. One unit = one chunk side.
// World position is recovered via ChunkCoordMath::chunkOrigin.
struct ChunkCoord {
    int32_t x = 0, y = 0, z = 0;

    bool operator==(const ChunkCoord& rhs) const {
        return x == rhs.x && y == rhs.y && z == rhs.z;
    }
    bool operator!=(const ChunkCoord& rhs) const { return !(*this == rhs); }
};

// Hash for using ChunkCoord as an unordered_map key. Mixes the three 32-bit
// components into a 64-bit hash (no allocation, no ordering dependence).
struct ChunkCoordHash {
    std::size_t operator()(const ChunkCoord& c) const noexcept {
        uint64_t h = static_cast<uint32_t>(c.x);
        h = h * 0x9E3779B97F4A7C15ull + static_cast<uint32_t>(c.y);
        h = h * 0x9E3779B97F4A7C15ull + static_cast<uint32_t>(c.z);
        h ^= h >> 32;
        return static_cast<std::size_t>(h);
    }
};

// A fixed-size cubic block of voxels — the unit of world streaming (M3).
// Voxels are stored flat, row-major with x varying fastest, matching the
// LayerGeneratorFn contract in plugin_api.h so a generator can fill data()
// directly.
class Chunk {
public:
    Chunk(ChunkCoord coord, int sizeVoxels, WorldCoord origin)
        : coord_(coord),
          size_(sizeVoxels),
          origin_(origin),
          voxels_(static_cast<size_t>(sizeVoxels) * sizeVoxels * sizeVoxels,
                  Voxel::empty()),
          revision_(nextRevision()) {}

    const Voxel& at(int x, int y, int z) const { return voxels_[idx(x, y, z)]; }
    Voxel&       at(int x, int y, int z)       { return voxels_[idx(x, y, z)]; }

    Voxel*       data()       { return voxels_.data(); }
    const Voxel* data() const { return voxels_.data(); }

    int        size()   const { return size_; }    // voxels per side
    ChunkCoord coord()  const { return coord_; }
    WorldCoord origin() const { return origin_; }   // world-space corner of the chunk

    // Dirty tracking (M5). A chunk is dirty once a player/simulation edit has
    // changed it from its generated state, and stays dirty until persisted.
    // Generation (filling data() from a layer generator) leaves it clean; only
    // post-generation writes — via World's world-space setVoxel — mark it dirty.
    // Dirty tracking is chunk-granular by design (ARCHITECTURE §11): an edit
    // marks the whole chunk, never individual voxels.
    bool dirty()      const { return dirty_; }
    void markDirty()        { dirty_ = true; }
    void clearDirty()       { dirty_ = false; }

    // Revision counter (roadmap Task 8). Identifies "this exact content of this chunk
    // object". A consumer that works on a snapshot off-thread (the async remesher)
    // records revision() when it copies the voxels and discards its result if the
    // chunk's revision() has since changed, with no locking.
    //
    // Revisions are drawn from ONE process-wide monotonically increasing counter, so
    // they are unique across all chunks: a Chunk object that replaces another at the
    // same coordinate (decomposition output, a reloaded save) never shares a revision
    // with it. 0 is never issued; callers use it for "no such chunk".
    //
    // WHO MUST BUMP: Layer::setVoxel and Layer::setVoxelNoDirty do it for you (note
    // that setVoxelNoDirty skips persistence-dirty but still changes the mesh). Code
    // that writes through at()/data() on a chunk that is ALREADY resident and may be
    // meshed (anything after the chunk was published) must call bumpRevision() itself;
    // a generator filling a brand-new chunk before it is inserted does not need to.
    // (Audited writers: see docs/architecture.md, "Chunk revisions".)
    uint64_t revision()     const { return revision_; }
    void     bumpRevision()       { revision_ = nextRevision(); }

private:
    // Process-wide counter shared by every Chunk (inline variable: one instance across
    // translation units). Relaxed ordering suffices: only uniqueness matters, and
    // chunks themselves are only mutated from the main thread.
    static uint64_t nextRevision() {
        static std::atomic<uint64_t> counter{0};
        return counter.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    ChunkCoord         coord_;
    int                size_;
    WorldCoord         origin_;
    std::vector<Voxel> voxels_;
    bool               dirty_ = false;
    uint64_t           revision_ = 0;   // see revision(); initialised in the constructor

    int idx(int x, int y, int z) const { return x + size_ * (y + size_ * z); }
};
