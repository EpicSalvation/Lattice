#pragma once

// Sample RmlUi adapter for Lattice's overlay seam (renderer/Overlay.h and
// platform/InputCapture.h). RmlUi is the player-facing half of the
// "RmlUi for players, ImGui for developers" pairing: it draws at kOverlayOrderGameUi
// (underneath any ImGui tooling) with lower input priority than ImGui.
//
// Usage:
//   RmlUiAdapter ui;
//   ui.init(*renderer, window, 1280, 720);
//   Rml::ElementDocument* doc = ui.context()->LoadDocument("hud.rml");  doc->Show();
//   ui.shutdown();   // before destroying the renderer
//
// Known sample limits (all fixable without touching the engine):
//  - Image files (<img>, decorators) are not loaded: LoadTexture() returns 0.
//    Generated textures (font glyphs) work, so text-only UIs render fully.
//  - Transforms are applied on the CPU to vertex x/y (no perspective); fine for 2D UI.
//  - Clip masks / filters / shaders introduced in RmlUi 6 are not implemented.

#include "platform/Window.h"
#include "renderer/Renderer.h"

#include <RmlUi/Core.h>

#include <string>

namespace lattice::ui {

/// Maps a GLFW key code to an Rml key identifier (as int); Rml::Input::KI_UNKNOWN
/// if not forwarded. Exposed for tests.
int glfwKeyToRmlKey(int glfwKey);

/// Maps GLFW modifier bits (shift=1, ctrl=2, alt=4, super=8) to Rml::Input::KeyModifier bits.
int glfwModsToRmlMods(int glfwMods);

class RmlUiAdapter {
public:
    ~RmlUiAdapter() { shutdown(); }

    /// Initialises RmlUi (process-global), creates one context sized width x height,
    /// loads `fontPath` (empty = the bundled sample font when built with the adapter
    /// target), registers the overlay pass and input consumer. RmlUi is a process
    /// singleton: only one adapter instance may be active. Returns false on failure.
    bool init(Renderer& renderer, platform::Window& window, int width, int height,
              const std::string& fontPath = {});

    /// The context a game loads documents into; nullptr before init().
    Rml::Context* context() const;

    void shutdown();

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

}  // namespace lattice::ui
