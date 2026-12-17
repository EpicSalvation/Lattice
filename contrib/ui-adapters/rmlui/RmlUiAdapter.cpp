#include "RmlUiAdapter.h"

#include <bgfx/bgfx.h>
#include <bgfx/embedded_shader.h>
#include <bx/math.h>

// Reuse bgfx's precompiled ImGui shaders: RmlUi's vertex (pos2, colour4b, uv2) and
// "texture * vertex colour" fragment stage match them exactly, so no shaderc step.
#include "vs_ocornut_imgui.bin.h"
#include "fs_ocornut_imgui.bin.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace lattice::ui {

namespace {

const bgfx::EmbeddedShader kShaders[] = {
    BGFX_EMBEDDED_SHADER(vs_ocornut_imgui),
    BGFX_EMBEDDED_SHADER(fs_ocornut_imgui),
    BGFX_EMBEDDED_SHADER_END()
};

// GLFW codes (restated: GLFW headers are not visible to consumers; see ImGuiAdapter.cpp).
constexpr int kModShift = 1, kModCtrl = 2, kModAlt = 4, kModSuper = 8;

// RmlUi's own Rml::SystemInterface supplies time for animations and transitions.
class SystemInterface : public Rml::SystemInterface {
public:
    double GetElapsedTime() override {
        using clock = std::chrono::steady_clock;
        static const clock::time_point start = clock::now();
        return std::chrono::duration<double>(clock::now() - start).count();
    }
    bool LogMessage(Rml::Log::Type type, const Rml::String& message) override {
        std::fprintf(stderr, "[RmlUi:%d] %s\n", static_cast<int>(type), message.c_str());
        return true;
    }
};

// Draws RmlUi geometry through bgfx transient buffers.
//
// WHY CPU-SIDE TRANSLATION/TRANSFORM: the reused vertex shader computes
// u_viewProj * pos with no per-draw model matrix, but RmlUi hands each draw a
// translation (and optionally a transform). Baking those into the transient copy of
// the vertices avoids needing a custom shader; UI geometry is small so the cost is
// negligible.
class RenderInterface : public Rml::RenderInterface {
public:
    struct Geometry { std::vector<Rml::Vertex> verts; std::vector<int> indices; };

    bgfx::VertexLayout layout;
    bgfx::ProgramHandle program{bgfx::kInvalidHandle};
    bgfx::UniformHandle sampler{bgfx::kInvalidHandle};
    bgfx::TextureHandle white{bgfx::kInvalidHandle};
    uint16_t view = 0;  // set per frame to this pass's view id

    void create() {
        layout.begin()
            .add(bgfx::Attrib::Position,  2, bgfx::AttribType::Float)
            .add(bgfx::Attrib::Color0,    4, bgfx::AttribType::Uint8, true)
            .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
            .end();
        const auto rt = bgfx::getRendererType();
        program = bgfx::createProgram(bgfx::createEmbeddedShader(kShaders, rt, "vs_ocornut_imgui"),
                                      bgfx::createEmbeddedShader(kShaders, rt, "fs_ocornut_imgui"), true);
        sampler = bgfx::createUniform("s_tex", bgfx::UniformType::Sampler);
        // Untextured geometry samples a 1x1 white texture so the shader's
        // texture*colour multiply leaves the vertex colour unchanged.
        const uint32_t px = 0xffffffffu;
        white = bgfx::createTexture2D(1, 1, false, 1, bgfx::TextureFormat::RGBA8, 0, bgfx::copy(&px, 4));
    }
    void destroy() {
        for (auto& kv : textures_) bgfx::destroy(bgfx::TextureHandle{kv.second});
        textures_.clear();
        for (auto& kv : geometry_) delete kv.second;
        geometry_.clear();
        if (bgfx::isValid(white))   bgfx::destroy(white);
        if (bgfx::isValid(sampler)) bgfx::destroy(sampler);
        if (bgfx::isValid(program)) bgfx::destroy(program);
    }

    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> v, Rml::Span<const int> i) override {
        auto* g = new Geometry{{v.begin(), v.end()}, {i.begin(), i.end()}};
        const auto h = static_cast<Rml::CompiledGeometryHandle>(nextId_++);
        geometry_[h] = g;
        return h;
    }

    void ReleaseGeometry(Rml::CompiledGeometryHandle h) override {
        auto it = geometry_.find(h);
        if (it == geometry_.end()) return;
        delete it->second;
        geometry_.erase(it);
    }

    void RenderGeometry(Rml::CompiledGeometryHandle h, Rml::Vector2f translation, Rml::TextureHandle texture) override {
        auto it = geometry_.find(h);
        if (it == geometry_.end()) return;
        const Geometry& g = *it->second;
        const uint32_t nv = static_cast<uint32_t>(g.verts.size());
        const uint32_t ni = static_cast<uint32_t>(g.indices.size());
        if (bgfx::getAvailTransientVertexBuffer(nv, layout) < nv ||
            bgfx::getAvailTransientIndexBuffer(ni, true) < ni) return;  // drop rather than crash

        bgfx::TransientVertexBuffer tvb;
        bgfx::TransientIndexBuffer  tib;
        bgfx::allocTransientVertexBuffer(&tvb, nv, layout);
        bgfx::allocTransientIndexBuffer(&tib, ni, true);

        struct Out { float x, y; uint8_t r, g, b, a; float u, v; };
        static_assert(sizeof(Out) == 20, "must match the bgfx layout above");
        auto* out = reinterpret_cast<Out*>(tvb.data);
        for (uint32_t k = 0; k < nv; ++k) {
            const Rml::Vertex& s = g.verts[k];
            Rml::Vector2f p = s.position + translation;
            if (hasTransform_) {
                // Rml::Matrix4f is a column-vector matrix: p' = M * p. Only x/y matter in 2D UI.
                const Rml::Vector4f r = transform_ * Rml::Vector4f(p.x, p.y, 0.f, 1.f);
                p = Rml::Vector2f(r.x, r.y);
            }
            out[k] = {p.x, p.y, s.colour.red, s.colour.green, s.colour.blue, s.colour.alpha,
                      s.tex_coord.x, s.tex_coord.y};
        }
        std::memcpy(tib.data, g.indices.data(), ni * sizeof(int));

        if (scissor_) bgfx::setScissor(sx_, sy_, sw_, sh_);
        // RmlUi 6 colours are PREMULTIPLIED alpha, hence ONE / INV_SRC_ALPHA.
        bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A |
                       BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA));
        bgfx::TextureHandle th = white;
        if (texture) { auto t = textures_.find(texture); if (t != textures_.end()) th = bgfx::TextureHandle{t->second}; }
        bgfx::setTexture(0, sampler, th);
        bgfx::setVertexBuffer(0, &tvb);
        bgfx::setIndexBuffer(&tib);
        bgfx::submit(view, program);
    }

    Rml::TextureHandle LoadTexture(Rml::Vector2i&, const Rml::String& source) override {
        std::fprintf(stderr, "[RmlUiAdapter] image loading not implemented in the sample: %s\n", source.c_str());
        return 0;  // 0 = failure; RmlUi skips the element
    }

    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> data, Rml::Vector2i dim) override {
        const bgfx::TextureHandle t = bgfx::createTexture2D(
            static_cast<uint16_t>(dim.x), static_cast<uint16_t>(dim.y), false, 1,
            bgfx::TextureFormat::RGBA8, 0, bgfx::copy(data.data(), static_cast<uint32_t>(data.size())));
        const auto h = static_cast<Rml::TextureHandle>(nextId_++);
        textures_[h] = t.idx;
        return h;
    }

    void ReleaseTexture(Rml::TextureHandle h) override {
        auto it = textures_.find(h);
        if (it == textures_.end()) return;
        bgfx::destroy(bgfx::TextureHandle{it->second});
        textures_.erase(it);
    }

    void EnableScissorRegion(bool enable) override { scissor_ = enable; }
    void SetScissorRegion(Rml::Rectanglei r) override {
        sx_ = static_cast<uint16_t>(r.Left() < 0 ? 0 : r.Left());
        sy_ = static_cast<uint16_t>(r.Top()  < 0 ? 0 : r.Top());
        sw_ = static_cast<uint16_t>(r.Width());
        sh_ = static_cast<uint16_t>(r.Height());
    }
    void SetTransform(const Rml::Matrix4f* t) override {
        hasTransform_ = (t != nullptr);
        if (t) transform_ = *t;
    }

private:
    std::unordered_map<uintptr_t, Geometry*> geometry_;
    std::unordered_map<uintptr_t, uint16_t>  textures_;  // Rml handle -> bgfx texture idx
    uintptr_t nextId_ = 1;                                // 0 is reserved as "none/failure"
    bool scissor_ = false, hasTransform_ = false;
    uint16_t sx_ = 0, sy_ = 0, sw_ = 0, sh_ = 0;
    Rml::Matrix4f transform_;
};

}  // namespace

int glfwModsToRmlMods(int m) {
    int r = 0;
    if (m & kModShift) r |= Rml::Input::KM_SHIFT;
    if (m & kModCtrl)  r |= Rml::Input::KM_CTRL;
    if (m & kModAlt)   r |= Rml::Input::KM_ALT;
    if (m & kModSuper) r |= Rml::Input::KM_META;
    return r;
}

int glfwKeyToRmlKey(int k) {
    using namespace Rml::Input;
    if (k >= 65 && k <= 90) return KI_A + (k - 65);   // Rml KI_A..KI_Z are contiguous
    if (k >= 48 && k <= 57) return KI_0 + (k - 48);
    switch (k) {
        case 32:  return KI_SPACE;   case 256: return KI_ESCAPE;  case 257: return KI_RETURN;
        case 258: return KI_TAB;     case 259: return KI_BACK;    case 261: return KI_DELETE;
        case 262: return KI_RIGHT;   case 263: return KI_LEFT;    case 264: return KI_DOWN;
        case 265: return KI_UP;      case 266: return KI_PRIOR;   case 267: return KI_NEXT;
        case 268: return KI_HOME;    case 269: return KI_END;
        default:  return KI_UNKNOWN;
    }
}

struct RmlUiAdapter::Impl {
    Renderer*         renderer = nullptr;
    platform::Window* window   = nullptr;
    SystemInterface   system;
    RenderInterface   render;
    Rml::Context*     ctx = nullptr;
    OverlayHandle                 overlay  = 0;
    platform::InputConsumerHandle consumer = 0;

    // "Is the pointer over real UI?" — the hovered element exists and is not just the
    // transparent <body>/root, so clicks on empty screen still reach gameplay.
    bool pointerOverUi() const {
        Rml::Element* e = ctx->GetHoverElement();
        return e && e != ctx->GetRootElement() && e->GetTagName() != "body";
    }
    bool textFocused() const {
        Rml::Element* e = ctx->GetFocusElement();
        return e && (e->GetTagName() == "input" || e->GetTagName() == "textarea");
    }

    bool onEvent(const platform::InputEvent& e) {
        using T = platform::InputEventType;
        const int mods = glfwModsToRmlMods(e.mods);
        switch (e.type) {
            case T::MouseMove:
                ctx->ProcessMouseMove(static_cast<int>(e.x), static_cast<int>(e.y), mods);
                return pointerOverUi();
            case T::MouseButton: {
                ctx->ProcessMouseMove(static_cast<int>(e.x), static_cast<int>(e.y), mods);
                const bool over = pointerOverUi();  // decide BEFORE processing, since the click may close the element
                if (e.action) ctx->ProcessMouseButtonDown(e.key, mods); else ctx->ProcessMouseButtonUp(e.key, mods);
                return over;
            }
            case T::Scroll: {
                const bool over = pointerOverUi();
                ctx->ProcessMouseWheel(Rml::Vector2f(static_cast<float>(e.x), static_cast<float>(-e.y)), mods);
                return over;
            }
            case T::Key: {
                const auto k = static_cast<Rml::Input::KeyIdentifier>(glfwKeyToRmlKey(e.key));
                if (k == Rml::Input::KI_UNKNOWN) return false;
                const bool focused = textFocused();
                if (e.action) ctx->ProcessKeyDown(k, mods); else ctx->ProcessKeyUp(k, mods);
                return focused;  // only steal keys while typing in a text field
            }
            case T::Char:
                if (e.codepoint >= 32) ctx->ProcessTextInput(static_cast<Rml::Character>(e.codepoint));
                return textFocused();
        }
        return false;
    }
};

bool RmlUiAdapter::init(Renderer& renderer, platform::Window& window, int width, int height,
                        const std::string& fontPath) {
    if (impl_) return false;
    auto* s = new Impl;
    s->renderer = &renderer; s->window = &window;
    s->render.create();

    // Interfaces must be installed before Rml::Initialise (RmlUi requirement).
    Rml::SetSystemInterface(&s->system);
    Rml::SetRenderInterface(&s->render);
    if (!Rml::Initialise()) { s->render.destroy(); delete s; return false; }

#ifdef LATTICE_RMLUI_SAMPLE_FONT
    const std::string font = fontPath.empty() ? std::string(LATTICE_RMLUI_SAMPLE_FONT) : fontPath;
#else
    const std::string font = fontPath;
#endif
    if (!font.empty()) Rml::LoadFontFace(font);

    s->ctx = Rml::CreateContext("lattice", Rml::Vector2i(width, height));
    if (!s->ctx) { Rml::Shutdown(); s->render.destroy(); delete s; return false; }
    impl_ = s;

    OverlayPass pass;
    pass.order  = kOverlayOrderGameUi;
    pass.submit = [s](uint16_t viewId, int w, int h) {
        s->ctx->SetDimensions(Rml::Vector2i(w, h));  // follows window resizes
        s->render.view = viewId;
        float ortho[16];
        bx::mtxOrtho(ortho, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 0.0f, 1000.0f, 0.0f,
                     bgfx::getCaps()->homogeneousDepth);
        bgfx::setViewTransform(viewId, nullptr, ortho);
        s->ctx->Update();
        s->ctx->Render();
        // Publish capture flags for polling-style gameplay.
        s->window->input().setWants(s->consumer, s->pointerOverUi(), s->textFocused());
    };
    s->overlay  = renderer.addOverlayPass(std::move(pass));
    s->consumer = window.input().registerConsumer(0, [s](const platform::InputEvent& e) { return s->onEvent(e); });
    return true;
}

Rml::Context* RmlUiAdapter::context() const { return impl_ ? impl_->ctx : nullptr; }

void RmlUiAdapter::shutdown() {
    if (!impl_) return;
    Impl& s = *impl_;
    if (s.renderer && s.overlay) s.renderer->removeOverlayPass(s.overlay);
    if (s.window && s.consumer)  s.window->input().unregister(s.consumer);
    Rml::Shutdown();      // releases geometry/textures through the render interface
    s.render.destroy();
    delete impl_;
    impl_ = nullptr;
}

}  // namespace lattice::ui
