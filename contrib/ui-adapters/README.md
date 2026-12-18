# UI adapters (optional, sample quality)

Reference implementations of Lattice's UI seam for two libraries that are usually
used for different jobs, and that can run **at the same time**:

| Library | Role | Overlay order | Input priority |
|---|---|---|---|
| RmlUi (`rmlui/`) | player-facing UI (HUD, menus) | `kOverlayOrderGameUi` (0) | 0 |
| Dear ImGui (`imgui/`) | developer tooling (inspectors, profilers) | `kOverlayOrderDebugUi` (100) | 100 |

The engine itself links neither. It exposes `Renderer::addOverlayPass()` (draw) and
`Window::input()` (events); see architecture.md §12.

```bash
cmake -S . -B build -DLATTICE_BUILD_UI_ADAPTERS=ON   # needs network + libfreetype-dev
cmake --build build --target ui-adapters-demo lattice-ui-adapter-tests
./build/contrib/ui-adapters/lattice-ui-adapter-tests   # headless
./build/contrib/ui-adapters/ui-adapters-demo           # needs a display
```

Verified so far: both adapters compile and link; the demo ran under Xvfb with software
GL and drew both overlays in one frame, ImGui above RmlUi. Not verified: input
(click/typing) behaviour, real-GPU rendering, Wayland.

Known sample limits: RmlUi image files are not loaded (generated glyph textures work);
RmlUi transforms are applied CPU-side in 2D; RmlUi 6 filters/clip-masks are unimplemented.
Copy and adapt these into your game rather than treating them as a supported API.
