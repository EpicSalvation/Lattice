#include "BgfxRenderer.h"
#include "ChunkMesh.h"
#include "Palette.h"
#include "renderer/CameraBasis.h"
#include <bgfx/platform.h>
#include <iostream>
#include <algorithm>
#include <cmath>
#include <cstring>

// Restrict the embedded-shader backend matrix to the profiles actually compiled
// by the build (see CMakeLists "Shaders"). Defining these before
// <bgfx/embedded_shader.h> stops BGFX_EMBEDDED_SHADER from referencing bytecode
// arrays that do not exist:
//   - WGSL: never generated (no WebGPU target).
//   - DXIL (Direct3D12): not generated (shaderc/--werror issue; follow-up).
//   - DXBC (Direct3D11): generated on Windows only.
#define BGFX_PLATFORM_SUPPORTS_WGSL 0
#define BGFX_PLATFORM_SUPPORTS_DXIL 0
#if defined(__linux__)
#  define BGFX_PLATFORM_SUPPORTS_DXBC 0
#endif
#include <bgfx/embedded_shader.h>

// Shader bytecode generated from shaders/*.sc by the opt-in VOXEL_BUILD_SHADERS
// build (see CMakeLists "Shaders"); the headers are committed under
// shaders/generated/ so normal builds and CI need no shader toolchain.
#include <generated/spirv/vs_voxel.sc.bin.h>
#include <generated/glsl/vs_voxel.sc.bin.h>
#include <generated/spirv/vs_instanced.sc.bin.h>
#include <generated/glsl/vs_instanced.sc.bin.h>
#include <generated/essl/vs_instanced.sc.bin.h>
#include <generated/essl/vs_voxel.sc.bin.h>
#include <generated/spirv/fs_voxel.sc.bin.h>
#include <generated/glsl/fs_voxel.sc.bin.h>
#include <generated/essl/fs_voxel.sc.bin.h>
#if defined(_WIN32)
#  include <generated/dxbc/vs_voxel.sc.bin.h>
#  include <generated/dxbc/fs_voxel.sc.bin.h>
#elif defined(__APPLE__)
#  include <generated/metal/vs_voxel.sc.bin.h>
#  include <generated/metal/fs_voxel.sc.bin.h>
#endif

// The instanced vertex shader (Task 7) could not be compiled for Direct3D 11 on the
// Linux machine that generated the committed binaries (that profile needs Microsoft's
// HLSL compiler). Rather than break the Windows build, instancing is compiled in only
// where every backend's bytecode exists; elsewhere createMesh() reports Invalid.
#if defined(_WIN32)
#  if __has_include(<generated/dxbc/vs_instanced.sc.bin.h>)
#    include <generated/dxbc/vs_instanced.sc.bin.h>
#    define VOXEL_HAS_INSTANCED_SHADER 1
#  else
#    define VOXEL_HAS_INSTANCED_SHADER 0
#  endif
#elif defined(__APPLE__)
#  include <generated/metal/vs_instanced.sc.bin.h>
#  define VOXEL_HAS_INSTANCED_SHADER 1
#else
#  define VOXEL_HAS_INSTANCED_SHADER 1
#endif

#if VOXEL_HAS_INSTANCED_SHADER
static const bgfx::EmbeddedShader s_instancedShaders[] = {
    BGFX_EMBEDDED_SHADER(vs_instanced),
    BGFX_EMBEDDED_SHADER_END()
};
#endif

// The public InstancedMeshVertex must be bit-compatible with the GPU vertex so a mesh
// can be uploaded with one memcpy-style conversion.
static_assert(sizeof(InstancedMeshVertex) == sizeof(VoxelVertex),
              "InstancedMeshVertex must match VoxelVertex's 40-byte layout");

static const bgfx::EmbeddedShader s_embeddedShaders[] = {
    BGFX_EMBEDDED_SHADER(vs_voxel),
    BGFX_EMBEDDED_SHADER(fs_voxel),
    BGFX_EMBEDDED_SHADER_END()
};

// Cube geometry — 8 vertices in unit cube centred at origin.
// Colors are patched per-voxel into a transient vertex buffer each frame so that
// different voxels can use different palette entries without changing this template.
// (u,v) is 0 and the atlas sub-rect is the full atlas (0,0,1,1): the single-voxel
// and highlight draw paths sample the 1×1 white atlas, so their color passes
// through unmodulated (M15 T1/T2/T5).
static const VoxelVertex kCubeTemplate[8] = {
    {-0.5f, -0.5f,  0.5f, 0, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f},
    { 0.5f, -0.5f,  0.5f, 0, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f},
    { 0.5f,  0.5f,  0.5f, 0, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f},
    {-0.5f,  0.5f,  0.5f, 0, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f},
    {-0.5f, -0.5f, -0.5f, 0, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f},
    { 0.5f, -0.5f, -0.5f, 0, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f},
    { 0.5f,  0.5f, -0.5f, 0, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f},
    {-0.5f,  0.5f, -0.5f, 0, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f},
};

static const uint16_t kCubeIndices[36] = {
    0,1,2, 0,2,3,
    4,6,5, 4,7,6,
    0,4,5, 0,5,1,
    2,6,7, 2,7,3,
    0,3,7, 0,7,4,
    1,5,6, 1,6,2,
};

// The 12 edges of the cube template, as line-list index pairs. Used to draw the
// targeted-voxel highlight as a wireframe box.
static const uint16_t kCubeLineIndices[24] = {
    0,1, 1,2, 2,3, 3,0,   // +Z face loop
    4,5, 5,6, 6,7, 7,4,   // -Z face loop
    0,4, 1,5, 2,6, 3,7,   // verticals
};

// Procedural-sky sphere tessellation (M17). A UV (latitude/longitude) sphere of
// unit directions the renderer recolors per frame via skyColor() and draws
// camera-centered as the background. This resolution is a smooth-enough gradient
// while staying trivially cheap (~325 verts / ~576 tris). Winding is irrelevant:
// the sphere is centered on the eye, so every forward ray hits exactly one point
// and the far hemisphere is behind the near plane — the sky is drawn with no
// backface cull and depth-tested only (see render()).
static constexpr int kSkyLon = 24;   // longitude segments (around the up axis)
static constexpr int kSkyLat = 12;   // latitude segments (pole to pole)

// Fill `pos` with the unit-sphere vertex directions and `idx` with the triangle
// list. Positions are normalized so skyColor() can dot them against the camera up
// directly. The +Y pole is arbitrary — the gradient is measured against the
// camera up vector at draw time, not this tessellation axis.
static void buildSkySphere(std::vector<glm::vec3>& pos, std::vector<uint16_t>& idx) {
    constexpr float kPi = 3.14159265358979323846f;
    pos.clear();
    idx.clear();
    for (int y = 0; y <= kSkyLat; ++y) {
        const float theta = (static_cast<float>(y) / kSkyLat) * kPi;   // 0..π
        const float cy = std::cos(theta);
        const float sy = std::sin(theta);
        for (int x = 0; x <= kSkyLon; ++x) {
            const float phi = (static_cast<float>(x) / kSkyLon) * 2.0f * kPi;
            const glm::vec3 dir(sy * std::cos(phi), cy, sy * std::sin(phi));
            const float len = glm::length(dir);
            pos.push_back(len > 1e-6f ? dir / len : glm::vec3(0.0f, 1.0f, 0.0f));
        }
    }
    const int stride = kSkyLon + 1;
    for (int y = 0; y < kSkyLat; ++y) {
        for (int x = 0; x < kSkyLon; ++x) {
            const uint16_t i0 = static_cast<uint16_t>(y * stride + x);
            const uint16_t i1 = static_cast<uint16_t>(i0 + 1);
            const uint16_t i2 = static_cast<uint16_t>(i0 + stride);
            const uint16_t i3 = static_cast<uint16_t>(i2 + 1);
            idx.push_back(i0); idx.push_back(i2); idx.push_back(i1);
            idx.push_back(i1); idx.push_back(i2); idx.push_back(i3);
        }
    }
}

bgfx::VertexLayout VoxelVertex::layout;

void VoxelVertex::initLayout() {
    layout.begin()
        .add(bgfx::Attrib::Position,  3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::Color0,    4, bgfx::AttribType::Uint8, true)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord1, 4, bgfx::AttribType::Float)  // tile atlas sub-rect (T5)
        .end();
}

BgfxRenderer::BgfxRenderer()
    : program(BGFX_INVALID_HANDLE),
      ibo(BGFX_INVALID_HANDLE),
      lineIbo(BGFX_INVALID_HANDLE),
      skyIbo(BGFX_INVALID_HANDLE),
      atlasSampler(BGFX_INVALID_HANDLE),
      fogColorU(BGFX_INVALID_HANDLE),
      fogParamsU(BGFX_INVALID_HANDLE),
      clipPlaneU(BGFX_INVALID_HANDLE),
      instancedProgram_(BGFX_INVALID_HANDLE),
      whiteTex(BGFX_INVALID_HANDLE),
      atlasTex(BGFX_INVALID_HANDLE),
      cameraRot{0.0f, 0.0f, 0.0f},
      cameraUp{0.0f, 1.0f, 0.0f},
      clearColor(0x303030ffu),
      viewWidth(800),
      viewHeight(600),
      farClip(1000.0f),
      lastDrawCalls(0),
      crosshair(false),
      initialized(false)
{}

BgfxRenderer::~BgfxRenderer() {
    shutdown();
}

void BgfxRenderer::initialize(const platform::NativeWindowHandles& handles,
                              uint32_t width, uint32_t height) {
    viewWidth  = width;
    viewHeight = height;

    // Render on the calling thread (single-threaded mode). Calling renderFrame()
    // before init avoids bgfx spawning its own render thread — simpler and
    // required on platforms (notably macOS) where window/device calls must stay
    // on the main thread.
    bgfx::renderFrame();

    bgfx::Init init;
    init.type              = bgfx::RendererType::Count;  // auto-select per platform
    init.resolution.width  = viewWidth;
    init.resolution.height = viewHeight;
    init.resolution.reset  = BGFX_RESET_VSYNC;
    // Instance data (Task 7) is carved out of bgfx's per-frame transient vertex pool,
    // which defaults to 6 MB (~98,000 64-byte instances per frame, measured). 32 MB
    // raises that to ~500,000 for a modest fixed memory cost. The pool is shared with
    // the sky/voxel transient draws, which only benefit.
    init.limits.maxTransientVbSize = 32u << 20;

    init.platformData.nwh = handles.window;
    init.platformData.ndt = handles.display;
    if (handles.wayland)
        init.platformData.type = bgfx::NativeWindowHandleType::Wayland;

    if (!bgfx::init(init)) {
        std::cerr << "[BgfxRenderer] Failed to initialize bgfx\n";
        return;
    }

    bgfx::setViewClear(0, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, clearColor, 1.0f, 0);
    bgfx::setViewRect(0, 0, 0, static_cast<uint16_t>(viewWidth), static_cast<uint16_t>(viewHeight));

    VoxelVertex::initLayout();
    ibo     = bgfx::createIndexBuffer(bgfx::makeRef(kCubeIndices, sizeof(kCubeIndices)));
    lineIbo = bgfx::createIndexBuffer(bgfx::makeRef(kCubeLineIndices, sizeof(kCubeLineIndices)));

    // Procedural-sky sphere (M17): the unit-direction vertices are kept CPU-side
    // and recolored into a transient buffer each frame (the color depends on the
    // current SkyParams and camera up), but the index list is static, so it lives
    // in a GPU buffer built once here. bgfx::copy so the transient generator
    // vector need not outlive this call.
    std::vector<uint16_t> skyIdx;
    buildSkySphere(skyDirs, skyIdx);
    skyIbo = bgfx::createIndexBuffer(bgfx::copy(skyIdx.data(),
                                     static_cast<uint32_t>(skyIdx.size() * sizeof(uint16_t))));

    // Texture atlas sampler (s_atlas, stage 0) plus a built-in 1×1 opaque-white
    // tile used as the default atlas. Sampling white and modulating by the vertex
    // color leaves colored worlds byte-identical until content binds real tiles
    // (M15 T2/T3/T4). The texture pipeline installs a content atlas via setAtlas();
    // a reverted/absent atlas falls back here.
    atlasSampler = bgfx::createUniform("s_atlas", bgfx::UniformType::Sampler);

    // Distance-obscurance fog uniforms (M17). Default to 0 (the fog factor is 0,
    // so the fragment shader's mix() returns the un-fogged fragment), keeping
    // every scene byte-identical until a game calls setFog(). They are pushed
    // each frame in render() from the `fog` policy member.
    fogColorU  = bgfx::createUniform("u_fogColor",  bgfx::UniformType::Vec4);
    fogParamsU = bgfx::createUniform("u_fogParams", bgfx::UniformType::Vec4);
    // Clip planes (Task 6): a vec4 ARRAY uniform, one (normal, w) per slot. All-zero
    // (the default) makes the vertex shader's signed distance 0, so nothing is discarded.
    clipPlaneU = bgfx::createUniform("u_clipPlane", bgfx::UniformType::Vec4,
                                     static_cast<uint16_t>(kMaxClipPlanes));
    const uint32_t kWhitePixel = 0xffffffff;
    whiteTex = bgfx::createTexture2D(
        1, 1, false, 1, bgfx::TextureFormat::RGBA8, 0,
        bgfx::copy(&kWhitePixel, sizeof(kWhitePixel)));
    atlasTex = whiteTex;

    const bgfx::RendererType::Enum rendererType = bgfx::getRendererType();
    bgfx::ShaderHandle vsh = bgfx::createEmbeddedShader(s_embeddedShaders, rendererType, "vs_voxel");
    bgfx::ShaderHandle fsh = bgfx::createEmbeddedShader(s_embeddedShaders, rendererType, "fs_voxel");
    program = bgfx::createProgram(vsh, fsh, true);
    if (!bgfx::isValid(program))
        std::cerr << "[BgfxRenderer] Failed to create shader program\n";

#if VOXEL_HAS_INSTANCED_SHADER
    // Instanced meshes reuse the voxel fragment shader (atlas + fog + clip planes).
    // A second fs_voxel handle is created because createProgram(..., true) hands each
    // program ownership of its shaders; two programs cannot share one handle.
    {
        bgfx::ShaderHandle ivs = bgfx::createEmbeddedShader(s_instancedShaders, rendererType, "vs_instanced");
        bgfx::ShaderHandle ifs = bgfx::createEmbeddedShader(s_embeddedShaders, rendererType, "fs_voxel");
        instancedProgram_ = bgfx::createProgram(ivs, ifs, true);
        if (!bgfx::isValid(instancedProgram_))
            std::cerr << "[BgfxRenderer] Instanced-mesh shader unavailable; createMesh will return Invalid\n";
    }
#endif

    initialized = true;
}

void BgfxRenderer::render() {
    if (!initialized) return;

    // Per-frame view matrix: camera sits at the floating-origin (local 0,0,0).
    // All voxel positions are already translated into camera-local space via
    // toLocalFloat(cameraPos) below, so only orientation enters the view matrix.
    //
    // Two paths share one result. The default (camera up == +Y, no roll) keeps the
    // historical float math verbatim, so every existing scene's view matrix is
    // byte-for-byte unchanged. When the game aligns the camera to a surface normal
    // (setCameraUp, M17), pitch/yaw/roll are reinterpreted in that up-frame via the
    // shared cameraBasis() so a player on the +X face of a body sees a level
    // horizon (docs/ARCHITECTURE.md §9/§18).
    bx::Vec3 eye = {0.0f, 0.0f, 0.0f};
    float view[16];
    const bool defaultUp =
        (cameraUp.x == 0.0f && cameraUp.y == 1.0f && cameraUp.z == 0.0f);
    if (defaultUp && cameraRot.z == 0.0f) {
        float sp = bx::sin(cameraRot.x), cp = bx::cos(cameraRot.x);
        float sy = bx::sin(cameraRot.y), cy = bx::cos(cameraRot.y);
        bx::Vec3 forward = {cp * sy, sp, cp * cy};
        bx::Vec3 at      = bx::add(eye, forward);
        bx::mtxLookAt(view, eye, at);
    } else {
        const CameraBasis b = cameraBasis(cameraRot.x, cameraRot.y, cameraRot.z,
                                          glm::dvec3(cameraUp.x, cameraUp.y, cameraUp.z));
        bx::Vec3 forward = {static_cast<float>(b.forward.x),
                            static_cast<float>(b.forward.y),
                            static_cast<float>(b.forward.z)};
        bx::Vec3 up      = {static_cast<float>(b.up.x),
                            static_cast<float>(b.up.y),
                            static_cast<float>(b.up.z)};
        bx::Vec3 at      = bx::add(eye, forward);
        bx::mtxLookAt(view, eye, at, up);
    }

    float proj[16];
    bx::mtxProj(proj, 60.0f,
                float(viewWidth) / float(viewHeight),
                0.01f, farClip,
                bgfx::getCaps()->homogeneousDepth);

    // Two views share the camera transform and the back buffer (with its depth):
    //   view 0 — opaque geometry, depth write on (clears color+depth, set at init)
    //   view 1 — translucent geometry, alpha-blended, depth test on / write off,
    //            no cull, drawn after view 0 so water composites over the terrain.
    // View 1 deliberately has no clear, so it keeps view 0's color and depth.
    // Re-assert the clear color each frame so setClearColor() takes effect at
    // runtime (e.g. matching the fog color to the background); view 1 still does
    // not clear, so it keeps view 0's color + depth.
    bgfx::setViewClear(0, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, clearColor, 1.0f, 0);
    bgfx::setViewTransform(0, view, proj);
    bgfx::setViewRect(0, 0, 0, static_cast<uint16_t>(viewWidth), static_cast<uint16_t>(viewHeight));
    bgfx::setViewTransform(1, view, proj);
    bgfx::setViewRect(1, 0, 0, static_cast<uint16_t>(viewWidth), static_cast<uint16_t>(viewHeight));

    // Opaque geometry. Our voxel faces are wound CCW with outward normals; under
    // bx's left-handed view/projection that makes the OUTWARD face the one bgfx
    // sees as back-facing, so BGFX_STATE_DEFAULT (which culls CW) would cull the
    // visible exterior and draw the hidden interior. With flat per-voxel color
    // that inversion is invisible on a convex single voxel (inside of the back
    // face is pixel-identical to outside of the front face) but shows up on the
    // terrain surface as see-through tops. Cull CCW (the interior) instead so the
    // exterior faces are kept. See docs/ARCHITECTURE.md §9.
    constexpr uint64_t kOpaqueState =
        (BGFX_STATE_DEFAULT & ~BGFX_STATE_CULL_MASK) | BGFX_STATE_CULL_CCW;

    constexpr uint64_t kTranslucentState =
        BGFX_STATE_WRITE_RGB | BGFX_STATE_DEPTH_TEST_LESS | BGFX_STATE_BLEND_ALPHA;

    // The atlas sampled by every voxel draw this frame. setTexture state is reset
    // by bgfx after each submit, so it is (re)bound before every submit below.
    // Falls back to the 1×1 white tile when no content atlas is installed.
    const bgfx::TextureHandle atlas =
        bgfx::isValid(atlasTex) ? atlasTex : whiteTex;

    // Distance-obscurance fog (M17). bgfx attaches each setUniform to the NEXT
    // submit and resets the range after it (renderer_d3d11 only re-commits user
    // constants when that range is non-empty), so the values must be (re)set
    // before EVERY draw — exactly like the atlas texture above. bindFog() does
    // that; density 0 (the default) makes the shader's fog mix a no-op, so an
    // un-fogged scene is byte-identical (see shaders/fs_voxel.sc, FogParams).
    const float fogColorVec[4]  = {fog.color.r, fog.color.g, fog.color.b, 0.0f};
    const float fogParamsVec[4] = {fog.near_m, fog.far_m, fog.density, 0.0f};
    // Clip planes ride the same per-draw rule, so they are re-bound here too. They are
    // packed relative to THIS frame's camera (floating origin) once, not per draw.
    const std::array<glm::vec4, kMaxClipPlanes> clipPacked = clipPlanes.pack(cameraPos);
    auto bindFog = [&]() {
        if (bgfx::isValid(fogColorU))  bgfx::setUniform(fogColorU,  fogColorVec);
        if (bgfx::isValid(fogParamsU)) bgfx::setUniform(fogParamsU, fogParamsVec);
        if (bgfx::isValid(clipPlaneU))
            bgfx::setUniform(clipPlaneU, clipPacked.data(), static_cast<uint16_t>(kMaxClipPlanes));
    };

    // Procedural sky (M17). When enabled, paint the background from a
    // view-direction gradient instead of the flat clear color. The unit sphere is
    // recolored each frame via skyColor() (the color depends on SkyParams and the
    // camera up) and drawn CAMERA-CENTERED at a radius just inside the far plane.
    //
    // Correctness is by depth TEST alone, independent of draw order and culling:
    // the sphere is centered on the eye, so every forward ray hits exactly one
    // surface point (the far hemisphere is behind the near plane) — no self-overlap
    // to cull. Drawn with DEPTH_TEST_LEQUAL and NO depth write, at radius
    // 0.999·farClip: it passes on empty pixels (cleared depth 1.0) and is rejected
    // wherever nearer geometry sits, whether the sky is submitted before or after
    // that geometry. Fog is forced off for this submit (density 0) so the
    // background itself is never fogged. When disabled the whole block is skipped,
    // so the flat clear color shows through byte-identically.
    if (sky.enabled && !skyDirs.empty() && bgfx::isValid(program) &&
        bgfx::isValid(skyIbo)) {
        const glm::vec3 up(cameraUp.x, cameraUp.y, cameraUp.z);
        auto packAbgr = [](const glm::vec3& c) -> uint32_t {
            auto u8 = [](float v) -> uint32_t {
                const float cl = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
                return static_cast<uint32_t>(cl * 255.0f + 0.5f);
            };
            return 0xff000000u | (u8(c.b) << 16) | (u8(c.g) << 8) | u8(c.r);
        };
        bgfx::TransientVertexBuffer tvb;
        bgfx::allocTransientVertexBuffer(&tvb, static_cast<uint32_t>(skyDirs.size()),
                                         VoxelVertex::layout);
        VoxelVertex* verts = reinterpret_cast<VoxelVertex*>(tvb.data);
        for (size_t i = 0; i < skyDirs.size(); ++i) {
            const glm::vec3 d = skyDirs[i];
            const uint32_t abgr = packAbgr(skyColor(sky, d, up));
            verts[i] = {d.x, d.y, d.z, abgr, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f};
        }
        const float r = farClip * 0.999f;
        float mtx[16];
        bx::mtxScale(mtx, r, r, r);
        constexpr uint64_t kSkyState =
            BGFX_STATE_WRITE_RGB | BGFX_STATE_DEPTH_TEST_LEQUAL;
        const float noFog[4] = {0.0f, 0.0f, 0.0f, 0.0f};  // density 0 → sky is never fogged
        bgfx::setState(kSkyState);
        bgfx::setTransform(mtx);
        bgfx::setVertexBuffer(0, &tvb);
        bgfx::setIndexBuffer(skyIbo);
        if (bgfx::isValid(atlasSampler))
            bgfx::setTexture(0, atlasSampler, atlas);
        if (bgfx::isValid(fogColorU))  bgfx::setUniform(fogColorU,  noFog);
        if (bgfx::isValid(fogParamsU)) bgfx::setUniform(fogParamsU, noFog);
        // The sky is a camera-centred dome; a cutaway plane must never slice it.
        const float noClip[4 * kMaxClipPlanes] = {};
        if (bgfx::isValid(clipPlaneU))
            bgfx::setUniform(clipPlaneU, noClip, static_cast<uint16_t>(kMaxClipPlanes));
        bgfx::submit(0, program);
    }

    bgfx::touch(0);

    for (const auto& pv : pendingVoxels) {
        bgfx::TransientVertexBuffer tvb;
        bgfx::allocTransientVertexBuffer(&tvb, 8, VoxelVertex::layout);
        VoxelVertex* verts = reinterpret_cast<VoxelVertex*>(tvb.data);
        std::memcpy(verts, kCubeTemplate, sizeof(kCubeTemplate));
        for (int i = 0; i < 8; ++i)
            verts[i].abgr = pv.abgr;

        // Floating origin: convert world-space position to camera-local float.
        // This keeps vertex values small in magnitude, preserving float32 precision
        // even at large world scales. See docs/ARCHITECTURE.md §9.
        glm::vec3 lp = pv.pos.toLocalFloat(cameraPos);
        float mtx[16];
        bx::mtxTranslate(mtx, lp.x, lp.y, lp.z);

        bgfx::setState(kOpaqueState);
        bgfx::setTransform(mtx);
        bgfx::setVertexBuffer(0, &tvb);
        bgfx::setIndexBuffer(ibo);
        if (bgfx::isValid(atlasSampler))
            bgfx::setTexture(0, atlasSampler, atlas);
        bindFog();
        if (bgfx::isValid(program))
            bgfx::submit(0, program);
    }

    // Instanced meshes (Task 7). Instance data buffers are TRANSIENT (valid for this frame
    // only), which is why submitInstances() only queues and the GPU work happens here.
    // One mesh may need several draws if the span exceeds what bgfx can hand out at once.
    if (bgfx::isValid(instancedProgram_)) {
        constexpr uint16_t kStride = static_cast<uint16_t>(kInstanceStrideFloats * sizeof(float));
        for (const PendingInstances& batch : pendingInstances_) {
            const auto it = meshes_.find(static_cast<uint32_t>(batch.mesh));
            if (it == meshes_.end()) continue;   // destroyed between submit and render
            // Pack once for the whole span, relative to THIS frame's camera.
            const std::vector<float> packed = packInstances(batch.instances, cameraPos);
            const uint32_t total = static_cast<uint32_t>(batch.instances.size());
            uint32_t done = 0;
            while (done < total) {
                const uint32_t n = bgfx::getAvailInstanceDataBuffer(total - done, kStride);
                if (n == 0) {
                    if (!warnedInstanceShortage_) {
                        warnedInstanceShortage_ = true;
                        std::cerr << "[BgfxRenderer] instance buffer exhausted; dropping "
                                  << (total - done) << " instances this frame\n";
                    }
                    break;
                }
                bgfx::InstanceDataBuffer idb;
                bgfx::allocInstanceDataBuffer(&idb, n, kStride);
                std::memcpy(idb.data, packed.data() + static_cast<size_t>(done) * kInstanceStrideFloats,
                            static_cast<size_t>(n) * kStride);
                bgfx::setState(kOpaqueState);
                bgfx::setVertexBuffer(0, it->second.vb);
                bgfx::setIndexBuffer(it->second.ib);
                bgfx::setInstanceDataBuffer(&idb);
                if (bgfx::isValid(atlasSampler))
                    bgfx::setTexture(0, atlasSampler, atlas);
                bindFog();   // fog + clip planes: re-bound before EVERY draw (see bindFog)
                bgfx::submit(0, instancedProgram_);
                done += n;
            }
        }
    }

    // View-frustum culling: discard chunks whose bounding sphere lies entirely
    // outside the camera frustum before sorting or submitting them to the GPU.
    Frustum frustum;
    frustum.update(cameraPos, cameraRot.x, cameraRot.y,
                   static_cast<double>(viewWidth) / static_cast<double>(viewHeight),
                   60.0, static_cast<double>(farClip),
                   glm::dvec3(cameraUp.x, cameraUp.y, cameraUp.z),
                   static_cast<double>(cameraRot.z));
    pendingChunks.erase(
        std::remove_if(pendingChunks.begin(), pendingChunks.end(),
                       [&frustum](const PendingChunk& pc) {
                           const double chunkWorld = pc.voxelSizeM * pc.sizeVoxels;
                           const double radius = chunkWorld * 0.8660254; // √3/2
                           const glm::dvec3 center =
                               pc.origin.value + glm::dvec3(chunkWorld * 0.5);
                           return !frustum.sphereVisible(center, radius);
                       }),
        pendingChunks.end());

    // Per-chunk static meshes: one draw call per non-empty batch, placed via a
    // floating-origin model transform of the chunk's world origin (ARCHITECTURE
    // §9). Opaque batch on view 0; translucent (water) batch on view 1.
    // Sort back-to-front so alpha-blended translucent faces composite correctly.
    std::sort(pendingChunks.begin(), pendingChunks.end(),
              [this](const PendingChunk& a, const PendingChunk& b) {
                  glm::vec3 da = a.origin.toLocalFloat(this->cameraPos);
                  glm::vec3 db = b.origin.toLocalFloat(this->cameraPos);
                  return glm::dot(da, da) > glm::dot(db, db);
              });
    for (const auto& pc : pendingChunks) {
        glm::vec3 lo = pc.origin.toLocalFloat(cameraPos);
        // model = translate(origin - camera) * scale(voxelSizeM): the mesh is in
        // voxel units (1 voxel == 1 unit); scaling places composite/immutable
        // layers at their own world size. Terminal (1 m) is unaffected.
        const float s = static_cast<float>(pc.voxelSizeM);
        float mtx[16];
        bx::mtxSRT(mtx, s, s, s, 0.0f, 0.0f, 0.0f, lo.x, lo.y, lo.z);

        if (bgfx::isValid(pc.opaqueIbh) && bgfx::isValid(program)) {
            bgfx::setState(kOpaqueState);
            bgfx::setTransform(mtx);
            bgfx::setVertexBuffer(0, pc.vbh);
            bgfx::setIndexBuffer(pc.opaqueIbh);
            if (bgfx::isValid(atlasSampler))
                bgfx::setTexture(0, atlasSampler, atlas);
            bindFog();
            bgfx::submit(0, program);
        }

        if (bgfx::isValid(pc.translucentIbh) && bgfx::isValid(program)) {
            bgfx::setState(kTranslucentState);
            bgfx::setTransform(mtx);
            bgfx::setVertexBuffer(0, pc.vbh);
            bgfx::setIndexBuffer(pc.translucentIbh);
            if (bgfx::isValid(atlasSampler))
                bgfx::setTexture(0, atlasSampler, atlas);
            bindFog();
            bgfx::submit(1, program);
        }
    }

    // Targeted-voxel highlights: the cube template drawn as a line list, scaled to
    // the voxel size and centered on the voxel. Depth-tested (LEQUAL) so edges on
    // the block surface still show, with no depth write so the outline never
    // occludes geometry. Drawn on view 0 after the opaque pass.
    constexpr uint64_t kLineState =
        BGFX_STATE_WRITE_RGB | BGFX_STATE_DEPTH_TEST_LEQUAL | BGFX_STATE_PT_LINES;
    // Removal-progress ramp: lerp an ABGR color's RGB toward pure red as t→1,
    // leaving alpha untouched. Drives the "about to break" outline cue.
    auto rampToRed = [](uint32_t base, float t) -> uint32_t {
        if (t < 0.0f) return base;               // no removal in progress
        if (t > 1.0f) t = 1.0f;
        const uint32_t a = base & 0xff000000u;
        const float b = static_cast<float>((base >> 16) & 0xffu);
        const float g = static_cast<float>((base >> 8)  & 0xffu);
        const float r = static_cast<float>( base        & 0xffu);
        const uint32_t rr = static_cast<uint32_t>(r + t * (255.0f - r));
        const uint32_t gg = static_cast<uint32_t>(g * (1.0f - t));
        const uint32_t bb = static_cast<uint32_t>(b * (1.0f - t));
        return a | (bb << 16) | (gg << 8) | rr;
    };
    for (const auto& ph : pendingHighlights) {
        const uint32_t color = rampToRed(ph.abgr, ph.progress);
        bgfx::TransientVertexBuffer tvb;
        bgfx::allocTransientVertexBuffer(&tvb, 8, VoxelVertex::layout);
        VoxelVertex* verts = reinterpret_cast<VoxelVertex*>(tvb.data);
        std::memcpy(verts, kCubeTemplate, sizeof(kCubeTemplate));
        for (int i = 0; i < 8; ++i)
            verts[i].abgr = color;

        glm::vec3 lp = ph.center.toLocalFloat(cameraPos);
        // Scale the unit (±0.5) template up to the voxel size, nudged out slightly
        // so the wireframe sits just outside the block faces (avoids z-fighting).
        float mtx[16];
        bx::mtxSRT(mtx, ph.size * 1.02f, ph.size * 1.02f, ph.size * 1.02f,
                   0.0f, 0.0f, 0.0f, lp.x, lp.y, lp.z);

        if (bgfx::isValid(program)) {
            bgfx::setState(kLineState);
            bgfx::setTransform(mtx);
            bgfx::setVertexBuffer(0, &tvb);
            bgfx::setIndexBuffer(lineIbo);
            if (bgfx::isValid(atlasSampler))
                bgfx::setTexture(0, atlasSampler, atlas);
            bindFog();
            bgfx::submit(0, program);
        }
    }

    // Debug-text overlays (8x16 character cells): a centered crosshair '+', the
    // top-left setHudText() lines, and the immediate-mode cell-grid overlay
    // (hud* draw list, M17 C2). All share one debug-text pass, cleared once per
    // frame.
    const bool wantText = crosshair || !hudLines.empty() || !hudCmds.empty();
    bgfx::setDebug(wantText ? BGFX_DEBUG_TEXT : BGFX_DEBUG_NONE);
    if (wantText) {
        bgfx::dbgTextClear();
        if (crosshair) {
            const uint16_t chX = static_cast<uint16_t>((viewWidth  / 8) / 2);
            const uint16_t chY = static_cast<uint16_t>((viewHeight / 16) / 2);
            bgfx::dbgTextPrintf(chX, chY, 0x0f, "+");
        }
        for (size_t i = 0; i < hudLines.size(); ++i)
            bgfx::dbgTextPrintf(1, static_cast<uint16_t>(1 + i), 0x0f, "%s",
                                hudLines[i].c_str());
        // Replay the immediate-mode draw list in submission order so later calls
        // paint over earlier ones (e.g. a selection box over an inventory panel).
        for (const HudCmd& c : hudCmds) {
            switch (c.kind) {
                case HudCmd::Text:
                    bgfx::dbgTextPrintf(static_cast<uint16_t>(c.col),
                                        static_cast<uint16_t>(c.row),
                                        c.attr, "%s", c.text.c_str());
                    break;
                case HudCmd::Fill: {
                    const std::string run(static_cast<size_t>(c.w), c.glyph);
                    for (int r = 0; r < c.h; ++r)
                        bgfx::dbgTextPrintf(static_cast<uint16_t>(c.col),
                                            static_cast<uint16_t>(c.row + r),
                                            c.attr, "%s", run.c_str());
                    break;
                }
                case HudCmd::Cells:
                    bgfx::dbgTextImage(static_cast<uint16_t>(c.col),
                                       static_cast<uint16_t>(c.row),
                                       static_cast<uint16_t>(c.w),
                                       static_cast<uint16_t>(c.h),
                                       c.cells.data(),
                                       static_cast<uint16_t>(c.w * 2));
                    break;
            }
        }
    }
    hudCmds.clear();

    // Overlay passes (RmlUi / ImGui / any game UI). They run AFTER the scene views
    // 0 and 1 have been fully submitted so view ids 2+ sort after them (bgfx
    // executes views in id order), and BEFORE bgfx::frame() because that call
    // flushes everything submitted so far. Each pass gets its own sequential view
    // covering the whole back buffer; scissor/state/programs are the pass's job.
    overlays_.runAll(static_cast<int>(viewWidth), static_cast<int>(viewHeight),
        [this](uint16_t viewId) {
            bgfx::setViewRect(viewId, 0, 0, static_cast<uint16_t>(viewWidth),
                              static_cast<uint16_t>(viewHeight));
            // Sequential = draw order is submission order, which UI libraries need
            // (painter's-algorithm layering); the default depth sorting would
            // reorder translucent widgets.
            bgfx::setViewMode(viewId, bgfx::ViewMode::Sequential);
        });

    pendingVoxels.clear();
    pendingInstances_.clear();
    pendingChunks.clear();
    pendingHighlights.clear();
    bgfx::frame();
    const bgfx::Stats* stats = bgfx::getStats();
    lastDrawCalls = stats ? stats->numDraw : 0;
}

void BgfxRenderer::drawVoxel(const WorldCoord& position, uint32_t abgr) {
    pendingVoxels.push_back({position, abgr});
}

void BgfxRenderer::hudText(int col, int row, uint8_t attr, const std::string& text) {
    HudCmd c;
    c.kind = HudCmd::Text;
    c.col = col; c.row = row; c.w = 0; c.h = 0;
    c.attr = attr; c.glyph = 0;
    c.text = text;
    hudCmds.push_back(std::move(c));
}

void BgfxRenderer::hudFill(int col, int row, int w, int h, uint8_t attr, char glyph) {
    if (w <= 0 || h <= 0) return;
    HudCmd c;
    c.kind = HudCmd::Fill;
    c.col = col; c.row = row; c.w = w; c.h = h;
    c.attr = attr; c.glyph = glyph;
    hudCmds.push_back(std::move(c));
}

void BgfxRenderer::hudCells(int col, int row, int w, int h, const uint8_t* cells) {
    if (w <= 0 || h <= 0 || !cells) return;
    HudCmd c;
    c.kind = HudCmd::Cells;
    c.col = col; c.row = row; c.w = w; c.h = h;
    c.attr = 0; c.glyph = 0;
    c.cells.assign(cells, cells + static_cast<size_t>(w) * h * 2);
    hudCmds.push_back(std::move(c));
}

void BgfxRenderer::renderWorld(const World& world) {
    for (int z = 0; z < world.getDepth(); ++z) {
        for (int y = 0; y < world.getHeight(); ++y) {
            for (int x = 0; x < world.getWidth(); ++x) {
                const Voxel& v = world.getVoxel(x, y, z);
                if (!v.isEmpty())
                    drawVoxel(WorldCoord(double(x), double(y), double(z)),
                              palette::color(v.material.palette_index));
            }
        }
    }
}

void BgfxRenderer::renderChunk(const ChunkMesh& mesh, const WorldCoord& chunkOrigin,
                               double voxelSizeM) {
    if (mesh.empty()) return;
    pendingChunks.push_back({chunkOrigin, voxelSizeM, mesh.sizeVoxels(),
                             mesh.vbh(), mesh.opaqueIbh(), mesh.translucentIbh()});
}

void BgfxRenderer::drawVoxelHighlight(const WorldCoord& center, float size, uint32_t abgr,
                                     float progress) {
    pendingHighlights.push_back({center, size, abgr, progress});
}

void BgfxRenderer::setViewport(int width, int height) {
    viewWidth  = static_cast<uint32_t>(width);
    viewHeight = static_cast<uint32_t>(height);
    bgfx::reset(viewWidth, viewHeight, BGFX_RESET_VSYNC);
    bgfx::setViewRect(0, 0, 0, static_cast<uint16_t>(viewWidth), static_cast<uint16_t>(viewHeight));
}

void BgfxRenderer::setCameraPosition(const WorldCoord& pos) {
    cameraPos = pos;
}

void BgfxRenderer::setCameraRotation(float pitch, float yaw, float roll) {
    cameraRot = {pitch, yaw, roll};
}

void BgfxRenderer::setCameraUp(const glm::vec3& worldUp) {
    // A zero vector would degenerate the basis (e.g. a game forwarding -gravity in
    // zero-g): keep the last good up rather than collapsing the view.
    if (worldUp.x == 0.0f && worldUp.y == 0.0f && worldUp.z == 0.0f) return;
    cameraUp = {worldUp.x, worldUp.y, worldUp.z};
}

void BgfxRenderer::setFog(const FogParams& f) {
    fog = f;
}

MeshHandle BgfxRenderer::createMesh(std::span<const InstancedMeshVertex> vertices,
                                    std::span<const uint32_t> indices) {
    if (!initialized || !bgfx::isValid(instancedProgram_)) return MeshHandle::Invalid;
    // An out-of-range index would make the GPU read past the buffer, so reject it here.
    if (!isValidMeshData(vertices.size(), indices)) return MeshHandle::Invalid;

    // bgfx::copy: the caller's spans need not outlive this call.
    const bgfx::VertexBufferHandle vb = bgfx::createVertexBuffer(
        bgfx::copy(vertices.data(), static_cast<uint32_t>(vertices.size_bytes())), VoxelVertex::layout);
    const bgfx::IndexBufferHandle ib = bgfx::createIndexBuffer(
        bgfx::copy(indices.data(), static_cast<uint32_t>(indices.size_bytes())), BGFX_BUFFER_INDEX32);
    if (!bgfx::isValid(vb) || !bgfx::isValid(ib)) {   // buffer-handle cap hit (see architecture.md)
        if (bgfx::isValid(vb)) bgfx::destroy(vb);
        if (bgfx::isValid(ib)) bgfx::destroy(ib);
        return MeshHandle::Invalid;
    }
    const uint32_t id = nextMeshId_++;
    meshes_[id] = {vb, ib};
    return static_cast<MeshHandle>(id);
}

void BgfxRenderer::destroyMesh(MeshHandle mesh) {
    const auto it = meshes_.find(static_cast<uint32_t>(mesh));
    if (it == meshes_.end()) return;   // Invalid/unknown: ignore
    bgfx::destroy(it->second.vb);
    bgfx::destroy(it->second.ib);
    meshes_.erase(it);
}

void BgfxRenderer::submitInstances(MeshHandle mesh, std::span<const InstanceDesc> instances,
                                   uint32_t /*flags*/) {
    if (instances.empty() || meshes_.find(static_cast<uint32_t>(mesh)) == meshes_.end()) return;
    pendingInstances_.push_back({mesh, std::vector<InstanceDesc>(instances.begin(), instances.end())});
}

void BgfxRenderer::setClipPlane(int slot, const WorldCoord& pointOnPlane, const glm::vec3& normal) {
    clipPlanes.set(slot, pointOnPlane, normal);  // out-of-range slots are ignored by the set
}

void BgfxRenderer::setSky(const SkyParams& s) {
    sky = s;
}

void BgfxRenderer::setClearColor(const glm::vec3& rgb) {
    // Pack to bgfx's 0xRRGGBBAA clear format (R in the high byte), opaque alpha.
    auto u8 = [](float c) -> uint32_t {
        const float clamped = c < 0.0f ? 0.0f : (c > 1.0f ? 1.0f : c);
        return static_cast<uint32_t>(clamped * 255.0f + 0.5f);
    };
    clearColor = (u8(rgb.r) << 24) | (u8(rgb.g) << 16) | (u8(rgb.b) << 8) | 0xffu;
}

void BgfxRenderer::cleanup() {
    if (bgfx::isValid(ibo))     { bgfx::destroy(ibo);     ibo     = BGFX_INVALID_HANDLE; }
    if (bgfx::isValid(lineIbo)) { bgfx::destroy(lineIbo); lineIbo = BGFX_INVALID_HANDLE; }
    if (bgfx::isValid(skyIbo))  { bgfx::destroy(skyIbo);  skyIbo  = BGFX_INVALID_HANDLE; }
    for (auto& [id, m] : meshes_) { bgfx::destroy(m.vb); bgfx::destroy(m.ib); }
    meshes_.clear();
    if (bgfx::isValid(instancedProgram_)) { bgfx::destroy(instancedProgram_); instancedProgram_ = BGFX_INVALID_HANDLE; }
    if (bgfx::isValid(program)) { bgfx::destroy(program); program = BGFX_INVALID_HANDLE; }
    // The engine owns only the sampler uniform and the 1×1 white tile; a content
    // atlas installed via setAtlas() is owned and freed by the texture pipeline.
    if (bgfx::isValid(atlasSampler)) { bgfx::destroy(atlasSampler); atlasSampler = BGFX_INVALID_HANDLE; }
    if (bgfx::isValid(fogColorU))    { bgfx::destroy(fogColorU);    fogColorU    = BGFX_INVALID_HANDLE; }
    if (bgfx::isValid(fogParamsU))   { bgfx::destroy(fogParamsU);   fogParamsU   = BGFX_INVALID_HANDLE; }
    if (bgfx::isValid(clipPlaneU))   { bgfx::destroy(clipPlaneU);   clipPlaneU   = BGFX_INVALID_HANDLE; }
    if (bgfx::isValid(whiteTex))     { bgfx::destroy(whiteTex);     whiteTex     = BGFX_INVALID_HANDLE; }
    atlasTex = BGFX_INVALID_HANDLE;
}

void BgfxRenderer::shutdown() {
    if (!initialized) return;
    cleanup();
    bgfx::shutdown();
    initialized = false;
}
