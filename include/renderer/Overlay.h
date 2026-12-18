#pragma once

// Overlay passes: the seam that lets external UI libraries (RmlUi for player-facing
// UI, ImGui for developer tooling, or both at once) draw on top of the 3D scene
// without the engine linking either of them.
//
// WHY A LIST OF PASSES, NOT ONE CALLBACK: RmlUi and ImGui are complementary, and a
// game commonly wants both on screen (a polished HUD plus a debug inspector). Each
// library submits its own bgfx draw calls and therefore needs its OWN view id, and
// their relative stacking must be deterministic. So the renderer owns a set of
// passes, gives each a distinct view id in ascending `order`, and calls them once per
// frame after the scene views and before bgfx::frame().
//
// No bgfx types appear here (architecture.md §12): a pass only receives an integer
// view id and the framebuffer size, and calls bgfx itself from the game's own code.

#include <cstdint>
#include <functional>

/// Opaque id for a registered overlay pass. 0 is never a valid handle.
using OverlayHandle = uint32_t;

/// First bgfx view id available to overlays. View 0 = sky + opaque chunks +
/// highlight lines, view 1 = translucent chunks (see BgfxRenderer::render).
constexpr uint16_t kFirstOverlayViewId = 2;

/// Suggested ordering constants. Lower `order` draws first (underneath). Debug tools
/// sit above the game UI so a developer overlay can never be hidden by a HUD panel.
constexpr int kOverlayOrderGameUi = 0;     ///< RmlUi / player-facing UI
constexpr int kOverlayOrderDebugUi = 100;  ///< ImGui / developer tooling

struct OverlayPass {
    /// Called once per rendered frame. The pass must set its own bgfx state,
    /// program, scissor and transforms: the engine guarantees nothing about state
    /// left behind by a previous pass.
    std::function<void(uint16_t viewId, int framebufferWidth, int framebufferHeight)> submit;

    /// Draw order; lower first. Ties are broken by registration order so behaviour
    /// is deterministic.
    int order = kOverlayOrderGameUi;
};
