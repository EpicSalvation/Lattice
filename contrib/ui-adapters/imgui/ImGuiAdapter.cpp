#include "ImGuiAdapter.h"

#include <bgfx/bgfx.h>
#include <bgfx/embedded_shader.h>
#include <bx/math.h>
#include <imgui.h>

// Precompiled by the bgfx project (shipped with its examples), one blob per backend.
#include "vs_ocornut_imgui.bin.h"
#include "fs_ocornut_imgui.bin.h"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace lattice::ui {

namespace {

// The ImGui shader pair is looked up by renderer type at init, the same mechanism the
// engine uses for its own voxel shaders (BGFX_EMBEDDED_SHADER).
const bgfx::EmbeddedShader kShaders[] = {
    BGFX_EMBEDDED_SHADER(vs_ocornut_imgui),
    BGFX_EMBEDDED_SHADER(fs_ocornut_imgui),
    BGFX_EMBEDDED_SHADER_END()
};

// GLFW integer codes (see platform/InputCapture.h: events carry GLFW codes). They are
// restated here rather than including <GLFW/glfw3.h> because voxel-engine links GLFW
// PRIVATE, so GLFW headers are intentionally not visible to consumers.
constexpr int kMouseLeft = 0, kMouseRight = 1, kMouseMiddle = 2;
constexpr int kModShift = 1, kModCtrl = 2, kModAlt = 4, kModSuper = 8;

// ImTextureID is an integer in some ImGui configurations and a pointer in others
// (v1.91.5 here: integer). These helpers are TEMPLATES on purpose: `if constexpr`
// only discards the untaken branch inside a template, so a plain function would still
// try to compile the invalid cast for whichever type this build is NOT using.
template <typename Id = ImTextureID>
Id toImTex(uint16_t idx) {
    if constexpr (std::is_pointer_v<Id>) return reinterpret_cast<Id>(static_cast<uintptr_t>(idx));
    else return static_cast<Id>(idx);
}
template <typename Id = ImTextureID>
uint16_t fromImTex(Id id) {
    if constexpr (std::is_pointer_v<Id>) return static_cast<uint16_t>(reinterpret_cast<uintptr_t>(id));
    else return static_cast<uint16_t>(id);
}

}  // namespace

int glfwKeyToImGuiKey(int k) {
    // Letters and digits are contiguous in both GLFW and ImGui, so range-map them.
    if (k >= 65 && k <= 90) return ImGuiKey_A + (k - 65);
    if (k >= 48 && k <= 57) return ImGuiKey_0 + (k - 48);
    if (k >= 290 && k <= 301) return ImGuiKey_F1 + (k - 290);  // F1..F12
    switch (k) {
        case 32:  return ImGuiKey_Space;
        case 256: return ImGuiKey_Escape;
        case 257: return ImGuiKey_Enter;
        case 258: return ImGuiKey_Tab;
        case 259: return ImGuiKey_Backspace;
        case 260: return ImGuiKey_Insert;
        case 261: return ImGuiKey_Delete;
        case 262: return ImGuiKey_RightArrow;
        case 263: return ImGuiKey_LeftArrow;
        case 264: return ImGuiKey_DownArrow;
        case 265: return ImGuiKey_UpArrow;
        case 266: return ImGuiKey_PageUp;
        case 267: return ImGuiKey_PageDown;
        case 268: return ImGuiKey_Home;
        case 269: return ImGuiKey_End;
        case 340: return ImGuiKey_LeftShift;
        case 341: return ImGuiKey_LeftCtrl;
        case 342: return ImGuiKey_LeftAlt;
        case 343: return ImGuiKey_LeftSuper;
        case 344: return ImGuiKey_RightShift;
        case 345: return ImGuiKey_RightCtrl;
        case 346: return ImGuiKey_RightAlt;
        case 347: return ImGuiKey_RightSuper;
        default:  return ImGuiKey_None;
    }
}

struct ImGuiAdapter::Impl {
    Renderer*         renderer = nullptr;
    platform::Window* window   = nullptr;
    BuildUiFn         buildUi;
    ImGuiContext*     ctx = nullptr;

    OverlayHandle                 overlay  = 0;
    platform::InputConsumerHandle consumer = 0;

    bgfx::VertexLayout layout;
    bgfx::ProgramHandle program{bgfx::kInvalidHandle};
    bgfx::UniformHandle sampler{bgfx::kInvalidHandle};
    bgfx::TextureHandle fontTex{bgfx::kInvalidHandle};

    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();

    // Called by the renderer once per frame inside render(), before bgfx::frame().
    void renderPass(uint16_t view, int w, int h) {
        ImGui::SetCurrentContext(ctx);
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(static_cast<float>(w), static_cast<float>(h));
        const auto now = std::chrono::steady_clock::now();
        io.DeltaTime = std::chrono::duration<float>(now - last).count();
        if (io.DeltaTime <= 0.0f) io.DeltaTime = 1.0f / 60.0f;  // ImGui asserts on dt <= 0
        last = now;

        ImGui::NewFrame();
        if (buildUi) buildUi();
        ImGui::Render();

        // Publish capture flags so polling-style gameplay (glfwGetKey) can yield.
        window->input().setWants(consumer, io.WantCaptureMouse, io.WantCaptureKeyboard);

        // Pixel-space orthographic projection, origin top-left, matching ImGui's coords.
        float ortho[16];
        bx::mtxOrtho(ortho, 0.0f, io.DisplaySize.x, io.DisplaySize.y, 0.0f, 0.0f, 1000.0f, 0.0f,
                     bgfx::getCaps()->homogeneousDepth);
        bgfx::setViewTransform(view, nullptr, ortho);

        const ImDrawData* dd = ImGui::GetDrawData();
        constexpr uint64_t kState = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_MSAA |
            BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_SRC_ALPHA, BGFX_STATE_BLEND_INV_SRC_ALPHA);

        for (int n = 0; n < dd->CmdListsCount; ++n) {
            const ImDrawList* list = dd->CmdLists[n];
            const uint32_t nv = static_cast<uint32_t>(list->VtxBuffer.size());
            const uint32_t ni = static_cast<uint32_t>(list->IdxBuffer.size());
            // Transient buffers can run out on a pathological frame; drop the list
            // rather than crash (a flicker beats an abort in a debug overlay).
            if (bgfx::getAvailTransientVertexBuffer(nv, layout) < nv ||
                bgfx::getAvailTransientIndexBuffer(ni) < ni) break;

            bgfx::TransientVertexBuffer tvb;
            bgfx::TransientIndexBuffer  tib;
            bgfx::allocTransientVertexBuffer(&tvb, nv, layout);
            bgfx::allocTransientIndexBuffer(&tib, ni);  // ImDrawIdx is 16-bit by default
            std::memcpy(tvb.data, list->VtxBuffer.Data, nv * sizeof(ImDrawVert));
            std::memcpy(tib.data, list->IdxBuffer.Data, ni * sizeof(ImDrawIdx));

            for (const ImDrawCmd& cmd : list->CmdBuffer) {
                if (cmd.UserCallback) { cmd.UserCallback(list, &cmd); continue; }
                if (cmd.ElemCount == 0) continue;
                const ImVec4 c = cmd.ClipRect;
                if (c.z <= c.x || c.w <= c.y) continue;  // empty clip rect: nothing visible
                bgfx::setScissor(static_cast<uint16_t>(c.x < 0 ? 0 : c.x),
                                 static_cast<uint16_t>(c.y < 0 ? 0 : c.y),
                                 static_cast<uint16_t>(c.z - c.x), static_cast<uint16_t>(c.w - c.y));
                bgfx::setState(kState);
                bgfx::TextureHandle th{fromImTex(cmd.GetTexID())};
                bgfx::setTexture(0, sampler, th);
                bgfx::setVertexBuffer(0, &tvb, cmd.VtxOffset, nv - cmd.VtxOffset);
                bgfx::setIndexBuffer(&tib, cmd.IdxOffset, cmd.ElemCount);
                bgfx::submit(view, program);
            }
        }
    }

    bool onEvent(const platform::InputEvent& e) {
        ImGui::SetCurrentContext(ctx);
        ImGuiIO& io = ImGui::GetIO();
        using T = platform::InputEventType;
        switch (e.type) {
            case T::Key: {
                // Modifiers first so shortcuts see a consistent state.
                io.AddKeyEvent(ImGuiMod_Shift, e.mods & kModShift);
                io.AddKeyEvent(ImGuiMod_Ctrl,  e.mods & kModCtrl);
                io.AddKeyEvent(ImGuiMod_Alt,   e.mods & kModAlt);
                io.AddKeyEvent(ImGuiMod_Super, e.mods & kModSuper);
                const int k = glfwKeyToImGuiKey(e.key);
                if (k != ImGuiKey_None) io.AddKeyEvent(static_cast<ImGuiKey>(k), e.action != 0);
                return io.WantCaptureKeyboard;
            }
            case T::Char:
                io.AddInputCharacter(e.codepoint);
                return io.WantCaptureKeyboard;
            case T::MouseMove:
                io.AddMousePosEvent(static_cast<float>(e.x), static_cast<float>(e.y));
                return io.WantCaptureMouse;
            case T::MouseButton: {
                const int b = e.key == kMouseLeft ? 0 : e.key == kMouseRight ? 1 : e.key == kMouseMiddle ? 2 : -1;
                if (b < 0) return false;
                io.AddMousePosEvent(static_cast<float>(e.x), static_cast<float>(e.y));
                io.AddMouseButtonEvent(b, e.action != 0);
                return io.WantCaptureMouse;
            }
            case T::Scroll:
                io.AddMouseWheelEvent(static_cast<float>(e.x), static_cast<float>(e.y));
                return io.WantCaptureMouse;
        }
        return false;
    }
};

bool ImGuiAdapter::init(Renderer& renderer, platform::Window& window, BuildUiFn buildUi) {
    if (impl_) return false;
    impl_ = new Impl;
    Impl& s = *impl_;
    s.renderer = &renderer; s.window = &window; s.buildUi = std::move(buildUi);

    IMGUI_CHECKVERSION();
    s.ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(s.ctx);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // a sample should not scribble imgui.ini into the cwd

    // Vertex layout must match ImDrawVert: float2 pos, float2 uv, uint8x4 colour.
    s.layout.begin()
        .add(bgfx::Attrib::Position,  2, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
        .add(bgfx::Attrib::Color0,    4, bgfx::AttribType::Uint8, true)
        .end();

    const bgfx::RendererType::Enum rt = bgfx::getRendererType();
    s.program = bgfx::createProgram(
        bgfx::createEmbeddedShader(kShaders, rt, "vs_ocornut_imgui"),
        bgfx::createEmbeddedShader(kShaders, rt, "fs_ocornut_imgui"), true);
    s.sampler = bgfx::createUniform("s_tex", bgfx::UniformType::Sampler);

    unsigned char* pixels = nullptr; int fw = 0, fh = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &fw, &fh);
    s.fontTex = bgfx::createTexture2D(static_cast<uint16_t>(fw), static_cast<uint16_t>(fh), false, 1,
                                      bgfx::TextureFormat::BGRA8, 0,
                                      bgfx::copy(pixels, static_cast<uint32_t>(fw * fh * 4)));
    io.Fonts->SetTexID(toImTex(s.fontTex.idx));

    OverlayPass pass;
    pass.order  = kOverlayOrderDebugUi;  // above player UI
    pass.submit = [&s](uint16_t v, int w, int h) { s.renderPass(v, w, h); };
    s.overlay   = renderer.addOverlayPass(std::move(pass));
    // Highest input priority: a developer inspector should win clicks over the HUD.
    s.consumer  = window.input().registerConsumer(100, [&s](const platform::InputEvent& e) { return s.onEvent(e); });
    return true;
}

void ImGuiAdapter::shutdown() {
    if (!impl_) return;
    Impl& s = *impl_;
    if (s.renderer && s.overlay) s.renderer->removeOverlayPass(s.overlay);
    if (s.window && s.consumer) s.window->input().unregister(s.consumer);
    if (bgfx::isValid(s.fontTex)) bgfx::destroy(s.fontTex);
    if (bgfx::isValid(s.sampler)) bgfx::destroy(s.sampler);
    if (bgfx::isValid(s.program)) bgfx::destroy(s.program);
    if (s.ctx) ImGui::DestroyContext(s.ctx);
    delete impl_;
    impl_ = nullptr;
}

}  // namespace lattice::ui
