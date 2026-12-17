#pragma once

// Sample Dear ImGui adapter for Lattice's overlay seam (renderer/Overlay.h and
// platform/InputCapture.h). ImGui is the developer-tooling half of the
// "RmlUi for players, ImGui for developers" pairing, so it registers ABOVE game UI
// (kOverlayOrderDebugUi) and at HIGHER input priority.
//
// Usage (once per process, after the Window and Renderer exist):
//   ImGuiAdapter ui;
//   ui.init(*renderer, window, [] { ImGui::ShowDemoWindow(); });
//   ... each frame the renderer calls the pass; no per-frame call is needed ...
//   ui.shutdown();   // before destroying the renderer
//
// The adapter owns the ImGui context, so a game must not create its own.

#include "platform/Window.h"
#include "renderer/Renderer.h"

#include <functional>

struct ImGuiContext;

namespace lattice::ui {

/// Maps a GLFW key code to an ImGuiKey value (as int to keep imgui.h out of this
/// header); returns 0 (ImGuiKey_None) for keys we do not forward. Exposed for tests.
int glfwKeyToImGuiKey(int glfwKey);

class ImGuiAdapter {
public:
    using BuildUiFn = std::function<void()>;

    ~ImGuiAdapter() { shutdown(); }

    /// Creates the ImGui context, uploads the font atlas, registers the overlay pass
    /// and the input consumer. `buildUi` runs once per frame between NewFrame/Render
    /// and is where the game calls its ImGui:: widgets. Returns false if already
    /// initialised.
    bool init(Renderer& renderer, platform::Window& window, BuildUiFn buildUi);

    /// Unregisters from the renderer and window and destroys the context. Safe to
    /// call repeatedly.
    void shutdown();

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

}  // namespace lattice::ui
