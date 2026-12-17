#pragma once

// The engine's single voxel-edit choke point (roadmap Feature 3).
//
// WHY THIS EXISTS: this logic used to live inside net::NetworkManager, so (a) a host
// with no networking got a silent no-op from ctx.apply_edit, (b) simulation code was
// written with comments about "avoiding coupling to applyEdit", and (c) the
// commit-then-notify sequence was duplicated between the authority path and the
// client's committed-edit handler. EditPipeline depends only on World and
// PluginManager, so it can be owned by Engine (offline / single-player) or embedded in
// NetworkManager (multiplayer) with identical semantics.
//
// Pipeline stages for apply() on an authority (or offline) node:
//   1. client router      - if installed and it claims the edit (we are a client),
//                           forward the intent and stop; the authority decides.
//   2. authority policies - every registered policy runs in registration order;
//                           any `false` rejects the edit (policies STACK).
//   3. on_edit_received   - the single handler may Apply, Discard or Transform.
//   4. commitEdit()       - World::setVoxel, then on_voxel_modified.
//   5. broadcast          - only if step 4 succeeded, tell peers what was committed.
//
// commitEdit() is also what a client calls when the authority's committed-edit packet
// arrives: it skips stages 1-3 and 5 (policies already ran on the authority, and a
// client must not echo the edit back).

#include "WorldCoord.h"
#include "core/EditOrigin.h"
#include "plugin_api.h"  // PlayerId, Voxel

#include <functional>

class World;
class PluginManager;

class EditPipeline {
public:
    /// Forwards an edit intent to the authority. Returns true if it took the edit
    /// (we are a client), false to let the authority path run (we are not a client).
    using ClientRouter = std::function<bool(PlayerId source, WorldCoord pos, const Voxel& voxel)>;

    /// Notifies peers of a COMMITTED edit (receives the possibly-transformed voxel).
    using Broadcast = std::function<void(PlayerId source, WorldCoord pos, const Voxel& voxel)>;

    EditPipeline(World& world, PluginManager& pm) : world_(&world), pm_(&pm) {}

    void setClientRouter(ClientRouter fn) { clientRouter_ = std::move(fn); }
    void setBroadcast(Broadcast fn)       { broadcast_    = std::move(fn); }

    /// Runs the full pipeline. Returns true if the edit was committed locally or
    /// forwarded to the authority; false if a policy or on_edit_received rejected it,
    /// or the target chunk is not resident (nothing was written, no hook fired, no
    /// broadcast sent).
    bool apply(WorldCoord pos, const Voxel& voxel, PlayerId source,
               EditOrigin origin = EditOrigin::Player);

    /// Commit + on_voxel_modified only. Returns false (and fires nothing) if
    /// World::setVoxel fails because the chunk is not resident.
    bool commitEdit(WorldCoord pos, const Voxel& voxel, PlayerId source);

private:
    World*        world_;
    PluginManager* pm_;
    ClientRouter  clientRouter_;
    Broadcast     broadcast_;
};
