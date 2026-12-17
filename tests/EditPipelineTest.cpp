// EditPipeline: the engine-owned edit choke point, extracted from NetworkManager
// (roadmap Feature 3). Headless: World + PluginManager only, no transport.
//
// What these tests pin down, and why:
//  - authority policies STACK (any false rejects) instead of the last one silently
//    replacing the others, so a game can layer rules (build ceiling, bedrock, ...)
//    on top of a multiplayer-authority plugin without them erasing each other;
//  - an edit to a non-resident chunk is a failure, not a success: no hooks fire and
//    nothing is broadcast (previously the hooks fired and peers were told anyway);
//  - ctx.apply_edit works with NO NetworkManager attached (previously a silent no-op);
//  - the client's committed-edit path (commitEdit) skips policies and never echoes.

#include <gtest/gtest.h>

#include "core/EditPipeline.h"
#include "core/Engine.h"
#include "core/PluginManager.h"
#include "world/World.h"
#include "world/Voxel.h"

#include <string>
#include <vector>

namespace {

LayerDef terrainLayer() {
    LayerDef d;
    d.name              = "terrain";
    d.voxel_size_m      = 1.0;
    d.mode              = VoxelMode::terminal;
    d.chunk_size_voxels = 8;
    return d;
}

Voxel mat(uint8_t palette) {
    Voxel v;
    v.material.density       = 1000.0f;
    v.material.palette_index = palette;
    return v;
}

constexpr uint8_t kPaletteOf(const Voxel& v) { return v.material.palette_index; }

// Resident coordinate (chunk 0,0,0 is loaded) and a non-resident one (chunk 12,0,0).
const WorldCoord kResident(1.5, 1.5, 1.5);
const WorldCoord kNonResident(100.5, 1.5, 1.5);

// Shared per-test log; plugins are plain C function pointers so they report here.
std::vector<std::string> g_log;
PluginContext*           g_ctx = nullptr;     // captured so a test can call ctx->apply_edit
EditResolution           g_resolution = EditResolution::Apply;
Voxel                    g_transformTo;

struct EditPipelineTest : ::testing::Test {
    World         world{terrainLayer()};
    PluginManager pm;
    EditPipelineTest() {
        world.loadChunk(ChunkCoord{0, 0, 0}, nullptr);
        pm.setWorld(&world);
        g_log.clear();
        g_ctx = nullptr;
        g_resolution = EditResolution::Apply;
    }
};

// ---- policies -----------------------------------------------------------------
bool allowA(PlayerId, WorldCoord, const Voxel*, EditOrigin, void*) { g_log.push_back("A"); return true; }
bool allowB(PlayerId, WorldCoord, const Voxel*, EditOrigin, void*) { g_log.push_back("B"); return true; }
bool rejectC(PlayerId, WorldCoord, const Voxel*, EditOrigin, void*) { g_log.push_back("C"); return false; }
// Logs the origin the pipeline hands to the policy (ABI 4: passed as an argument,
// so a game rule needs no engine query and nested edits cannot confuse it).
bool logOrigin(PlayerId, WorldCoord, const Voxel*, EditOrigin origin, void*) {
    g_log.push_back(origin == EditOrigin::Player ? "player" : "sim");
    return true;
}
// A "build ceiling" game rule: players may not place voxels above y = 10, but the
// engine's own simulation edits (collapse, fluid) must still go through.
bool ceilingPlayersOnly(PlayerId, WorldCoord pos, const Voxel*, EditOrigin origin, void*) {
    return !(origin == EditOrigin::Player && pos.value.y > 10.0);
}

int initAllowA(PluginContext* c)   { c->register_authority_policy(c, allowA, nullptr); return 0; }
int initAllowB(PluginContext* c)   { c->register_authority_policy(c, allowB, nullptr); return 0; }
int initRejectC(PluginContext* c)  { c->register_authority_policy(c, rejectC, nullptr); return 0; }
// One plugin registering twice: with the old overwrite behaviour only B survived.
int initAB(PluginContext* c) {
    c->register_authority_policy(c, allowA, nullptr);
    c->register_authority_policy(c, allowB, nullptr);
    return 0;
}

// ---- edit-received + modified hooks ---------------------------------------------
EditResolution onEdit(PlayerId, WorldCoord, const Voxel*, Voxel* out, void*) {
    if (g_resolution == EditResolution::Transform) *out = g_transformTo;
    return g_resolution;
}
void onModified(WorldCoord, const Voxel*, const Voxel* nv, PlayerId src, void*) {
    g_log.push_back("mod:" + std::to_string(nv->material.palette_index) + ":" + std::to_string(src));
}
int initHooks(PluginContext* c) {
    c->register_on_edit_received(c, onEdit, nullptr);
    c->register_on_voxel_modified(c, onModified, nullptr);
    return 0;
}
int initModifiedOnly(PluginContext* c) {
    c->register_on_voxel_modified(c, onModified, nullptr);
    return 0;
}
int initCaptureCtx(PluginContext* c) { g_ctx = c; return 0; }

}  // namespace

// ---- failure semantics ----------------------------------------------------------

TEST_F(EditPipelineTest, NonResidentChunkReturnsFalseAndFiresNothing) {
    pm.wireInPlugin(initModifiedOnly);
    EditPipeline pipe(world, pm);
    int broadcasts = 0;
    pipe.setBroadcast([&](PlayerId, WorldCoord, const Voxel&) { ++broadcasts; });

    EXPECT_FALSE(pipe.apply(kNonResident, mat(5), kLocalPlayer));
    EXPECT_TRUE(g_log.empty()) << "on_voxel_modified must not fire for a failed commit";
    EXPECT_EQ(broadcasts, 0) << "peers must not be told about an edit that never happened";
}

TEST_F(EditPipelineTest, CommitEditReturnsFalseWithoutHooksWhenNotResident) {
    pm.wireInPlugin(initModifiedOnly);
    EditPipeline pipe(world, pm);
    EXPECT_FALSE(pipe.commitEdit(kNonResident, mat(5), kLocalPlayer));
    EXPECT_TRUE(g_log.empty());
}

// ---- policy stacking ------------------------------------------------------------

TEST_F(EditPipelineTest, PoliciesStackInRegistrationOrderAndAnyFalseRejects) {
    pm.wireInPlugin(initAllowA);
    pm.wireInPlugin(initRejectC);
    pm.wireInPlugin(initAllowB);   // evaluation stops at the first false, so B never runs
    EditPipeline pipe(world, pm);

    EXPECT_FALSE(pipe.apply(kResident, mat(7), kLocalPlayer));
    EXPECT_EQ((std::vector<std::string>{"A", "C"}), g_log);
    EXPECT_NE(kPaletteOf(world.getVoxel(kResident)), 7) << "rejected edit must not commit";
}

TEST_F(EditPipelineTest, SecondRegistrationDoesNotEraseFirst) {
    pm.wireInPlugin(initAB);
    ASSERT_EQ(pm.authorityPolicies().size(), 2u);
    EditPipeline pipe(world, pm);
    EXPECT_TRUE(pipe.apply(kResident, mat(3), kLocalPlayer));
    EXPECT_EQ((std::vector<std::string>{"A", "B"}), g_log);
}

TEST_F(EditPipelineTest, UnloadRemovesOnlyThatPluginsPolicy) {
    const PluginId rej = pm.wireInPlugin(initRejectC);
    pm.wireInPlugin(initAllowB);
    EditPipeline pipe(world, pm);

    EXPECT_FALSE(pipe.apply(kResident, mat(2), kLocalPlayer));   // C rejects
    g_log.clear();
    ASSERT_TRUE(pm.unloadPlugin(rej));
    EXPECT_TRUE(pipe.apply(kResident, mat(2), kLocalPlayer));    // only B remains
    EXPECT_EQ((std::vector<std::string>{"B"}), g_log);
}

// ---- on_edit_received -----------------------------------------------------------

TEST_F(EditPipelineTest, DiscardFromOnEditReceivedSkipsCommit) {
    pm.wireInPlugin(initHooks);
    g_resolution = EditResolution::Discard;
    EditPipeline pipe(world, pm);
    EXPECT_FALSE(pipe.apply(kResident, mat(9), kLocalPlayer));
    EXPECT_NE(kPaletteOf(world.getVoxel(kResident)), 9);
    EXPECT_TRUE(g_log.empty());
}

TEST_F(EditPipelineTest, TransformCommitsAndBroadcastsTheTransformedVoxel) {
    pm.wireInPlugin(initHooks);
    g_resolution  = EditResolution::Transform;
    g_transformTo = mat(11);
    EditPipeline pipe(world, pm);
    uint8_t broadcastPalette = 0;
    pipe.setBroadcast([&](PlayerId, WorldCoord, const Voxel& v) { broadcastPalette = v.material.palette_index; });

    EXPECT_TRUE(pipe.apply(kResident, mat(9), /*source=*/4));
    EXPECT_EQ(kPaletteOf(world.getVoxel(kResident)), 11);
    EXPECT_EQ(broadcastPalette, 11) << "peers must receive what was committed, not what was proposed";
    EXPECT_EQ((std::vector<std::string>{"mod:11:4"}), g_log);
}

// ---- client routing / committed edits --------------------------------------------

TEST_F(EditPipelineTest, ClientRouterForwardsAndDoesNotCommit) {
    pm.wireInPlugin(initModifiedOnly);
    EditPipeline pipe(world, pm);
    int routed = 0;
    pipe.setClientRouter([&](PlayerId, WorldCoord, const Voxel&) { ++routed; return true; });

    const uint8_t before = kPaletteOf(world.getVoxel(kResident));
    EXPECT_TRUE(pipe.apply(kResident, mat(6), kLocalPlayer)) << "forwarded counts as accepted";
    EXPECT_EQ(routed, 1);
    EXPECT_EQ(kPaletteOf(world.getVoxel(kResident)), before) << "client must not predict-commit";
    EXPECT_TRUE(g_log.empty());
}

TEST_F(EditPipelineTest, RouterReturningFalseFallsThroughToAuthorityPath) {
    EditPipeline pipe(world, pm);
    pipe.setClientRouter([](PlayerId, WorldCoord, const Voxel&) { return false; });  // "not a client"
    EXPECT_TRUE(pipe.apply(kResident, mat(6), kLocalPlayer));
    EXPECT_EQ(kPaletteOf(world.getVoxel(kResident)), 6);
}

TEST_F(EditPipelineTest, CommitEditSkipsPoliciesAndNeverBroadcasts) {
    pm.wireInPlugin(initRejectC);          // would reject everything on the authority path
    pm.wireInPlugin(initModifiedOnly);
    EditPipeline pipe(world, pm);
    int broadcasts = 0;
    pipe.setBroadcast([&](PlayerId, WorldCoord, const Voxel&) { ++broadcasts; });

    EXPECT_TRUE(pipe.commitEdit(kResident, mat(8), /*source=*/3));
    EXPECT_EQ(kPaletteOf(world.getVoxel(kResident)), 8);
    EXPECT_EQ(broadcasts, 0) << "a committed edit arriving at a client must not be echoed";
    EXPECT_EQ((std::vector<std::string>{"mod:8:3"}), g_log);
}

// ---- origin ----------------------------------------------------------------------

TEST_F(EditPipelineTest, PolicyCanTellPlayerEditsFromSimulationEdits) {
    pm.wireInPlugin([](PluginContext* c) {
        c->register_authority_policy(c, logOrigin, nullptr);
        return 0;
    });
    EditPipeline pipe(world, pm);
    pipe.apply(kResident, mat(2), kLocalPlayer, EditOrigin::Player);
    pipe.apply(kResident, mat(3), kLocalPlayer, EditOrigin::Simulation);
    EXPECT_EQ((std::vector<std::string>{"player", "sim"}), g_log);
}

TEST_F(EditPipelineTest, CeilingRuleRejectsPlayersButNotSimulation) {
    pm.wireInPlugin([](PluginContext* c) {
        c->register_authority_policy(c, ceilingPlayersOnly, nullptr);
        return 0;
    });
    EditPipeline pipe(world, pm);
    const WorldCoord high(1.5, 12.5, 1.5);   // chunk {0,1,0}; make it resident
    world.loadChunk(ChunkCoord{0, 1, 0}, nullptr);
    EXPECT_FALSE(pipe.apply(high, mat(2), kLocalPlayer, EditOrigin::Player));
    EXPECT_TRUE(pipe.apply(high, mat(2), kLocalPlayer, EditOrigin::Simulation));
}

TEST_F(EditPipelineTest, OriginIsRestoredAfterNestedApply) {
    // A voxel-modified hook that applies another (simulation) edit — the structural
    // cascade pattern — must not leave the outer edit believing it is a simulation edit.
    static EditPipeline* s_pipe = nullptr;
    static std::vector<EditOrigin> s_seen;
    s_seen.clear();
    EditPipeline pipe(world, pm);
    s_pipe = &pipe;
    pm.registerEngineVoxelModifiedHook(
        [](WorldCoord, const Voxel*, const Voxel* nv, PlayerId, void* user) {
            auto* mgr = static_cast<PluginManager*>(user);
            s_seen.push_back(mgr->currentEditOrigin());
            if (nv->material.palette_index == 2)   // only the outer edit recurses
                s_pipe->apply(WorldCoord(2.5, 1.5, 1.5), mat(3), kLocalPlayer, EditOrigin::Simulation);
        }, &pm);
    pipe.apply(kResident, mat(2), kLocalPlayer, EditOrigin::Player);
    ASSERT_EQ(s_seen.size(), 2u);
    EXPECT_EQ(s_seen[0], EditOrigin::Player);       // outer hook
    EXPECT_EQ(s_seen[1], EditOrigin::Simulation);   // nested hook
    EXPECT_EQ(pm.currentEditOrigin(), EditOrigin::Player) << "back to the default once idle";
}

// ---- no NetworkManager ------------------------------------------------------------

TEST_F(EditPipelineTest, PluginApplyEditWorksWithNoNetworkManager) {
    Engine engine;
    engine.init(pm, world);
    pm.wireInPlugin(initCaptureCtx);
    ASSERT_NE(g_ctx, nullptr);

    Voxel v = mat(13);
    g_ctx->apply_edit(g_ctx, kResident, &v);   // used to be a silent no-op without a NetworkManager
    EXPECT_EQ(kPaletteOf(world.getVoxel(kResident)), 13);
}

TEST_F(EditPipelineTest, EngineApplyEditRunsFullPipelineOffline) {
    Engine engine;
    engine.init(pm, world);
    pm.wireInPlugin(initRejectC);
    EXPECT_FALSE(engine.applyEdit(kResident, mat(4)));   // policy rejects
    EXPECT_NE(kPaletteOf(world.getVoxel(kResident)), 4);
}

TEST_F(EditPipelineTest, EngineApplyEditCommitsWhenAllowed) {
    Engine engine;
    engine.init(pm, world);
    EXPECT_TRUE(engine.applyEdit(kResident, mat(4)));
    EXPECT_EQ(kPaletteOf(world.getVoxel(kResident)), 4);
}
