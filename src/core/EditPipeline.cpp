#include "core/EditPipeline.h"

#include "core/PluginManager.h"
#include "world/World.h"

namespace {

// Publishes the origin of the edit being processed through PluginManager for the
// duration of apply(), then restores the previous value. Restoring (rather than
// resetting to Player) matters because edits nest: an on_voxel_modified hook such as
// the structural cascade calls ctx.apply_edit, which re-enters apply() with
// Simulation origin while the outer Player edit is still being processed.
class OriginScope {
public:
    OriginScope(PluginManager& pm, EditOrigin origin)
        : pm_(pm), previous_(pm.currentEditOrigin()) { pm_.setCurrentEditOrigin(origin); }
    ~OriginScope() { pm_.setCurrentEditOrigin(previous_); }
    OriginScope(const OriginScope&)            = delete;
    OriginScope& operator=(const OriginScope&) = delete;
private:
    PluginManager& pm_;
    EditOrigin     previous_;
};

}  // namespace

bool EditPipeline::apply(WorldCoord pos, const Voxel& voxel, PlayerId source, EditOrigin origin) {
    OriginScope scope(*pm_, origin);

    // Stage 1: a client never decides an edit itself; it asks the authority and
    // waits for the committed broadcast to apply it back through commitEdit().
    if (clientRouter_ && clientRouter_(source, pos, voxel)) return true;

    // Stage 2: stacked authority policies. Copy the (small) list first so a policy
    // that unloads a plugin cannot invalidate the iteration.
    const auto policies = pm_->authorityPolicies();
    for (const auto& policy : policies) {
        if (policy.fn && !policy.fn(source, pos, &voxel, origin, policy.user_data))
            return false;  // silent rejection, as before
    }

    // Stage 3: on_edit_received is deliberately SINGLE-handler. Composing several
    // handlers' Transform results has no unambiguous order, so only the first
    // registered handler is consulted (registration keeps at most one anyway).
    Voxel committed = voxel;
    const auto& editHooks = pm_->editReceivedHooks();
    if (!editHooks.empty()) {
        Voxel transformed = voxel;
        const EditResolution res = editHooks[0].fn(source, pos, &voxel, &transformed,
                                                   editHooks[0].user_data);
        if (res == EditResolution::Discard) return false;
        if (res == EditResolution::Transform) committed = transformed;
    }

    // Stage 4. If the chunk is not resident the write did not happen, so we must
    // neither announce it to hooks nor to peers (the old code did both).
    if (!commitEdit(pos, committed, source)) return false;

    // Stage 5: tell peers what was actually committed.
    if (broadcast_) broadcast_(source, pos, committed);
    return true;
}

bool EditPipeline::commitEdit(WorldCoord pos, const Voxel& voxel, PlayerId source) {
    // Capture the previous value BEFORE writing; on_voxel_modified reports old and new.
    const Voxel oldVoxel = world_->getVoxel(pos);
    if (!world_->setVoxel(pos, voxel)) return false;

    // Reserved slot: Feature 5 (spatial attachments) will clear CLEAR_ON_VOXEL_EDIT
    // attachments here, after the write succeeds and before observers run, so a hook
    // that reads an attachment never sees data belonging to the voxel it replaced.

    // Iterate a copy: a hook may register/unregister hooks (e.g. unload a plugin).
    const auto hooks = pm_->voxelModifiedHooks();
    for (const auto& hook : hooks) {
        if (hook.fn) hook.fn(pos, &oldVoxel, &voxel, source, hook.user_data);
    }
    return true;
}
