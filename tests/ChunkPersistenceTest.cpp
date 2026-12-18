// Tests for the internal chunk save format and WorldSave directory
// (src/io/ChunkPersistence.*): palette+RLE codec round-trip, identity/format
// rejection, malformed-data safety, and on-disk save/load of dirty chunks (M5).

#include "io/ChunkPersistence.h"
#include "world/World.h"
#include "world/Chunk.h"
#include "world/ChunkCoordMath.h"
#include "core/LayerConfig.h"

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>

using persistence::WorldIdentity;
using persistence::encodeChunkFile;
using persistence::decodeChunkFile;
using persistence::WorldSave;

namespace {

Voxel mat(uint8_t palette, float density, float hardness = 0.0f) {
    Voxel v;
    v.material.density       = density;
    v.material.hardness      = hardness;
    v.material.palette_index = palette;
    return v;
}

bool sameVoxel(const Voxel& a, const Voxel& b) {
    return a.material.density == b.material.density &&
           a.material.structural_strength == b.material.structural_strength &&
           a.material.thermal_conductivity == b.material.thermal_conductivity &&
           a.material.porosity == b.material.porosity &&
           a.material.hardness == b.material.hardness &&
           a.material.palette_index == b.material.palette_index;
}

bool sameGrid(const Chunk& a, const Chunk& b) {
    if (a.size() != b.size()) return false;
    const int n = a.size();
    const size_t count = static_cast<size_t>(n) * n * n;
    for (size_t i = 0; i < count; ++i)
        if (!sameVoxel(a.data()[i], b.data()[i])) return false;
    return true;
}

// A chunk with a mix of empty space and a few distinct materials (so the palette
// has several entries and runs of varying length).
Chunk makeMixedChunk(ChunkCoord coord, int size, double voxelSize) {
    Chunk c(coord, size, chunkmath::chunkOrigin(coord, voxelSize, size));
    for (int z = 0; z < size; ++z)
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x) {
                if (y < size / 2)           c.at(x, y, z) = mat(2, 1500.0f, 4.0f);  // stone
                else if (y == size / 2)     c.at(x, y, z) = mat(3, 600.0f, 1.0f);   // grass
                // else stays empty
                if (x == 0 && z == 0)       c.at(x, y, z) = mat(5, 999.0f, 2.5f);   // a vein
            }
    return c;
}

WorldIdentity id1() { return WorldIdentity{1.0, 8}; }

}  // namespace

TEST(ChunkCodec, RoundTripsAMixedChunk) {
    Chunk original = makeMixedChunk(ChunkCoord{1, -2, 3}, 8, 1.0);
    auto bytes = encodeChunkFile(original, id1());
    auto back  = decodeChunkFile(bytes.data(), bytes.size(), id1());

    ASSERT_NE(back, nullptr);
    EXPECT_EQ(back->coord(), original.coord());
    EXPECT_EQ(back->size(), original.size());
    EXPECT_EQ(back->origin().value, original.origin().value);
    EXPECT_TRUE(sameGrid(*back, original));
}

TEST(ChunkCodec, RoundTripsAnAllEmptyChunk) {
    Chunk original(ChunkCoord{0, 0, 0}, 8, chunkmath::chunkOrigin(ChunkCoord{0, 0, 0}, 1.0, 8));
    auto bytes = encodeChunkFile(original, id1());
    // A uniform chunk should compress to a single run (tiny file).
    auto back = decodeChunkFile(bytes.data(), bytes.size(), id1());
    ASSERT_NE(back, nullptr);
    EXPECT_TRUE(sameGrid(*back, original));
}

TEST(ChunkCodec, RejectsIdentityMismatch) {
    Chunk c = makeMixedChunk(ChunkCoord{0, 0, 0}, 8, 1.0);
    auto bytes = encodeChunkFile(c, id1());

    EXPECT_EQ(decodeChunkFile(bytes.data(), bytes.size(), WorldIdentity{2.0, 8}), nullptr);  // voxel size
    EXPECT_EQ(decodeChunkFile(bytes.data(), bytes.size(), WorldIdentity{1.0, 16}), nullptr); // chunk size
}

TEST(ChunkCodec, RejectsGarbageAndTruncation) {
    EXPECT_EQ(decodeChunkFile(nullptr, 0, id1()), nullptr);
    const uint8_t junk[5] = {'X', 'X', 'X', 'X', 1};
    EXPECT_EQ(decodeChunkFile(junk, sizeof(junk), id1()), nullptr);

    Chunk c = makeMixedChunk(ChunkCoord{0, 0, 0}, 8, 1.0);
    auto bytes = encodeChunkFile(c, id1());
    // Truncate to half — decode must fail cleanly, not crash or over-read.
    EXPECT_EQ(decodeChunkFile(bytes.data(), bytes.size() / 2, id1()), nullptr);
}

// ── Hostile-input allocation caps (2026-07 security review) ──────────────────
// A crafted file/packet must be rejected BEFORE the decoder allocates
// attacker-sized buffers; without the caps these headers drove multi-GB
// allocations from a few dozen bytes.

namespace {

void hPutU32(std::vector<uint8_t>& b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xff));
}
void hPutF64(std::vector<uint8_t>& b, double v) {
    uint64_t u; std::memcpy(&u, &v, 8);
    for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>((u >> (8 * i)) & 0xff));
}

// Valid VXCK header up to and including the palette count.
std::vector<uint8_t> hostileHeader(double voxelSize, uint32_t chunkSize,
                                   uint32_t paletteCount) {
    std::vector<uint8_t> b{'V', 'X', 'C', 'K'};
    hPutU32(b, 2);          // version
    hPutF64(b, voxelSize);
    hPutU32(b, chunkSize);
    hPutU32(b, 0); hPutU32(b, 0); hPutU32(b, 0);  // coord
    hPutU32(b, paletteCount);
    return b;
}

}  // namespace

TEST(ChunkCodec, RejectsOversizedChunkSizeBeforeAllocating) {
    // Otherwise-valid stream (one palette entry, one run) whose declared chunk
    // size is far past the decode cap: pre-cap this reached the Chunk
    // constructor and attempted a ~3.5 TB voxel-grid allocation.
    auto b = hostileHeader(1.0, 5000u, 1);
    for (int i = 0; i < 25; ++i) b.push_back(0);  // palette entry
    hPutU32(b, 1);           // runCount
    hPutU32(b, 0xFFFFFFFFu); // run length
    hPutU32(b, 0);           // palette index
    EXPECT_EQ(persistence::decodeChunkFilePermissive(b.data(), b.size()), nullptr);
    EXPECT_EQ(decodeChunkFile(b.data(), b.size(), WorldIdentity{1.0, 5000}), nullptr);
}

TEST(ChunkCodec, RejectsPaletteCountBeyondPresentBytes) {
    // A ~35-byte packet declaring a 4-billion-entry palette: pre-cap the
    // decoder allocated the palette vector (~100 GB) before reading a single
    // entry.
    auto b = hostileHeader(1.0, 8u, 0xFFFFFFFFu);
    EXPECT_EQ(persistence::decodeChunkFilePermissive(b.data(), b.size()), nullptr);
    EXPECT_EQ(decodeChunkFile(b.data(), b.size(), id1()), nullptr);
}

TEST(ChunkCodec, PermissiveRejectsNonFiniteOrNonPositiveVoxelSize) {
    // The permissive (network) decode skips the identity comparison, so it must
    // reject sizes that would poison chunkOrigin on its own.
    Chunk c = makeMixedChunk(ChunkCoord{0, 0, 0}, 8, 1.0);
    const double bad[] = {std::numeric_limits<double>::quiet_NaN(),
                          std::numeric_limits<double>::infinity(), 0.0, -1.0};
    for (double vs : bad) {
        auto bytes = encodeChunkFile(c, WorldIdentity{vs, 8});
        EXPECT_EQ(persistence::decodeChunkFilePermissive(bytes.data(), bytes.size()),
                  nullptr);
    }
    // Positive control: the same chunk under a sane identity decodes.
    auto good = encodeChunkFile(c, id1());
    EXPECT_NE(persistence::decodeChunkFilePermissive(good.data(), good.size()), nullptr);
}

// ── On-disk WorldSave ────────────────────────────────────────────────────────

class WorldSaveTest : public ::testing::Test {
protected:
    std::filesystem::path dir;
    void SetUp() override {
        dir = std::filesystem::temp_directory_path() / "voxel_persistence_test";
        std::filesystem::remove_all(dir);
    }
    void TearDown() override { std::filesystem::remove_all(dir); }

    static LayerDef layer() {
        LayerDef d; d.name = "terrain"; d.voxel_size_m = 1.0;
        d.mode = VoxelMode::terminal; d.chunk_size_voxels = 8;
        return d;
    }
};

TEST_F(WorldSaveTest, SaveThenLoadIsByteForByteEqual) {
    WorldSave save(dir.string(), id1());

    World world(layer());
    world.loadChunk(ChunkCoord{2, 0, -1}, nullptr);
    world.setVoxel(WorldCoord(16.5, 1.5, -7.5), mat(2, 1500.0f, 4.0f));  // edit -> dirty
    world.setVoxel(WorldCoord(17.5, 2.5, -7.5), mat(5, 999.0f, 2.5f));

    ASSERT_TRUE(world.isChunkDirty(ChunkCoord{2, 0, -1}));
    EXPECT_EQ(save.saveDirtyChunks(world), 1);
    EXPECT_FALSE(world.isChunkDirty(ChunkCoord{2, 0, -1}));  // cleared after save
    EXPECT_TRUE(save.hasChunk(ChunkCoord{2, 0, -1}));

    // Reload into a fresh world and compare the grid.
    auto loaded = save.tryLoadChunk(ChunkCoord{2, 0, -1});
    ASSERT_NE(loaded, nullptr);
    EXPECT_TRUE(sameGrid(*loaded, *world.getChunk(ChunkCoord{2, 0, -1})));
}

TEST_F(WorldSaveTest, MissingChunkReportsAbsentAndLoadsNull) {
    WorldSave save(dir.string(), id1());
    EXPECT_FALSE(save.hasChunk(ChunkCoord{9, 9, 9}));
    EXPECT_EQ(save.tryLoadChunk(ChunkCoord{9, 9, 9}), nullptr);
}

TEST_F(WorldSaveTest, OnlyDirtyChunksAreSaved) {
    WorldSave save(dir.string(), id1());
    World world(layer());
    world.loadChunk(ChunkCoord{0, 0, 0}, nullptr);  // clean
    world.loadChunk(ChunkCoord{1, 0, 0}, nullptr);
    world.setVoxel(WorldCoord(9.5, 0.5, 0.5), mat(2, 100.0f));  // dirties {1,0,0}

    EXPECT_EQ(save.saveDirtyChunks(world), 1);
    EXPECT_TRUE(save.hasChunk(ChunkCoord{1, 0, 0}));
    EXPECT_FALSE(save.hasChunk(ChunkCoord{0, 0, 0}));
}

TEST_F(WorldSaveTest, LoadedChunkInsertsIntoWorldAndIsClean) {
    WorldSave save(dir.string(), id1());
    World a(layer());
    a.loadChunk(ChunkCoord{0, 0, 0}, nullptr);
    a.setVoxel(WorldCoord(1.5, 1.5, 1.5), mat(7, 42.0f));
    save.saveDirtyChunks(a);

    // A fresh world prefers the saved chunk over generating.
    World b(layer());
    auto disk = save.tryLoadChunk(ChunkCoord{0, 0, 0});
    ASSERT_NE(disk, nullptr);
    Chunk* inserted = b.insertChunk(std::move(disk));
    ASSERT_NE(inserted, nullptr);
    EXPECT_FALSE(b.isChunkDirty(ChunkCoord{0, 0, 0}));  // loaded edits already on disk
    EXPECT_EQ(b.getVoxel(WorldCoord(1.5, 1.5, 1.5)).material.palette_index, 7);
}


// ── Atomic chunk writes + save-blob seam (roadmap Task 3) ────────────────────
//
// Why these exist: a game layered on the engine has state the engine cannot
// see (logistics graphs, inventories). It stores that as opaque "blobs" next to
// the chunk files. A blob is only meaningful alongside the chunk files it was
// saved with, so the save directory needs (a) chunk writes that can never leave
// a half-written file, and (b) a commit point (manifest.vxm) that lets a loader
// detect "the process died between chunk save and blob save".

namespace {
std::vector<uint8_t> bytesOf(const std::string& s) { return {s.begin(), s.end()}; }

// Every regular file under `dir` whose name ends in ".tmp".
std::vector<std::string> tempFilesIn(const std::filesystem::path& dir) {
    std::vector<std::string> out;
    for (auto& e : std::filesystem::directory_iterator(dir))
        if (e.path().extension() == ".tmp") out.push_back(e.path().filename().string());
    return out;
}
}  // namespace

class SaveBlobTest : public WorldSaveTest {};

TEST_F(SaveBlobTest, RoundTrip) {
    WorldSave save(dir.string(), id1());
    const auto payload = bytesOf("logistics-graph-v7");
    ASSERT_TRUE(save.saveBlob("logistics", payload, 7));
    auto loaded = save.loadBlob("logistics");
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(*loaded, payload);
    EXPECT_EQ(save.blobFormatVersion("logistics"), 7u);
    EXPECT_FALSE(save.loadBlob("missing").has_value());
}

TEST_F(SaveBlobTest, EmptyPayloadRoundTrips) {
    WorldSave save(dir.string(), id1());
    ASSERT_TRUE(save.saveBlob("empty", {}, 1));
    auto loaded = save.loadBlob("empty");
    ASSERT_TRUE(loaded.has_value());
    EXPECT_TRUE(loaded->empty());
}

TEST_F(SaveBlobTest, ChecksumMismatchReturnsNullopt) {
    WorldSave save(dir.string(), id1());
    ASSERT_TRUE(save.saveBlob("logistics", bytesOf("hello world"), 1));
    // Flip the last byte (payload) on disk, as bit-rot or a torn write would.
    const auto path = dir / "blob_logistics.vxb";
    std::fstream f(path, std::ios::in | std::ios::out | std::ios::binary);
    ASSERT_TRUE(f.good());
    f.seekg(-1, std::ios::end);
    char c; f.get(c);
    f.seekp(-1, std::ios::end);
    f.put(static_cast<char>(c ^ 0x01));
    f.close();
    EXPECT_FALSE(save.loadBlob("logistics").has_value());
}

TEST_F(SaveBlobTest, UnsafeNamesAreRejected) {
    WorldSave save(dir.string(), id1());
    EXPECT_FALSE(save.saveBlob("../escape", bytesOf("x"), 1));
    EXPECT_FALSE(save.saveBlob("a/b", bytesOf("x"), 1));
    EXPECT_FALSE(save.saveBlob("", bytesOf("x"), 1));
}

TEST_F(SaveBlobTest, NoTempFilesLeftBehind) {
    WorldSave save(dir.string(), id1());
    World world(layer());
    world.loadChunk(ChunkCoord{0, 0, 0}, nullptr);
    world.setVoxel(WorldCoord(1.5, 1.5, 1.5), mat(2, 1.0f));
    save.saveDirtyChunks(world);
    ASSERT_TRUE(save.saveBlob("logistics", bytesOf("abc"), 1));
    ASSERT_TRUE(save.commitGeneration());
    EXPECT_TRUE(tempFilesIn(dir).empty());
}

TEST_F(SaveBlobTest, CommitAdvancesGenerationAndMakesConsistent) {
    WorldSave save(dir.string(), id1());
    EXPECT_EQ(save.committedGeneration(), 0u);
    ASSERT_TRUE(save.saveBlob("logistics", bytesOf("abc"), 1));
    ASSERT_TRUE(save.commitGeneration());
    EXPECT_EQ(save.committedGeneration(), 1u);
    EXPECT_TRUE(save.isConsistent());
    ASSERT_TRUE(save.commitGeneration());
    EXPECT_EQ(save.committedGeneration(), 2u);
}

TEST_F(SaveBlobTest, InterruptedSaveIsDetectable) {
    WorldSave save(dir.string(), id1());
    World world(layer());
    world.loadChunk(ChunkCoord{0, 0, 0}, nullptr);
    world.setVoxel(WorldCoord(1.5, 1.5, 1.5), mat(2, 1.0f));
    ASSERT_TRUE(save.saveBlob("logistics", bytesOf("v1"), 1));
    ASSERT_TRUE(save.commitGeneration());
    ASSERT_TRUE(save.isConsistent());

    // Second save "crashes" after the chunk write: commitGeneration never runs.
    world.setVoxel(WorldCoord(2.5, 1.5, 1.5), mat(3, 1.0f));
    save.saveDirtyChunks(world);

    // A fresh WorldSave models the next process start after the crash.
    WorldSave reopened(dir.string(), id1());
    EXPECT_FALSE(reopened.isConsistent());
    EXPECT_EQ(reopened.committedGeneration(), 1u);  // last good generation is still readable
}

TEST_F(SaveBlobTest, CorruptedCommittedBlobIsInconsistent) {
    WorldSave save(dir.string(), id1());
    ASSERT_TRUE(save.saveBlob("logistics", bytesOf("hello world"), 1));
    ASSERT_TRUE(save.commitGeneration());
    ASSERT_TRUE(save.isConsistent());
    // Replace the blob with a different but individually valid one, bypassing
    // the commit: the manifest's recorded CRC no longer matches.
    ASSERT_TRUE(save.saveBlob("logistics", bytesOf("other bytes"), 1));
    EXPECT_FALSE(save.isConsistent());
}

TEST_F(SaveBlobTest, SaveChunkIsAtomic) {
    WorldSave save(dir.string(), id1());
    World world(layer());
    world.loadChunk(ChunkCoord{0, 0, 0}, nullptr);
    world.setVoxel(WorldCoord(1.5, 1.5, 1.5), mat(2, 1.0f));
    ASSERT_EQ(save.saveDirtyChunks(world), 1);
    const auto before = save.loadRawChunkBytes(ChunkCoord{0, 0, 0});
    ASSERT_FALSE(before.empty());

    // Sabotage the temp path by making "<chunk>.tmp" a directory, so a writer
    // that goes through a temp file cannot open it. A writer that truncates the
    // real file in place would ignore the sabotage, succeed, and replace `before`.
    std::filesystem::create_directory(dir / "c_0_0_0.vxc.tmp");
    world.setVoxel(WorldCoord(3.5, 1.5, 1.5), mat(5, 9.0f));
    const Chunk* chunk = world.getChunk(ChunkCoord{0, 0, 0});
    EXPECT_FALSE(save.saveChunk(*chunk));
    EXPECT_EQ(save.loadRawChunkBytes(ChunkCoord{0, 0, 0}), before);  // untouched, still valid
    EXPECT_NE(save.tryLoadChunk(ChunkCoord{0, 0, 0}), nullptr);
}
