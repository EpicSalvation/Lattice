// Engine::update is the ONLY way the engine advances. The old threaded
// Engine::start()/gameLoop() was removed (roadmap Task 4) because it ran the
// plugin tick hooks on a background thread while demos also called update()
// from the main thread: two unsynchronised callers of every plugin hook, and a
// `previousTime` that was read uninitialised on the first iteration.

#include "core/Engine.h"
#include "core/PluginManager.h"
#include "world/World.h"
#include "core/LayerConfig.h"

#include <gtest/gtest.h>

namespace {
double g_lastDt = -1.0;
int    g_calls  = 0;
void recordTick(double dt, void*) { g_lastDt = dt; ++g_calls; }
int initRecord(PluginContext* ctx) { ctx->register_on_tick(ctx, recordTick, nullptr); return 0; }
}  // namespace

TEST(EngineLoop, UpdateAdvancesTickHooksWithGivenDt) {
    LayerDef d; d.name = "terrain"; d.voxel_size_m = 1.0;
    d.mode = VoxelMode::terminal; d.chunk_size_voxels = 8;
    World world(d);
    PluginManager pm;
    Engine engine;
    engine.init(pm, world);
    pm.wireInPlugin(initRecord);

    g_lastDt = -1.0; g_calls = 0;
    engine.update(0.25);
    EXPECT_EQ(g_calls, 1);
    EXPECT_DOUBLE_EQ(g_lastDt, 0.25);      // exactly the caller's dt, no internal clock
    EXPECT_DOUBLE_EQ(engine.getDeltaTime(), 0.25);
    engine.update(0.5);
    EXPECT_EQ(g_calls, 2);
    EXPECT_DOUBLE_EQ(g_lastDt, 0.5);
}
