// Smoke demo: RmlUi (player-facing HUD) and ImGui (developer tools) on screen at once,
// over the engine's empty scene. Uses ONLY the public API (include/), exactly like an
// out-of-tree game would, which is the point of the overlay seam.
//
// Needs a display and a GPU; it cannot run in a headless CI container. Visual
// verification is a manual step (see the plan's human prerequisite H5).

#include "platform/Window.h"
#include "renderer/Renderer.h"
#include "renderer/RendererFactory.h"

#include "ImGuiAdapter.h"
#include "RmlUiAdapter.h"

#include <imgui.h>

#include <cstdio>

namespace {
// Minimal RML document: a translucent panel in the corner. The <body> is left
// transparent so RmlUiAdapter's "pointer over real UI" test lets clicks on empty
// screen fall through to gameplay.
constexpr const char* kHud = R"(
<rml>
<head>
  <style>
    body { font-family: "LatoLatin"; font-size: 18dp; color: white; }
    #panel { position: absolute; left: 20dp; top: 20dp; width: 260dp; padding: 12dp;
             background-color: #203040cc; border-radius: 6dp; }
    #panel h1 { display: block; font-size: 22dp; margin-bottom: 6dp; }
  </style>
</head>
<body>
  <div id="panel"><h1>RmlUi HUD</h1>Player-facing UI lives here.</div>
</body>
</rml>
)";
}  // namespace

int main() {
    try {
        platform::Window window(1280, 720, "Lattice UI adapters demo");
        std::unique_ptr<Renderer> renderer = createRenderer();
        int w = 0, h = 0;
        window.framebufferSize(w, h);
        renderer->initialize(window.nativeHandles(), static_cast<uint32_t>(w), static_cast<uint32_t>(h));
        renderer->setViewport(w, h);

        lattice::ui::RmlUiAdapter rml;
        if (!rml.init(*renderer, window, w, h)) { std::fprintf(stderr, "RmlUi init failed\n"); return 1; }
        if (auto* doc = rml.context()->LoadDocumentFromMemory(kHud)) doc->Show();

        lattice::ui::ImGuiAdapter imgui;
        imgui.init(*renderer, window, [] {
            ImGui::Begin("Developer tools");  // draws ABOVE the RmlUi panel (order 100 > 0)
            ImGui::Text("ImGui: developer tooling");
            ImGui::End();
        });

        while (!window.shouldClose()) {
            window.pollEvents();
            renderer->render();
        }

        // Adapters must be torn down before the renderer they registered passes with.
        imgui.shutdown();
        rml.shutdown();
        renderer->shutdown();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "fatal: %s\n", e.what());
        return 1;
    }
    return 0;
}
