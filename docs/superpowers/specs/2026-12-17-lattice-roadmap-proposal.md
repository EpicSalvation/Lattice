# Lattice engine roadmap: final (condensed from the proposal as received)

Source: roadmap proposal pasted by the project owner on 2026-12-17, written against
repo commit `e7508ea`. The review corrections that supersede it are in
`docs/superpowers/plans/2026-12-17-lattice-roadmap.md` ("Review Corrections").

## Triage
Engine gaps: public headers and overlay seam; instanced non-voxel meshes; clip planes;
edit pipeline extraction; async/budgeted remeshing; spatial attachments (on demand);
save-blob seam. Thin engine seam + game layer: macro re-aggregation. Tiny engine fix:
fixed-step loop, tick unregister. External backend swap: mobile and Wayland.
Game layer (not engine): conduit graph, logistics solver, hibernation stepper, factory
designs, hazards, biology rules, tutorial. `PAIN-xxx` / `R` IDs stay in the game repo.

## Feature 7: public surface and overlay seam (first)
- Promote `World`, `Layer`, `PluginManager`, `DecompositionManager`, `WorldSave`, `Window`
  into `include/` before the new features. Abstract `Renderer` lacks `renderChunk`,
  `setAtlas`, highlight call (only on `BgfxRenderer`).
- Define the bgfx view layout from what exists: view 0 = sky, opaque chunks, highlight
  lines; view 1 = translucent chunks. Pick overlay IDs deliberately.
- Add a post-scene callback (or split `render()`) so ImGui/RmlUi can submit before
  `bgfx::frame()`.
- If the game is in-tree this can slip; if out-of-tree it blocks everything below.

## Feature 3: extract `EditPipeline` from `NetworkManager`
Why: `NetworkManager::init` creates a default `ENetTransport`; `ctx.apply_edit` is a
silent no-op until it installs the handler; commit-and-notify is written twice.
Design: engine-owned `EditPipeline` in `src/core`, depending only on `World` and
`PluginManager`. `Offline` is default; `Engine` installs `ctx.apply_edit` (plugin ABI
unchanged).
- `bool Engine::applyEdit(WorldCoord, const Voxel&, PlayerId = kLocalPlayer)`: if a client
  router is attached, forward the intent and return; else (1) `authorityPolicies`,
  (2) `on_edit_received` (Apply/Discard/Transform), (3) `commitEdit`, (4) broadcast via the
  attached authority interface only if `commitEdit` succeeded.
- `bool EditPipeline::commitEdit(WorldCoord, const Voxel&, PlayerId)`: `world_->setVoxel`
  (return false on failure), `CLEAR_ON_VOXEL_EDIT` attachment clearing (Feature 5),
  `on_voxel_modified`. The client's committed-edit handler calls it too.
Fixes: (1) stack `authorityPolicies` (remove `.clear()` at `PluginManager.cpp:536-541`,
update `plugin_api.h:1004-1006`; registration order, any `false` rejects; keep
`on_edit_received` single-handler). (2) Guard on the `setVoxel` result. (3) No new
`PreEditFilterFn`; game rules register as stacked policies. Update doc comments naming
`NetworkManager::applyEdit` in `plugin_api.h`, `PluginManager.h`, `PhysicsSystem.h`,
`architecture.md` §7 and §15. Run existing network and structural-cascade tests unmodified first.

## Save-blob seam
`WorldSave::saveBlob(name, bytes)` / `loadBlob(name)` for non-spatial game state.
Temp-file-and-rename; manifest/generation number written last as commit point. Engine
stores name, length, blob-format version, checksum; game owns schema inside the bytes.
Ship alone. Layer-keyed `WorldSave` is a separate `.vxc` version bump, deferred.

## Feature 8: hygiene
Fix uninitialized `previousTime` and `update(deltaTime)` in `gameLoop` (prefer removing
the threaded loop). `unregister_on_tick(HookHandle)` (ABI bump). Try GLFW Wayland first;
add SDL3 for mobile.

## Features 1 and 2: renderer additions (after Feature 7)
Instanced meshes: opaque `MeshHandle`, `submitInstances(MeshHandle, span<InstanceDesc>,
flags)`, no bgfx types in public headers, `InstanceDesc` holds a `WorldCoord` converted to
camera-local float; omit `custom_params`; asset baking deferred.
Clip planes: `setClipPlane(slot, pointOnPlane, normal)` virtual with default no-op; zero
normal disables; must reach chunk shader and instanced shader.

## Feature 4: remesh scheduling
Monotonic `Chunk` revision counter (`dirty()` stays "persist me"); workers need a chunk
snapshot (~115 KB at 16^3) or version check discarding stale results; trigger from the
revision counter (decomposition and `setVoxelNoDirty` writes bypass `on_voxel_modified`);
remesh neighbors only for translucent seams and cross-chunk light queries; handle-budget
policy calibrated to 16,384 buffers, fix `architecture.md:471`. Greedy meshing separate.

## Feature 5: spatial attachments (build on demand)
`AttachmentId`, `AttachmentShape {Cell3D, ChunkRecord, Column2D}`, `ColumnAxis`,
`AttachmentDesc`; dense/sparse internal; only `PERSISTENT` writes dirty a chunk; workers
never write live storage; v1 persists on terminal layers only; mesher reads via injected
query callback. Phases: Cell3D+ChunkRecord, then dense promotion, then Column2D.

## Feature 6: macro re-aggregation
`MacroReaggregateFn` called inside `reatomize`; writes coarse voxel with
`setVoxelNoDirty` or a transient `ChunkRecord` attachment. Cross-session persistence of
coarse state is a separate format feature.

## Sequencing
1. Feature 7, EditPipeline + stacked policies, save-blob seam, Feature 8 fixes.
2. Features 1 and 2, first game consumer shaping `InstanceDesc`.
3. Feature 4 (snapshots + revision counter), then Feature 6 hook.
4. On demand: Cell3D/ChunkRecord, dense promotion, Column2D; layer-keyed saves with a second terminal layer.
Not verified by the author: `LightQueryFn` thread safety, §13 fit for `EditPipeline`, GLFW
Wayland maturity, Blockbench geometry path, any plugin relying on policy overwrite.
