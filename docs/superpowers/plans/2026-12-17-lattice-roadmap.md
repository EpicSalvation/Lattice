# Lattice Roadmap (Phases 1-3) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Close the engine gaps a 3D logistics game (Mindustry/Satisfactory/Factorio-style) needs: public API surface, a single engine-owned edit pipeline, a save-blob seam, loop/ABI hygiene, instanced meshes, clip planes, budgeted async remeshing, and a macro re-aggregation hook.

**Architecture:** Additive, phase-gated changes to the existing C++20 engine. Edit commit logic moves out of `NetworkManager` into an engine-owned `EditPipeline` (World + PluginManager only). Renderer features extend the abstract `Renderer` with default no-op virtuals so existing scenes are byte-identical. Feature 5 (attachments), layer-keyed saves, SDL3/mobile are **out of scope** (on-demand / separate plan).

**Tech Stack:** C++20, CMake, bgfx, GLFW 3.4, GoogleTest (`voxel-engine-tests`), ENet.

**Spec:** `docs/superpowers/specs/2026-12-17-lattice-roadmap-proposal.md` (condensed proposal). Where it conflicts with "Review Corrections" below, the corrections win.

## Global Constraints

- Languages: C++ (engine) and Python only for tooling. Code is **aggressively commented**: every new section says *why it exists*, *how it works* if novel, and *what problem it solves* if it fixes one (owner preference).
- No bgfx, GLFW or ENet types in `include/` (architecture.md §12).
- `ctx.apply_edit` plugin ABI signature unchanged by the EditPipeline work.
- Edit ABI/struct changes bump `VOXEL_PLUGIN_ABI_VERSION` (currently `3`, `include/plugin_api.h:1293`).
- Existing tests (`EditReplicationTest`, `StructuralCascadeTest`, `PhysicsCascadeTest`, `NetworkTransportTest`, `JoinHandshakeTest`, `InterestManagementTest`) must pass **unmodified** after each task that touches edits.
- `World::setVoxel(const WorldCoord&, const Voxel&)` returns `bool` (false = chunk not resident).
- Develop on branch `claude/hopeful-franklin-etaway`; no PR unless asked.
- Build/test: `cmake -S . -B build -G Ninja && cmake --build build -j4 && ctest --test-dir build --output-on-failure` (sources are `GLOB_RECURSE`: re-run `cmake` after adding files).

## Review Corrections (supersede the proposal)

1. `architecture.md:471` still says bgfx caps at 4096; `CMakeLists.txt:50-51` already raises it to 16384. Doc fix only (Task 7).
2. `WorldSave::saveChunk` (`src/io/ChunkPersistence.cpp:271`) truncates in place: **not atomic today**. A blob "commit point" is meaningless unless chunk writes become atomic too (Task 3 does both).
3. Policies receive only `(PlayerId, WorldCoord, const Voxel*)`, and plugin `ctx.apply_edit` edits are attributed to `kLocalPlayer`. So stacked game-rule policies (build ceiling, bedrock) will also reject **simulation-originated** edits (structural collapse, fluid `flow`). Task 2 adds an edit-origin so policies can tell them apart.
4. `LightingSystem`/`FieldOverlay` have no synchronization, so `LightQueryFn` is **not** safe from worker threads. Async remesh (Task 8) must pre-sample light on the main thread or mesh without light. Also `ChunkMesh::build` passes no `light_query` today, so lighting is not in the live mesh path.
5. A revision counter must be bumped by `setVoxel`, `setVoxelNoDirty`, and direct `Chunk::data()/at()` writers (generators, decomposition merge); the plan audits those writers (Task 8).
6. "Promote headers" drags ~15 transitive headers (`Voxel.h`, `Chunk.h`, `ChunkCoordMath.h`, `Recipe.h`, `EngineConfig.h`, `Tuning.h`, `LODManager.h`, `MacroVoxel.h`, `DecompositionWorker.h`) into the committed API; architecture.md §12 must be rewritten to match.
7. Proposal's stage numbering in §3 is inconsistent (4 authority stages, "stages 3-5"); this plan defines them explicitly in Task 2.
8. SDL3/mobile is not "hygiene"; excluded. Wayland is in (Task 5) but unverifiable headless.

## Human Prerequisites (must be settled before the named task)

| # | Decision / action | Blocks |
|---|---|---|
| H1 | Is the game in-tree or out-of-tree? Out-of-tree => Task 1 is first and blocking; in-tree => may slip after Task 3. | Order of Task 1 |
| H2 | **Both ImGui and RmlUi are supported** (RmlUi for player-facing UI, ImGui for dev/debug tools); the seam is multi-pass and library-agnostic. Nothing to decide except H8. | Nothing |
| H8 | **Resolved: yes, ship sample adapters in `contrib/ui-adapters/`** (Task 1 Step 9). Still open: font choice for the RmlUi sample (use an OFL/Apache-licensed font, record it in `THIRD-PARTY-LICENSES.md`); FreeType is a transitive dependency. | Task 1 Step 9 only |
| H3 | Accept that promoted headers become committed API (stability promise) and the ABI bump to 4 forces recompiling external plugins. | Tasks 1, 4 |
| H4 | Policy for existing saves: blob seam is additive (no `.vxc` bump). Confirm no `.vxc` change is wanted now. | Task 3 |
| H5 | Test on a real Wayland session and a real GPU (CI container cannot render). | Task 5 verification, Tasks 6-7 visual checks |
| H6 | **Resolved: generic design.** `InstanceDesc` = position (WorldCoord) + rotation (quat) + scale (vec3) + ABGR tint, no game-specific tuning. Per-frame ceiling ~500k instances (transient pool). | Nothing |
| H7 | Confirm rule for `on_edit_received`: single-handler stays (spec). | Task 2 |

## Review Focus

- ImGui and RmlUi both active: a click on a UI widget must not also trigger gameplay input; closing one pass must not disturb the other's view (Task 1 tests).
- Edit to a non-resident chunk: no hooks fire, no broadcast, returns false (Task 2 test).
- Two plugins register authority policies; second must not erase first; unloading one removes only its own (Task 2 test).
- Policy rejects a game-rule edit but not an engine-simulation edit when origin is `Simulation` (Task 2 test).
- Crash between chunk save and blob save leaves a detectably stale generation (Task 3 test).
- `setClipPlane` with zero normal leaves frame output unchanged (Task 6 test on plane math; visual check H5).
- Stale async mesh result (chunk edited while worker ran) is discarded, never uploaded (Task 8 test).

---

### Task 1: Promote public headers and add overlay seam (Feature 7)

**Files:**
- Move (`git mv`, keep subdir): `src/world/{World,Layer,Chunk,ChunkCoordMath,Voxel,Recipe,MacroVoxel,LODManager,DecompositionWorker,DecompositionManager}.h` → `include/world/`; `src/core/{PluginManager,Tuning}.h` → `include/core/`; `src/core/EngineConfig.h` is already in `include/core/`; `src/io/ChunkPersistence.h` → `include/io/`; `src/platform/Window.h` → `include/platform/`.
- Modify: `include/renderer/Renderer.h`, `src/renderer/BgfxRenderer.{h,cpp}`, `docs/architecture.md` §12
- Test: `tests/PublicHeadersTest.cpp` (new), `tests/OverlayViewTest.cpp` (new)

**Interfaces:**
- Produces (in `include/renderer/Overlay.h`, no bgfx types):
  - `using OverlayHandle = uint32_t;` (0 = invalid)
  - `struct OverlayPass { std::function<void(uint16_t viewId, int width, int height)> submit; int order; };` Lower `order` draws first (convention: ImGui debug tools at 100, RmlUi game UI at 0, so debug draws on top of game UI).
  - `virtual OverlayHandle Renderer::addOverlayPass(OverlayPass pass) { return 0; }` and `virtual void Renderer::removeOverlayPass(OverlayHandle) {}`
  - Each pass gets its **own** view ID, allocated by the renderer starting at 2 and ascending in `order`; the renderer sets `setViewRect` and view mode `Sequential` for each, and calls every pass once per `render()` after views 0 and 1 are submitted and before `bgfx::frame()` (`BgfxRenderer.cpp:558`). Passes must set their own bgfx state, programs and scissor; the engine guarantees nothing about state left by a previous pass.
  - Input routing, in `include/platform/InputCapture.h`: `class InputCapture { public: void registerConsumer(int priority, std::function<bool(const InputEvent&)> consumeIfHandled); bool dispatch(const InputEvent&); };` Events go to consumers in descending priority; the first to return true swallows the event so gameplay never sees a click on a UI widget. `Window` feeds it before the game's own input plugins.
  - The engine itself links neither ImGui nor RmlUi; adapters live in the game repo or an optional `contrib/` sample (see Step 9).

- [ ] **Step 1: Write failing test `PublicHeadersTest.PromotedHeadersCompileWithoutSrcInclude`** — a TU compiled with ONLY `include/` on its path (add an `OBJECT` library target `public-headers-check` in CMake linking `voxel-engine` PUBLIC include only, no `src`) that `#include`s `world/World.h`, `core/PluginManager.h`, `world/DecompositionManager.h`, `io/ChunkPersistence.h`, `platform/Window.h` and asserts `sizeof(World) > 0`.
- [ ] **Step 2: Run build; expect failure** (`world/World.h: No such file`).
- [ ] **Step 3: `git mv` the headers; rewrite internal includes to `world/...`, `core/...` style; fix every `#include "Voxel.h"`-style same-dir include.** Keep `.cpp` files in `src/`. Strip bgfx/GLFW/ENet from every moved header (grep `bgfx|GLFW|enet` over `include/` must be empty).
- [ ] **Step 4: Write failing tests** using a fake `Renderer` subclass that mirrors the real allocation logic through a shared pure helper `allocateOverlayViews(std::vector<OverlayPass>&) -> std::vector<uint16_t>`: `OverlayViewTest.TwoPassesGetDistinctAscendingViewIdsFrom2`, `OverlayViewTest.OrderControlsDrawSequence` (RmlUi order 0 submits before ImGui order 100 regardless of registration order), `OverlayViewTest.RemovedPassNotCalled`, `OverlayViewTest.EachPassCalledOncePerRender`; and `InputCaptureTest.HigherPriorityConsumerSwallowsEvent`, `InputCaptureTest.UnhandledEventFallsThrough`, `InputCaptureTest.UnregisteredConsumerIgnored`.
- [ ] **Step 5: Implement `Overlay.h`, the two virtuals (default no-op) in `Renderer`, the BgfxRenderer override, `allocateOverlayViews`, and `InputCapture`,** with a comment documenting the view layout: view 0 = sky + opaque chunks + highlight lines, view 1 = translucent chunks, 2+ = overlay passes in `order`. Check how `Window` currently surfaces input (not verified at plan time) and add the `InputCapture` feed there.
- [ ] **Step 6: Update `docs/architecture.md` §12 (lines ~674-691, "deliberately still private" paragraph) to list the newly committed headers.**
- [ ] **Step 7: Full build + `ctest`; expect all pass.**
- [ ] **Step 8: Commit** `git commit -m "Promote core headers to include/ and add multi-pass overlay seam"`
- [ ] **Step 9 (optional, after H8): add `contrib/ui-adapters/` with a minimal ImGui adapter and a minimal RmlUi adapter** (each ~one file: bgfx render backend registered via `addOverlayPass`, input forwarded via `InputCapture`), built only with `-DLATTICE_BUILD_UI_ADAPTERS=ON` so the engine has no hard dependency on either. A smoke demo shows both on screen at once.

### Task 2: EditPipeline extraction with stacked policies (Feature 3)

**Files:**
- Create: `include/core/EditPipeline.h`, `src/core/EditPipeline.cpp`
- Modify: `src/net/NetworkManager.{h,cpp}`, `src/core/PluginManager.{h,cpp}`, `include/core/Engine.{h}`, `src/core/Engine.cpp`, `include/plugin_api.h`, `src/simulation/PhysicsSystem.h`, `docs/architecture.md` §7, §13, §15
- Test: `tests/EditPipelineTest.cpp` (new)

**Interfaces:**
- Produces:
  - `enum class EditOrigin : uint8_t { Player, Simulation };` in `EditPipeline.h`
  - `class EditPipeline { public: EditPipeline(World&, PluginManager&); bool apply(WorldCoord, const Voxel&, PlayerId, EditOrigin = EditOrigin::Player); bool commitEdit(WorldCoord, const Voxel&, PlayerId); void setClientRouter(std::function<void(PlayerId, WorldCoord, const Voxel&)>); void setBroadcast(std::function<void(PlayerId, WorldCoord, const Voxel&)>); };`
  - `bool Engine::applyEdit(WorldCoord, const Voxel&, PlayerId = kLocalPlayer)`
  - Policy stacking: `PluginManager::authorityPolicies()` returns all, in registration order.
- Origin plumbing without an ABI break: `ctx.apply_edit` (plugin edits) calls `apply(..., EditOrigin::Simulation)`; `AuthorityPolicyFn` signature is unchanged, and `PluginManager` exposes `EditOrigin currentEditOrigin() const` that a policy may query via a new `ctx` function added in Task 4's ABI bump (until then policies see Player-origin behavior only; document this).

- [ ] **Step 1: Run existing network + cascade tests unmodified; record baseline passing** (`ctest -R "EditReplication|StructuralCascade|PhysicsCascade|NetworkTransport|JoinHandshake|InterestManagement"`).
- [ ] **Step 2: Write failing tests in `EditPipelineTest.cpp`:**
  - `EditPipelineTest.NonResidentChunkReturnsFalseAndFiresNothing` (hook counter stays 0, broadcast counter 0)
  - `EditPipelineTest.PoliciesStackAndAnyFalseRejects` (two registered policies, second returns false → voxel unchanged; both invoked in order)
  - `EditPipelineTest.SecondRegistrationDoesNotEraseFirst`
  - `EditPipelineTest.UnloadRemovesOnlyOwnersPolicy`
  - `EditPipelineTest.DiscardFromOnEditReceivedSkipsCommit`, `...TransformCommitsTransformedVoxel`
  - `EditPipelineTest.ClientRouterForwardsAndDoesNotCommit`
  - `EditPipelineTest.CommitEditSkipsPoliciesAndBroadcast` (client committed-edit path)
  - `EditPipelineTest.ApplyEditWorksWithNoNetworkManager` (fixes silent no-op)
- [ ] **Step 3: Run; expect FAIL (class undefined).**
- [ ] **Step 4: Implement `EditPipeline`** by moving the bodies of `NetworkManager::applyEdit` / `commitAndBroadcast` (`NetworkManager.cpp:160-235`) and the client handler tail (`:481-495`). `commitEdit` must capture `old_voxel` before `setVoxel`, return `false` without firing hooks if `setVoxel` returns false. Leave a clearly commented no-op slot for Feature 5's `CLEAR_ON_VOXEL_EDIT`.
- [ ] **Step 5: Remove `.clear()` from `register_authority_policy` (`PluginManager.cpp:536-541`) and the "already registered; overwriting" warning; update the comment at `plugin_api.h:1004-1006`.** Keep `register_on_edit_received` single-handler and say so in its doc comment.
- [ ] **Step 6: Rewire `NetworkManager`** to own no commit logic: its `applyEdit` becomes the client-router/broadcast adapter registered on `EditPipeline`; `Engine` constructs `EditPipeline` and calls `pm.setEditHandler` (replacing `NetworkManager::init`'s call at `NetworkManager.cpp:44`).
- [ ] **Step 7: Audit `plugins/server-authority/plugin.cpp:80` (only in-tree registrant; registers once, so stacking is safe) and tutorial `docs/tutorials/11-multiplayer.md` lines ~112/376; update wording that says "one policy".**
- [ ] **Step 8: Update doc comments naming `NetworkManager::applyEdit`** (`plugin_api.h`, `PluginManager.h:289-291`, `PhysicsSystem.h:28,38`, `architecture.md` §7/§15) and add `EditPipeline` to the §13 dependency map (depends on: World, PluginManager; must NOT depend on: NetworkManager, Renderer).
- [ ] **Step 9: Run full `ctest`; expect all pass including the Step 1 tests unmodified.**
- [ ] **Step 10: Commit** `git commit -m "Extract EditPipeline from NetworkManager; stack authority policies"`

### Task 3: Atomic chunk writes and save-blob seam

**Files:**
- Modify: `include/io/ChunkPersistence.h`, `src/io/ChunkPersistence.cpp`, `docs/save-format-versioning.md`
- Test: `tests/ChunkPersistenceTest.cpp` (add cases; existing cases untouched)

**Interfaces:**
- Produces on `WorldSave`: `bool saveBlob(const std::string& name, const std::vector<uint8_t>& bytes, uint32_t blobFormatVersion) const;` `std::optional<std::vector<uint8_t>> loadBlob(const std::string& name) const;` `bool commitGeneration() const;` (writes `manifest.vxm` last: generation counter + per-blob name/length/version/CRC32) `uint64_t committedGeneration() const;` `bool isConsistent() const;` (false when chunk files or blobs are newer than manifest).

- [ ] **Step 1: Write failing tests:** `SaveBlobTest.RoundTrip`, `SaveBlobTest.ChecksumMismatchReturnsNullopt` (flip a byte on disk), `SaveBlobTest.NoTempFilesLeftBehind`, `SaveBlobTest.InterruptedSaveIsDetectable` (call `saveDirtyChunks`, skip `commitGeneration`, assert `!isConsistent()`), `ChunkPersistenceTest.SaveChunkIsAtomic` (target path never observed truncated: write to `<path>.tmp` then `rename`).
- [ ] **Step 2: Run; expect FAIL.**
- [ ] **Step 3: Make `saveChunk` write `<path>.tmp` then `std::filesystem::rename`** (fixes the in-place truncate at `ChunkPersistence.cpp:273`).
- [ ] **Step 4: Implement blob + manifest API above** (blob files `blob_<name>.vxb`; CRC32 helper local to the file; do NOT touch `.vxc` version 2).
- [ ] **Step 5: Document in `docs/save-format-versioning.md`** the blob/manifest files and that `.vxc` is unchanged.
- [ ] **Step 6: Full `ctest`; commit** `git commit -m "Atomic chunk saves and WorldSave blob seam"`

### Task 4: Loop and tick hygiene (Feature 8, part 1; ABI 3→4)

**Files:**
- Modify: `include/core/Engine.h`, `src/core/Engine.cpp`, `include/plugin_api.h`, `src/core/PluginManager.{h,cpp}`, `templates/plugin/*`, `docs/tutorials/*` mentioning ABI
- Test: `tests/PluginManagerTest.cpp` (add), `tests/EngineLoopTest.cpp` (new)

**Interfaces:**
- Produces: `using HookHandle = uint32_t;` ; `HookHandle (*register_on_tick)(PluginContext*, OnTickFn, void*)` (now returns a handle; **this changes an existing signature**, hence the bump) ; `void (*unregister_on_tick)(PluginContext*, HookHandle)` ; `VOXEL_PLUGIN_ABI_VERSION = 4`.
- Decision (documented in the commit): remove `Engine::start()/stop()/gameLoop()/previousTime` rather than patch; demos that call `engine.start()` (`demos/01,02,04,11,22`) switch to calling `engine.update(dt)` in their own loops (most already do).

- [ ] **Step 1: Write failing tests:** `PluginManagerTest.UnregisterOnTickStopsCallbacks`, `PluginManagerTest.UnregisterUnknownHandleIsNoop`, `PluginManagerTest.AbiMismatchRejectsVersion3Plugin` (the existing `test-plugin-badabi` fixture should be repointed to version 3), `EngineLoopTest.UpdateAdvancesTickHooksWithGivenDt`.
- [ ] **Step 2: Run; expect FAIL.**
- [ ] **Step 3: Implement handles + unregister; bump ABI; delete the thread loop and update the 5 demos.** Verify with `grep -rn "engine.start\|engine.stop" demos` returning nothing.
- [ ] **Step 4: Full `ctest`; commit** `git commit -m "ABI 4: on_tick unregister; remove racy threaded game loop"`

### Task 5: Wayland window path (Feature 8, part 2)

**Files:**
- Modify: `src/platform/Window.cpp`, `include/platform/NativeWindowHandles.h`, `docs/architecture.md:453`
- Test: `tests/WindowPlatformSelectTest.cpp` (new; pure function)

**Interfaces:**
- Produces: `platform::LinuxBackend platform::chooseLinuxBackend(bool hasWaylandDisplay, bool hasX11Display)` returning `Wayland` when `WAYLAND_DISPLAY` is set and no explicit override, else `X11`; env override `LATTICE_FORCE_X11=1`.

- [ ] **Step 1: Write failing tests** for the four combinations of the pure selector above.
- [ ] **Step 2: Implement selector; in `Window.cpp` call `glfwInitHint(GLFW_PLATFORM, ...)` from it; expose `glfwGetWaylandWindow/Display` as `handles.window/display` with `handles.isWayland = true`** (the `BgfxRenderer.cpp:180` Wayland branch already exists — check it reads the same fields).
- [ ] **Step 3: Build; selector tests pass. Mark visual verification as H5 (needs a Wayland session; cannot be done in CI).**
- [ ] **Step 4: Commit** `git commit -m "Select Wayland natively when available, X11 fallback"`

### Task 6: Clip planes (Feature 2) — before Instancing, shader-only risk first

**Files:**
- Modify: `include/renderer/Renderer.h`, `src/renderer/BgfxRenderer.{h,cpp}`, `shaders/*` (chunk fragment shader + precompiled outputs per `VOXEL_BUILD_SHADERS` flow)
- Create: `include/renderer/ClipPlane.h`
- Test: `tests/ClipPlaneTest.cpp` (new)

**Interfaces:**
- Produces: `struct ClipPlane { glm::vec3 point; glm::vec3 normal; bool enabled() const; float signedDistance(const glm::vec3& p) const; };` in `ClipPlane.h`; `virtual void setClipPlane(int slot, const WorldCoord& pointOnPlane, const glm::vec3& normal) { (void)slot; (void)pointOnPlane; (void)normal; }` on `Renderer`; `static constexpr int kMaxClipPlanes = 4;`. Zero normal ⇒ disabled. `BgfxRenderer` converts `pointOnPlane` to camera-local float (floating-origin invariant) and uploads as a `u_clipPlane[4]` uniform vec4 (xyz=normal, w=-dot(n,p)); shader `discard`s when `dot(n, pos)+w < 0` for any enabled plane.

- [ ] **Step 1: Write failing tests:** `ClipPlaneTest.ZeroNormalIsDisabled`, `ClipPlaneTest.SignedDistanceMatchesHandComputed` (point (0,5,0), normal (0,1,0): distance of (0,7,0) = 2, of (0,3,0) = -2), `ClipPlaneTest.SlotOutOfRangeIgnored`, `ClipPlaneTest.DefaultRendererIgnoresCall`.
- [ ] **Step 2: Implement header + virtual + BgfxRenderer uniform packing (pure function `packClipPlane(ClipPlane, cameraOrigin) -> glm::vec4` is what the test hits).**
- [ ] **Step 3: Add `discard` path to the chunk shader (opaque + translucent); regenerate shader binaries** (requires `VOXEL_BUILD_SHADERS=ON`; if shaderc is unavailable in the container, flag as blocked on H5 machine rather than hand-editing binaries).
- [ ] **Step 4: Full `ctest`; commit** `git commit -m "Add renderer clip planes"`

### Task 7: Instanced meshes (Feature 1) — DONE (generic design; reuses fs_voxel; 64-byte instances; vertex type named `InstancedMeshVertex` to avoid clashing with the internal `MeshVertex`)

**Files:**
- Create: `include/renderer/Instancing.h`, `shaders/vs_instanced.sc`, `shaders/fs_instanced.sc` (match existing shader layout)
- Modify: `include/renderer/Renderer.h`, `src/renderer/BgfxRenderer.{h,cpp}`, `docs/architecture.md:471` (4096 → 16384, see Correction 1)
- Test: `tests/InstancingTest.cpp` (new)

**Interfaces:**
- Produces: `enum class MeshHandle : uint32_t { Invalid = 0 };` `struct InstanceDesc { WorldCoord position; glm::quat rotation; uint32_t abgr; };` (final fields come from H6) ; `virtual MeshHandle createMesh(std::span<const MeshVertex> v, std::span<const uint32_t> idx) { return MeshHandle::Invalid; }` `virtual void destroyMesh(MeshHandle) {}` `virtual void submitInstances(MeshHandle, std::span<const InstanceDesc>, uint32_t flags = 0) {}`. `submitInstances` converts each `position` to camera-local float exactly like chunk origins; uses bgfx instance data buffers; instanced draws share clip-plane uniforms from Task 6.

- [ ] **Step 1: Write failing tests** on the pure helper `packInstances(span<InstanceDesc>, cameraOrigin) -> std::vector<float>` (stride 80 bytes/instance in bgfx convention: 4×vec4 matrix rows… use 64-byte model + 16-byte color): `InstancingTest.PositionsAreCameraLocal`, `InstancingTest.FarOriginKeepsPrecision` (instance at 1e9 with camera at 1e9+1 packs translation 1.0f), `InstancingTest.EmptySpanPacksNothing`, `InstancingTest.InvalidHandleDrawsNothing`.
- [ ] **Step 2: Implement header, packing helper, BgfxRenderer methods; fall back (log once) when `bgfx::getAvailInstanceDataBuffer` is short.**
- [ ] **Step 3: Fix the stale 4096 note in `architecture.md:471`.**
- [ ] **Step 4: Full `ctest`; commit** `git commit -m "Add instanced non-voxel mesh submission"`

### Task 8: Revision counter and budgeted async remesh (Feature 4) — DONE as an opt-in building block (BgfxRenderer does not own chunk meshes, so it is not wired in; revisions are process-wide unique, not per-chunk)

**Files:**
- Modify: `src/world/Chunk.h` (public after Task 1: `include/world/Chunk.h`), `src/world/Layer.cpp`, `src/renderer/ChunkMesh.{h,cpp}`, `src/renderer/BgfxRenderer.cpp`
- Create: `src/renderer/RemeshScheduler.{h,cpp}`
- Test: `tests/RemeshSchedulerTest.cpp` (new), `tests/ChunkRevisionTest.cpp` (new)

**Interfaces:**
- Produces: `uint64_t Chunk::revision() const;` `void Chunk::bumpRevision();` (called by `Layer::setVoxel`, `Layer::setVoxelNoDirty`, and by the decomposition-merge and generator fill paths after audit). `class RemeshScheduler { RemeshScheduler(int workerThreads, size_t maxJobsPerFrame, size_t handleBudget); void enqueue(ChunkCoord, uint64_t revisionSeen, std::shared_ptr<const std::vector<Voxel>> snapshot, int sizeVoxels, double voxelSizeM); std::vector<ReadyMesh> drain(size_t maxUploads, std::function<uint64_t(ChunkCoord)> currentRevision); };` `ReadyMesh` holds CPU `MeshVertex/index` vectors from `buildChunkMeshData` (CPU-only, already separate from bgfx upload). `drain` drops results whose `revisionSeen != currentRevision(coord)`. Default handle budget 16384 minus pinned/dirty chunks and a 2-chunk swap headroom.
- Light handling: workers call `buildChunkMeshData` with `light_query = nullptr` unless the caller supplies pre-sampled data (Correction 4).

- [ ] **Step 1: Audit direct writers:** `grep -rn "\.data()\|\.at(" src/world src/simulation | grep -i chunk`; list each in the commit message with whether it bumps.
- [ ] **Step 2: Write failing tests:** `ChunkRevisionTest.SetVoxelBumps`, `...SetVoxelNoDirtyBumpsButStaysClean`, `...DecompositionMergeBumps`, `RemeshSchedulerTest.StaleResultDiscarded`, `...RespectsMaxUploadsPerFrame`, `...RespectsHandleBudget`, `...WorkerNeverTouchesLiveChunk` (mutate live chunk during job; resulting mesh equals snapshot-time mesh).
- [ ] **Step 3: Run; expect FAIL. Implement; `ChunkMesh::build` split into `ChunkMesh::upload(ReadyMesh)` (main thread only) + existing CPU path.**
- [ ] **Step 4: Neighbor policy:** enqueue neighbors only when a translucent face lies on the shared border (pure helper `bool borderHasTranslucent(const Chunk&, Face)` with its own test).
- [ ] **Step 5: Full `ctest`; compare `bench/` chunk-mesh numbers before/after in the commit message; commit** `git commit -m "Revision-driven budgeted async remesh"`

### Task 9: Macro re-aggregation hook (Feature 6) — DONE (contiguous `fine_voxels` + `fine_per_axis` instead of `const Voxel* const*`; output pre-filled with the default)

**Files:**
- Modify: `include/plugin_api.h` (ABI already bumped in Task 4; this adds a registration function at the end of `PluginContext`, so no further bump if both ship in one release), `src/core/PluginManager.{h,cpp}`, `src/world/DecompositionManager.cpp` (`reatomize`, ~line 411-445)
- Test: `tests/MacroReaggregateTest.cpp` (new)

**Interfaces:**
- Produces: `using MacroReaggregateFn = bool (*)(const char* layer, WorldCoord macroCenter, const Voxel* const* fineVoxels, size_t count, Voxel* outCoarse, void* user);` `void (*register_macro_reaggregate)(PluginContext*, MacroReaggregateFn, void*)`. `reatomize` calls it (when registered) before writing the coarse voxel with `setVoxelNoDirty`; return `false` ⇒ keep default behavior.

- [ ] **Step 1: Write failing tests:** `MacroReaggregateTest.HookCalledOnReatomize`, `...ReturnFalseKeepsDefault`, `...OutputWrittenWithoutDirtying`, `...NoHookIsByteIdentical` (compare world bytes with existing `CascadeDecompositionTest` scenario).
- [ ] **Step 2: Implement; full `ctest`; commit** `git commit -m "Add macro re-aggregation hook"`

### Deferred (not in this plan)

Feature 5 spatial attachments, layer-keyed `WorldSave` (+`.vxc` v3), cross-session coarse-state persistence, greedy meshing (A8), SDL3/mobile backend, Blockbench-to-`MeshHandle` baking, game-layer systems (conduit graph, logistics solver, etc.).

## Self-Review

- Spec coverage: Features 7, 3, blob seam, 8 (loop, tick, Wayland), 2, 1, 4, 6 each map to Tasks 1-9; Feature 5 / layer-keyed saves / SDL3 explicitly deferred.
- Ordering vs. spec: the spec puts Features 1 then 2; this plan does clip planes first (smaller, shader-only) and keeps instancing after H6.
- Type consistency: `EditOrigin`, `HookHandle`, `ClipPlane`, `MeshHandle`, `ReadyMesh` are each defined in exactly one task and referenced by name elsewhere.
- Known unverified at plan time: whether shaderc is available to rebuild shaders in the container (Task 6 step 3), exact `PluginContext` layout edits for Task 4/9 (inspect `include/plugin_api.h` at implementation time).
