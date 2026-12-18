// Chunk revision counter (roadmap Task 8).
//
// WHY: asynchronous remeshing hands a chunk's voxels to a worker thread, and by the
// time the mesh comes back the chunk may have been edited again (or replaced). The
// revision is how the main thread recognises a stale result without locking: a result
// is only uploaded if it was built from the chunk's CURRENT revision.
//
// Revisions come from one process-wide counter, so two different chunk states never
// share a revision: not two chunks at different coordinates, and not an old chunk and
// the new Chunk object that replaced it at the same coordinate (e.g. decomposition
// output, a reloaded save). A per-chunk counter starting at 0 would get that wrong.

#include "world/World.h"
#include "world/Chunk.h"
#include "core/LayerConfig.h"

#include <gtest/gtest.h>
#include <memory>

namespace {
LayerDef layerDef() {
    LayerDef d; d.name = "terrain"; d.voxel_size_m = 1.0;
    d.mode = VoxelMode::terminal; d.chunk_size_voxels = 8;
    return d;
}
Voxel solid(uint8_t pal) {
    Voxel v; v.material.density = 1.0f; v.material.palette_index = pal; return v;
}
}  // namespace

TEST(ChunkRevision, EveryNewChunkGetsADistinctNonZeroRevision) {
    Chunk a(ChunkCoord{0, 0, 0}, 8, WorldCoord{});
    Chunk b(ChunkCoord{0, 0, 0}, 8, WorldCoord{});
    EXPECT_NE(a.revision(), 0u);            // 0 is reserved for "no such chunk"
    EXPECT_NE(a.revision(), b.revision());
}

TEST(ChunkRevision, BumpRevisionChangesIt) {
    Chunk c(ChunkCoord{0, 0, 0}, 8, WorldCoord{});
    const uint64_t before = c.revision();
    c.bumpRevision();
    EXPECT_GT(c.revision(), before);        // monotonic, so "newer" is comparable
}

TEST(ChunkRevision, SetVoxelBumps) {
    World w(layerDef());
    w.loadChunk(ChunkCoord{0, 0, 0}, nullptr);
    const uint64_t before = w.getChunk(ChunkCoord{0, 0, 0})->revision();
    ASSERT_TRUE(w.setVoxel(WorldCoord(1.5, 1.5, 1.5), solid(2)));
    EXPECT_NE(w.getChunk(ChunkCoord{0, 0, 0})->revision(), before);
}

TEST(ChunkRevision, SetVoxelNoDirtyBumpsButStaysClean) {
    // Simulation writes (macro re-aggregation, flow) skip the persistence dirty flag
    // but they still change what the mesher would draw, so they must bump.
    World w(layerDef());
    w.loadChunk(ChunkCoord{0, 0, 0}, nullptr);
    const Chunk* c = w.getChunk(ChunkCoord{0, 0, 0});
    const uint64_t before = c->revision();
    ASSERT_TRUE(w.primaryLayer()->setVoxelNoDirty(WorldCoord(1.5, 1.5, 1.5), solid(2)));
    EXPECT_NE(c->revision(), before);
    EXPECT_FALSE(c->dirty());
}

TEST(ChunkRevision, FailedWriteToMissingChunkChangesNothing) {
    World w(layerDef());
    EXPECT_FALSE(w.setVoxel(WorldCoord(1.5, 1.5, 1.5), solid(2)));   // chunk not resident
}

TEST(ChunkRevision, ReplacementChunkAtSameCoordHasDifferentRevision) {
    // The "decomposition merge" / reload case: the Chunk object is swapped wholesale.
    // A stale mesh job for the OLD object must not match the NEW one.
    World w(layerDef());
    w.loadChunk(ChunkCoord{0, 0, 0}, nullptr);
    const uint64_t oldRev = w.getChunk(ChunkCoord{0, 0, 0})->revision();
    w.insertChunk(std::make_unique<Chunk>(ChunkCoord{0, 0, 0}, 8, WorldCoord{}));
    EXPECT_NE(w.getChunk(ChunkCoord{0, 0, 0})->revision(), oldRev);
}

TEST(ChunkRevision, CopyKeepsRevisionBecauseContentIsEqual) {
    // A snapshot (copy) used by a mesh job must carry the revision it was taken at.
    Chunk c(ChunkCoord{0, 0, 0}, 8, WorldCoord{});
    Chunk snap = c;
    EXPECT_EQ(snap.revision(), c.revision());
    c.bumpRevision();
    EXPECT_NE(snap.revision(), c.revision());
}
