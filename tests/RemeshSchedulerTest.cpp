// Budgeted asynchronous remesh scheduler (roadmap Task 8). bgfx-free: the scheduler
// only produces CPU mesh data; GPU upload stays on the main thread and is not tested here.

#include "renderer/RemeshScheduler.h"
#include "renderer/ChunkMeshData.h"
#include "renderer/Palette.h"

#include <gtest/gtest.h>
#include <cstring>
#include <unordered_map>

namespace {
Chunk makeChunk(ChunkCoord c, uint8_t pal = 2) {
    Chunk ch(c, 8, WorldCoord{});
    Voxel v; v.material.density = 1.0f; v.material.palette_index = pal;
    ch.at(3, 3, 3) = v;   // one solid voxel => 24 vertices / 36 opaque indices
    return ch;
}

// Reference mesh built synchronously on the test thread.
struct Ref { std::vector<MeshVertex> v; std::vector<uint32_t> o, t; };
Ref refMesh(const Chunk& c) {
    Ref r; buildChunkMeshData(c, r.v, r.o, r.t, 1.0); return r;
}

// Looks revisions up in a map; absent coords report 0 ("no such chunk").
using RevMap = std::unordered_map<ChunkCoord, uint64_t, ChunkCoordHash>;
std::function<uint64_t(ChunkCoord)> lookup(const RevMap& m) {
    return [&m](ChunkCoord c) { auto it = m.find(c); return it == m.end() ? uint64_t{0} : it->second; };
}
}  // namespace

TEST(RemeshScheduler, ProducesTheSameMeshAsASynchronousBuild) {
    RemeshScheduler s(/*workers=*/0, /*maxJobsPerFrame=*/8, /*handleBudget=*/16384);
    Chunk c = makeChunk({1, 0, 0});
    s.enqueue(c, 1.0);
    RevMap revs{{c.coord(), c.revision()}};
    auto ready = s.drain(8, lookup(revs));
    ASSERT_EQ(ready.size(), 1u);
    const Ref r = refMesh(c);
    EXPECT_EQ(ready[0].coord, c.coord());
    EXPECT_EQ(ready[0].revision, c.revision());
    ASSERT_EQ(ready[0].vertices.size(), r.v.size());
    EXPECT_EQ(0, std::memcmp(ready[0].vertices.data(), r.v.data(), r.v.size() * sizeof(MeshVertex)));
    EXPECT_EQ(ready[0].opaqueIndices, r.o);
}

TEST(RemeshScheduler, StaleResultDiscarded) {
    // The chunk is edited after the job was queued: the finished mesh no longer matches
    // the live chunk and must never reach the GPU.
    RemeshScheduler s(0, 8, 16384);
    Chunk c = makeChunk({0, 0, 0});
    s.enqueue(c, 1.0);
    c.bumpRevision();                                   // "edited again" while the job ran
    RevMap revs{{c.coord(), c.revision()}};
    EXPECT_TRUE(s.drain(8, lookup(revs)).empty());
    EXPECT_EQ(s.readyCount(), 0u) << "a stale result must be dropped, not kept for later";
}

TEST(RemeshScheduler, ResultForEvictedChunkIsDiscarded) {
    RemeshScheduler s(0, 8, 16384);
    Chunk c = makeChunk({0, 0, 0});
    s.enqueue(c, 1.0);
    RevMap revs;                                        // chunk no longer resident => rev 0
    EXPECT_TRUE(s.drain(8, lookup(revs)).empty());
}

TEST(RemeshScheduler, NewerEnqueueSupersedesPendingJobForSameChunk) {
    // A chunk edited ten times in a frame should be meshed once, from its latest state.
    RemeshScheduler s(0, 8, 16384);
    Chunk c = makeChunk({0, 0, 0});
    s.enqueue(c, 1.0);
    Voxel v; v.material.density = 1.0f; v.material.palette_index = 3;
    c.at(5, 5, 5) = v; c.bumpRevision();
    s.enqueue(c, 1.0);
    EXPECT_EQ(s.pendingCount(), 1u);
    RevMap revs{{c.coord(), c.revision()}};
    auto ready = s.drain(8, lookup(revs));
    ASSERT_EQ(ready.size(), 1u);
    EXPECT_EQ(ready[0].revision, c.revision());
    EXPECT_EQ(ready[0].vertices.size(), refMesh(c).v.size());   // includes the second voxel
}

TEST(RemeshScheduler, RespectsMaxJobsPerFrame) {
    RemeshScheduler s(0, /*maxJobsPerFrame=*/2, 16384);
    RevMap revs;
    for (int i = 0; i < 5; ++i) {
        Chunk c = makeChunk({i, 0, 0});
        revs[c.coord()] = c.revision();
        s.enqueue(c, 1.0);
    }
    EXPECT_EQ(s.drain(100, lookup(revs)).size(), 2u);   // only 2 jobs run this frame
    EXPECT_EQ(s.drain(100, lookup(revs)).size(), 2u);
    EXPECT_EQ(s.drain(100, lookup(revs)).size(), 1u);
}

TEST(RemeshScheduler, RespectsMaxUploadsPerFrame) {
    // Many jobs may FINISH in one frame, but only maxUploads are handed to the GPU.
    RemeshScheduler s(0, /*maxJobsPerFrame=*/10, 16384);
    RevMap revs;
    for (int i = 0; i < 6; ++i) {
        Chunk c = makeChunk({i, 0, 0});
        revs[c.coord()] = c.revision();
        s.enqueue(c, 1.0);
    }
    EXPECT_EQ(s.drain(/*maxUploads=*/2, lookup(revs)).size(), 2u);
    EXPECT_EQ(s.readyCount(), 4u) << "the rest wait for later frames";
    EXPECT_EQ(s.drain(2, lookup(revs)).size(), 2u);
}

TEST(RemeshScheduler, RespectsHandleBudget) {
    // 3 GPU handles per mesh (vertex + opaque + translucent index buffers), minus 2
    // meshes of swap headroom (new buffers exist before the old ones are destroyed).
    // budget 30, headroom 2*3=6 => (30-0-6)/3 = 8 uploads allowed from an empty start.
    RemeshScheduler s(0, 64, /*handleBudget=*/30);
    RevMap revs;
    for (int i = 0; i < 20; ++i) {
        Chunk c = makeChunk({i, 0, 0});
        revs[c.coord()] = c.revision();
        s.enqueue(c, 1.0);
    }
    EXPECT_EQ(s.drain(100, lookup(revs), /*handlesInUse=*/0).size(), 8u);
    // With 24 handles already in use, (30-24-6) = 0: nothing may upload.
    EXPECT_EQ(s.drain(100, lookup(revs), /*handlesInUse=*/24).size(), 0u);
    EXPECT_GT(s.readyCount(), 0u) << "blocked results are kept, not dropped";
}

TEST(RemeshScheduler, WorkerNeverTouchesLiveChunk) {
    // The job works on a SNAPSHOT: mutating the live chunk after enqueue must not leak
    // into the mesh (and, in threaded mode, would otherwise be a data race).
    RemeshScheduler s(0, 8, 16384);
    Chunk live = makeChunk({0, 0, 0});
    const Ref atEnqueue = refMesh(live);
    const uint64_t revAtEnqueue = live.revision();
    s.enqueue(live, 1.0);
    Voxel v; v.material.density = 1.0f; v.material.palette_index = 5;
    for (int i = 0; i < 8; ++i) live.at(i, 0, 0) = v;   // heavy mutation after enqueue
    RevMap revs{{live.coord(), revAtEnqueue}};   // direct at() writes do not bump, by design
    auto ready = s.drain(8, lookup(revs));
    ASSERT_EQ(ready.size(), 1u);
    EXPECT_EQ(ready[0].vertices.size(), atEnqueue.v.size());
}

TEST(RemeshScheduler, ThreadedWorkersMatchSynchronousBuild) {
    RemeshScheduler s(/*workers=*/3, /*maxJobsPerFrame=*/64, 16384);
    RevMap revs;
    std::vector<Chunk> chunks;
    for (int i = 0; i < 24; ++i) {
        chunks.push_back(makeChunk({i, 0, 0}, uint8_t(2 + i % 4)));
        revs[chunks.back().coord()] = chunks.back().revision();
        s.enqueue(chunks.back(), 1.0);
    }
    s.waitIdle();
    auto ready = s.drain(64, lookup(revs));
    ASSERT_EQ(ready.size(), chunks.size());
    for (const auto& r : ready) {
        const Chunk* src = nullptr;
        for (const auto& c : chunks) if (c.coord() == r.coord) src = &c;
        ASSERT_NE(src, nullptr);
        const Ref ref = refMesh(*src);
        ASSERT_EQ(r.vertices.size(), ref.v.size());
        EXPECT_EQ(0, std::memcmp(r.vertices.data(), ref.v.data(), ref.v.size() * sizeof(MeshVertex)));
    }
}

TEST(RemeshScheduler, DestructorWithWorkInFlightIsSafe) {
    RevMap revs;
    {
        RemeshScheduler s(2, 64, 16384);
        for (int i = 0; i < 50; ++i) s.enqueue(makeChunk({i, 0, 0}), 1.0);
    }   // joins workers; must not hang, crash or leak
    SUCCEED();
}

// ---- neighbour policy ---------------------------------------------------------------

TEST(BorderTranslucency, DetectsTranslucentVoxelOnTheNamedFaceOnly) {
    // Palette index 8..15 of the default table are not necessarily translucent, so
    // make one translucent explicitly and restore the palette afterwards.
    palette::setColor(200, 0x80ff0000u);   // alpha 0x80 => translucent
    Chunk c(ChunkCoord{0, 0, 0}, 8, WorldCoord{});
    Voxel water; water.material.density = 1.0f; water.material.palette_index = 200;
    c.at(7, 3, 3) = water;                 // on the +X border
    EXPECT_TRUE (borderHasTranslucent(c, ChunkFace::PosX));
    EXPECT_FALSE(borderHasTranslucent(c, ChunkFace::NegX));
    EXPECT_FALSE(borderHasTranslucent(c, ChunkFace::PosY));
    palette::resetToDefault();
}

TEST(BorderTranslucency, OpaqueBorderVoxelsDoNotCount) {
    Chunk c = makeChunk({0, 0, 0});
    Voxel stone; stone.material.density = 1.0f; stone.material.palette_index = 2;
    c.at(0, 0, 0) = stone;
    for (auto f : {ChunkFace::NegX, ChunkFace::PosX, ChunkFace::NegY,
                   ChunkFace::PosY, ChunkFace::NegZ, ChunkFace::PosZ})
        EXPECT_FALSE(borderHasTranslucent(c, f));
}

TEST(BorderTranslucency, NeighboursToRemeshListsOnlyAffectedSides) {
    palette::setColor(200, 0x80ff0000u);
    Chunk c(ChunkCoord{4, 5, 6}, 8, WorldCoord{});
    Voxel water; water.material.density = 1.0f; water.material.palette_index = 200;
    c.at(0, 3, 3) = water;                 // -X border
    c.at(3, 7, 3) = water;                 // +Y border
    const auto n = neighboursToRemesh(c);
    ASSERT_EQ(n.size(), 2u);
    bool hasNegX = false, hasPosY = false;
    for (auto cc : n) {
        if (cc == ChunkCoord{3, 5, 6}) hasNegX = true;
        if (cc == ChunkCoord{4, 6, 6}) hasPosY = true;
    }
    EXPECT_TRUE(hasNegX); EXPECT_TRUE(hasPosY);
    palette::resetToDefault();
}
