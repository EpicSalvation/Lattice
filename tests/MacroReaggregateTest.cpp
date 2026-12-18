// Macro re-aggregation hook (roadmap Task 9).
//
// When a decomposed macro voxel collapses back to one coarse voxel ("re-atomizes"),
// the engine used to restore the voxel's ORIGINAL cached value. That is wrong for a
// game whose fine detail changed (e.g. a coarse "conveyor hub" voxel that should now
// summarise the machines built inside it). This hook lets a plugin compute the coarse
// voxel from the fine voxels instead.

#include "core/LayerConfig.h"
#include "core/PluginManager.h"
#include "world/ChunkCoordMath.h"
#include "world/DecompositionManager.h"
#include "world/Layer.h"
#include "world/World.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

// ---- scenario scaffolding (same shape as CascadeDecompositionTest) -------------------
void solidGen(WorldCoord, int n, Voxel* out, void*) {
    Voxel v{};   // value-init: padding bytes are deterministic, so memcmp comparisons are valid
    v.material.palette_index = 1;
    v.material.density       = 100.0f;
    v.material.hardness      = 1.0f;
    for (int i = 0; i < n * n * n; ++i) out[i] = v;
}

const char* kYaml = R"(
layers:
  - name: continental
    voxel_size_m: 8.0
    mode: composite
    decompose_to: regional
    chunk_size_voxels: 1
    view_distance_chunks: 1
  - name: regional
    voxel_size_m: 4.0
    mode: composite
    decompose_to: local
    chunk_size_voxels: 1
    view_distance_chunks: 1
  - name: local
    voxel_size_m: 2.0
    mode: composite
    decompose_to: terrain
    chunk_size_voxels: 1
    view_distance_chunks: 1
  - name: terrain
    voxel_size_m: 1.0
    mode: terminal
    chunk_size_voxels: 1
    view_distance_chunks: 2
)";

// What the hook observed / should do. Reset per test.
struct HookState {
    std::vector<std::string> layers;     // layer name of every call
    std::vector<WorldCoord>  centers;
    int      lastFineCount = 0;
    int      lastPerAxis   = 0;
    uint8_t  prefilledPalette = 255;     // coarse voxel's palette index when the hook was entered
    bool     returnValue = false;
    bool     write = false;              // overwrite the output?
    uint8_t  writePalette = 9;
};
HookState g;

bool hook(const char* layer, WorldCoord center, const Voxel* fine, uint32_t count,
          int perAxis, Voxel* inout, void*) {
    g.layers.push_back(layer);
    g.centers.push_back(center);
    g.lastFineCount = static_cast<int>(count);
    g.lastPerAxis   = perAxis;
    g.prefilledPalette = inout->material.palette_index;
    (void)fine;
    if (g.write) inout->material.palette_index = g.writePalette;
    return g.returnValue;
}

int pluginWithHook(PluginContext* ctx) {
    for (const char* n : {"continental", "regional", "local", "terrain"})
        ctx->register_layer_generator(ctx, n, solidGen, nullptr);
    ctx->register_macro_reaggregate(ctx, hook, nullptr);
    return 0;
}
int pluginNoHook(PluginContext* ctx) {
    for (const char* n : {"continental", "regional", "local", "terrain"})
        ctx->register_layer_generator(ctx, n, solidGen, nullptr);
    return 0;
}

// Decompose around continental voxel (0,0,0), then move away so it re-atomizes.
// Returns the continental chunk's bytes afterwards.
struct Outcome {
    std::vector<uint8_t> continentalBytes;
    Voxel   voxel{};
    bool    chunkDirty = true;
    bool    reatomized = false;
};
Outcome runScenario(VoxelPluginInitFn* init) {
    auto cfg = LayerConfig::loadFromString(kYaml);
    World world(cfg);
    PluginManager pm;
    pm.wireInPlugin(init);
    DecompositionManager mgr(world, pm, cfg, 0xA70A70ull, 2);

    const WorldCoord camNear(4.0, 4.0, 4.0);
    for (int i = 0; i < 40; ++i) { mgr.tick(camNear, 6.0); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
    // drain until quiescent
    for (int i = 0; i < 200; ++i) {
        mgr.tick(camNear, 6.0);
        if (mgr.inFlight() == 0) { std::this_thread::sleep_for(std::chrono::milliseconds(20));
                                   mgr.tick(camNear, 6.0); if (mgr.inFlight() == 0) break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const WorldCoord camMid(28.0, 4.0, 4.0);
    for (int i = 0; i < 10; ++i) mgr.tick(camMid, 0.0, 8, 0);

    Outcome o;
    Layer* cont = world.layer("continental");
    o.reatomized = !mgr.isDecomposed("continental", {0, 0, 0});
    o.voxel = cont->getVoxel(WorldCoord(4.0, 4.0, 4.0));
    if (const Chunk* c = cont->getChunk(ChunkCoord{0, 0, 0})) {
        o.chunkDirty = c->dirty();
        const auto* p = reinterpret_cast<const uint8_t*>(c->data());
        o.continentalBytes.assign(p, p + sizeof(Voxel) * static_cast<size_t>(c->size()) * c->size() * c->size());
    }
    return o;
}
}  // namespace

// ---- the gather helper (pure) ---------------------------------------------------------

TEST(MacroReaggregate, GatherFineVoxelsIsXFastestAndCoversTheMacroFootprint) {
    // A 1 m terminal layer, chunk size 4. The macro is a 2 m voxel centred at (2,2,2),
    // i.e. it covers fine voxels x,y,z in [1,3). Give each fine voxel a unique palette
    // index encoding its position so the ordering is checkable.
    LayerDef d; d.name = "fine"; d.voxel_size_m = 1.0; d.mode = VoxelMode::terminal; d.chunk_size_voxels = 4;
    World world(d);
    world.loadChunk(ChunkCoord{0, 0, 0}, nullptr);
    for (int z = 1; z < 3; ++z) for (int y = 1; y < 3; ++y) for (int x = 1; x < 3; ++x) {
        Voxel v; v.material.density = 1.0f;
        v.material.palette_index = static_cast<uint8_t>(10 + (x - 1) + 2 * (y - 1) + 4 * (z - 1));
        world.setVoxel(WorldCoord(x + 0.5, y + 0.5, z + 0.5), v);
    }
    int perAxis = 0;
    const auto fine = DecompositionManager::gatherFineVoxels(*world.primaryLayer(),
                                                             WorldCoord(2.0, 2.0, 2.0), 2.0, perAxis);
    ASSERT_EQ(perAxis, 2);
    ASSERT_EQ(fine.size(), 8u);
    for (int i = 0; i < 8; ++i)
        EXPECT_EQ(fine[i].material.palette_index, 10 + i) << "index " << i << " (x fastest, then y, then z)";
}

TEST(MacroReaggregate, GatherTreatsMissingChunksAsEmpty) {
    LayerDef d; d.name = "fine"; d.voxel_size_m = 1.0; d.mode = VoxelMode::terminal; d.chunk_size_voxels = 4;
    World world(d);   // no chunk loaded
    int perAxis = 0;
    const auto fine = DecompositionManager::gatherFineVoxels(*world.primaryLayer(),
                                                             WorldCoord(2.0, 2.0, 2.0), 2.0, perAxis);
    ASSERT_EQ(fine.size(), 8u);
    for (const auto& v : fine) EXPECT_TRUE(v.isEmpty());
}

// ---- the hook, end to end -------------------------------------------------------------

TEST(MacroReaggregate, HookCalledOnReatomizeWithFineGridInfo) {
    g = HookState{};
    const Outcome o = runScenario(pluginWithHook);
    ASSERT_TRUE(o.reatomized);
    ASSERT_FALSE(g.layers.empty()) << "the hook must run when a macro collapses";
    // The scenario's approach radius also decomposes neighbouring macros, so several
    // continental collapses are expected; require the one at voxel (0,0,0), centre (4,4,4).
    bool sawOrigin = false;
    for (size_t i = 0; i < g.layers.size(); ++i)
        if (g.layers[i] == "continental" && g.centers[i].value.x == 4.0 &&
            g.centers[i].value.y == 4.0 && g.centers[i].value.z == 4.0)
            sawOrigin = true;
    EXPECT_TRUE(sawOrigin);
    EXPECT_EQ(g.lastPerAxis, 2);        // 8 m parent / 4 m child (ratio 2 in this config)
    EXPECT_EQ(g.lastFineCount, 8);
}

TEST(MacroReaggregate, OutputIsPrefilledWithTheDefaultRestoredVoxel) {
    // So a hook that only wants to tweak one field need not rebuild the whole voxel.
    g = HookState{};
    runScenario(pluginWithHook);
    EXPECT_EQ(g.prefilledPalette, 1);   // the cached original block (solidGen: palette 1)
}

TEST(MacroReaggregate, ReturnFalseKeepsDefault) {
    g = HookState{}; g.returnValue = false; g.write = true;   // writes, but declines
    const Outcome o = runScenario(pluginWithHook);
    ASSERT_TRUE(o.reatomized);
    EXPECT_EQ(o.voxel.material.palette_index, 1) << "a declined hook must leave the default untouched";
}

TEST(MacroReaggregate, OutputWrittenWithoutDirtying) {
    g = HookState{}; g.returnValue = true; g.write = true; g.writePalette = 9;
    const Outcome o = runScenario(pluginWithHook);
    ASSERT_TRUE(o.reatomized);
    EXPECT_EQ(o.voxel.material.palette_index, 9);
    EXPECT_FALSE(o.chunkDirty) << "a derived coarse value is rendered state, not a player edit";
}

TEST(MacroReaggregate, NoHookIsByteIdentical) {
    // A registered hook that always declines must leave the world exactly as if no hook
    // existed (this also pins that merely gathering the fine voxels has no side effects).
    g = HookState{}; g.returnValue = false;
    const Outcome withDeclined = runScenario(pluginWithHook);
    const Outcome without      = runScenario(pluginNoHook);
    ASSERT_FALSE(without.continentalBytes.empty());
    EXPECT_EQ(withDeclined.continentalBytes, without.continentalBytes);
}

TEST(MacroReaggregate, UnloadingThePluginRemovesTheHook) {
    PluginManager pm;
    const PluginId id = pm.wireInPlugin(pluginWithHook);
    ASSERT_EQ(pm.macroReaggregateHooks().size(), 1u);
    pm.unloadPlugin(id);
    EXPECT_TRUE(pm.macroReaggregateHooks().empty());
}
