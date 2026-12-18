# Lattice roadmap: consolidated PR description and human tasks

Branch: `claude/hopeful-franklin-etaway` -> `main`
Scope: 131 files, about +6,300 / -840. Full suite: 640 tests, all passing.

---

## Part 1: PR description

### Summary

Implements the nine-task engine roadmap (plan:
`docs/superpowers/plans/2026-12-17-lattice-roadmap.md`) so a full 3D logistics
game can be built on Lattice. Everything is additive or opt-in except the
breaking changes listed below. All plugin-ABI changes are folded into
`VOXEL_PLUGIN_ABI_VERSION = 4` (unreleased).

### Changes by task

| # | Commit | What |
|---|--------|------|
| 1 | `2412e6a`, `99d2526` | 16 headers promoted `src/` -> `include/` (checked by a `public-headers-check` target); `Overlay` / `InputCapture` seam; ImGui and RmlUi sample adapters in `contrib/ui-adapters` (option `LATTICE_BUILD_UI_ADAPTERS`, OFF by default) |
| 2 | `c1efd11` | `EditPipeline`: stacked authority policies, one `on_edit_received` path, `EditOrigin {Player, Simulation}`, `Engine::applyEdit`; `NetworkManager` delegates to it |
| 3 | `b523b98` | Atomic chunk saves (tmp + rename); opaque blob and manifest seam with CRC and a generation marker; `.vxc` v2 unchanged |
| 4 | `2245107`, `271e5a8` | ABI 4: `register_on_tick` returns a `HookHandle`, plus `unregister_on_tick`; threaded game loop removed; `AuthorityPolicyFn` now receives `EditOrigin` |
| 5 | `6643674` | Linux window backend selection (native Wayland by default, X11 fallback, `LATTICE_FORCE_X11=1`) |
| 6 | `b63b791`, `2c5f472` | Up to 4 world-space clip planes (`Renderer::setClipPlane`) |
| 7 | `c232aaf` | Generic instancing: `createMesh` / `destroyMesh` / `submitInstances`, with `InstanceDesc` = position, quaternion, scale and ABGR tint |
| 8 | `b243172` | Chunk revisions and an opt-in background `RemeshScheduler` |
| 9 | `90d2bf4` | `register_macro_reaggregate` hook so plugins can control how fine voxels collapse into a macro voxel |

### Breaking changes

- **Plugin ABI 4.** Plugins built against any earlier commit of ABI 4 must be
  rebuilt. `AuthorityPolicyFn` gained an `EditOrigin` argument before
  `user_data`.
- **`Engine::start()`, `stop()`, `gameLoop()`, `getIsRunning()` and
  `setTargetFrameRate()` are removed.** Callers drive `engine.update(dt)`. All
  demos and `templates/game` were updated.
- **Edits to non-resident chunks are no longer applied or announced** by the
  edit pipeline.
- Headers moved from `src/` to `include/`; include paths for out-of-tree
  consumers change.

### Existing tests I modified

- `tests/InterestManagementTest.cpp`, `tests/InterestVolumeTest.cpp`: a
  `loadEditChunks(World&)` helper loads the chunks being edited, because of the
  non-resident-chunk guard above. Assertions are unchanged.
- `tests/RendererFactoryTest.cpp`: removed `EXPECT_FALSE(engine.getIsRunning())`
  because the method no longer exists.

### Testing

- `./voxel-engine-tests`: 640 tests, 123 suites, pass.
- Threaded suites were repeated: remesh 300x, macro re-aggregation 5x, 0 failures.
- ThreadSanitizer harness on `RemeshScheduler` (4 workers, 2,400 enqueues): clean.
- Rendering checks under software GL, xvfb and headless sway:
  - Native Wayland window (sway), and X11 via `LATTICE_FORCE_X11=1`.
  - Clip plane: excluding everything gave 0 pixels, excluding nothing gave 23,178.
  - Instancing: a grid of rotated, scaled and tinted meshes, plus a 2M-instance
    stress test.
  - Scheduler-driven meshing was pixel-identical to synchronous meshing.
- **Not verified:** a real GPU, a real desktop Wayland session, Vulkan / Metal /
  GLES, Windows / D3D11, mesher timing, and real network sessions. See Part 2.

### Known limitations

- **D3D11 shaders are stale.** The dxbc binaries cannot be built on Linux. Clip
  planes do nothing on D3D11, and `createMesh` returns Invalid there (no dxbc
  `vs_instanced`), until `voxel-shaders` is run on Windows.
- The palette is global mutable state read by remesh workers. Call `waitIdle()`
  before `palette::setColor`.
- Remesh workers mesh without light queries (`LightingSystem` is not thread-safe).
- The mesher has no cross-chunk lookups yet, so neighbour remeshing is only a
  conservative hook.
- `on_edit_received` and `on_voxel_modified` hooks do not receive `EditOrigin`;
  only authority policies do.
- Instances are opaque-only, not frustum-culled, and capped at about 524k per
  frame (one warning is logged, the rest are dropped).
- GLFW 3.4 segfaults in `glfwInit` under a Wayland compositor that exposes no
  seat (for example headless weston).
- The engine does not own chunk meshes; background remeshing is opt-in per game.

### Deferred (not in this PR)

Spatial attachments (feature 5), layer-keyed `WorldSave` and `.vxc` v3,
cross-session coarse-state persistence, greedy meshing, SDL3 / mobile,
Blockbench-to-`MeshHandle`, and game-layer systems.

---

## Part 2: Human tasks

### Must do before merge or release

| ID | Task | Why it needs a person |
|----|------|-----------------------|
| H3 | Accept the API and ABI break (ABI 4, removed `Engine` loop API, moved headers) | A compatibility decision |
| H4 | Confirm no `.vxc` format change is wanted (it stays v2; blobs and manifest are separate files) | Format decisions are permanent once players have saves |
| H5a | Regenerate D3D11 shaders on Windows with `-DVOXEL_BUILD_SHADERS=ON`, then commit `shaders/generated/dxbc` (clip planes and `vs_instanced`) | The dxbc profile can't be compiled on Linux |
| H5b | Build and run the test suite and demos on Windows | Not attempted |

### Must do before relying on the features

| ID | Task | What to check |
|----|------|---------------|
| H5c | Run on a real GPU | Clip planes and instancing on Vulkan / Metal / GLES; remesh timing with real meshes |
| H5d | Run on a real desktop Wayland session | HiDPI / fractional scaling, window decorations, cursor capture, and that the X11 fallback works |
| - | Test networking with real clients | Both `NetworkManager` / `Engine` init orders and the `EditPipeline` paths |

### Product and licensing decisions

| ID | Task |
|----|------|
| H1 | Decide whether the first game lives in this repo or out of tree. This sets how much `templates/game` matters. |
| H7 | Review the roadmap's remaining open items. I have no record of what H7 covered after the plan, so check it against the plan file. |
| H8 | Sort out font licensing for the RmlUi sample (it uses the Lato Latin font). Check the license before shipping the sample. |

### Follow-ups worth scheduling

- Pass `EditOrigin` to the `on_edit_received` and `on_voxel_modified` hooks.
- Make the lighting system thread-safe, so remesh workers can query it.
- Frustum-cull instances, and support translucent instances.
- Add cross-chunk lookups to the mesher, so neighbour remesh is meaningful.
- Add a mesh-time benchmark.
