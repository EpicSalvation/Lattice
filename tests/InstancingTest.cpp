// Instanced mesh submission: the pure, GPU-free parts (roadmap Task 7).
//
// The renderer's job is to turn each InstanceDesc into 16 floats the instanced vertex
// shader reads; everything that can go wrong numerically lives in that packing, so
// it is a free function tested here. Actual drawing is checked visually (item H5).

#include "renderer/Instancing.h"
#include "renderer/Renderer.h"

#include <gtest/gtest.h>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/constants.hpp>

#include <cstring>
#include <vector>

namespace {
// Smallest concrete Renderer: exercises the DEFAULT (no-instancing) virtuals.
class MinimalRenderer : public Renderer {
public:
    void initialize(const platform::NativeWindowHandles&, uint32_t, uint32_t) override {}
    void render() override {}
    void drawVoxel(const WorldCoord&, uint32_t) override {}
    void setViewport(int, int) override {}
    void setCameraPosition(const WorldCoord&) override {}
    void setCameraRotation(float, float, float) override {}
    void cleanup() override {}
    void shutdown() override {}
};

// Row-major 3x4 + color, as packed: [row0(4) row1(4) row2(4) rgba(4)].
struct Packed { float r0[4], r1[4], r2[4], rgba[4]; };
Packed pack1(const InstanceDesc& d, const WorldCoord& cam) {
    std::vector<float> v = packInstances(std::span<const InstanceDesc>(&d, 1), cam);
    Packed p{};
    EXPECT_EQ(v.size(), kInstanceStrideFloats);
    std::memcpy(&p, v.data(), sizeof(p));
    return p;
}
}  // namespace

TEST(Instancing, StrideIs64Bytes) {
    // bgfx requires instance strides to be a multiple of 16 bytes.
    EXPECT_EQ(kInstanceStrideFloats * sizeof(float), 64u);
    EXPECT_EQ((kInstanceStrideFloats * sizeof(float)) % 16u, 0u);
}

TEST(Instancing, PositionsAreCameraLocal) {
    InstanceDesc d; d.position = WorldCoord(10.0, 20.0, 30.0);
    const Packed p = pack1(d, WorldCoord(4.0, 5.0, 6.0));
    EXPECT_FLOAT_EQ(p.r0[3], 6.0f);    // translation lives in each row's .w
    EXPECT_FLOAT_EQ(p.r1[3], 15.0f);
    EXPECT_FLOAT_EQ(p.r2[3], 24.0f);
}

TEST(Instancing, FarOriginKeepsPrecision) {
    // Floating-origin invariant: subtract in double BEFORE narrowing. Narrowing 1e9
    // to float first would round to a multiple of 64 and lose the 1 m offset.
    InstanceDesc d; d.position = WorldCoord(1.0e9 + 1.0, 0.0, 0.0);
    EXPECT_FLOAT_EQ(pack1(d, WorldCoord(1.0e9, 0.0, 0.0)).r0[3], 1.0f);
}

TEST(Instancing, DefaultsGiveIdentityTransformAndWhite) {
    const Packed p = pack1(InstanceDesc{}, WorldCoord(0, 0, 0));
    EXPECT_FLOAT_EQ(p.r0[0], 1.0f); EXPECT_FLOAT_EQ(p.r0[1], 0.0f); EXPECT_FLOAT_EQ(p.r0[2], 0.0f);
    EXPECT_FLOAT_EQ(p.r1[1], 1.0f); EXPECT_FLOAT_EQ(p.r2[2], 1.0f);
    for (float c : p.rgba) EXPECT_FLOAT_EQ(c, 1.0f);
}

TEST(Instancing, ScaleScalesEachAxisIndependently) {
    InstanceDesc d; d.scale = glm::vec3(2.0f, 3.0f, 4.0f);
    const Packed p = pack1(d, WorldCoord(0, 0, 0));
    EXPECT_FLOAT_EQ(p.r0[0], 2.0f); EXPECT_FLOAT_EQ(p.r1[1], 3.0f); EXPECT_FLOAT_EQ(p.r2[2], 4.0f);
}

TEST(Instancing, RotationAppliesToLocalAxes) {
    // 90 degrees about +Z maps local +X to world +Y: the first COLUMN of the matrix is
    // (0,1,0), i.e. row1.x == 1 and row0.x == 0.
    InstanceDesc d;
    d.rotation = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0, 0, 1));
    const Packed p = pack1(d, WorldCoord(0, 0, 0));
    EXPECT_NEAR(p.r0[0], 0.0f, 1e-6f);
    EXPECT_NEAR(p.r1[0], 1.0f, 1e-6f);
    EXPECT_NEAR(p.r0[1], -1.0f, 1e-6f);
}

TEST(Instancing, ScaleIsAppliedBeforeRotation) {
    // M = R * S: scaling local X by 2 then rotating it onto +Y gives column 0 = (0,2,0).
    InstanceDesc d;
    d.scale    = glm::vec3(2.0f, 1.0f, 1.0f);
    d.rotation = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0, 0, 1));
    const Packed p = pack1(d, WorldCoord(0, 0, 0));
    EXPECT_NEAR(p.r1[0], 2.0f, 1e-6f);
    EXPECT_NEAR(p.r0[1], -1.0f, 1e-6f);   // local Y axis keeps unit length
}

TEST(Instancing, ColorUnpacksAbgrToFloatRgba) {
    InstanceDesc d; d.abgr = 0x80'00'80'FFu;   // a=0x80, b=0x00, g=0x80, r=0xFF
    const Packed p = pack1(d, WorldCoord(0, 0, 0));
    EXPECT_FLOAT_EQ(p.rgba[0], 1.0f);
    EXPECT_NEAR(p.rgba[1], 128.0f / 255.0f, 1e-6f);
    EXPECT_FLOAT_EQ(p.rgba[2], 0.0f);
    EXPECT_NEAR(p.rgba[3], 128.0f / 255.0f, 1e-6f);
}

TEST(Instancing, EmptySpanPacksNothing) {
    EXPECT_TRUE(packInstances({}, WorldCoord(0, 0, 0)).empty());
}

TEST(Instancing, ManyInstancesPackContiguously) {
    std::vector<InstanceDesc> v(1000);
    for (size_t i = 0; i < v.size(); ++i) v[i].position = WorldCoord(double(i), 0, 0);
    const auto out = packInstances(v, WorldCoord(0, 0, 0));
    ASSERT_EQ(out.size(), v.size() * kInstanceStrideFloats);
    EXPECT_FLOAT_EQ(out[999 * kInstanceStrideFloats + 3], 999.0f);
}

TEST(Instancing, ZeroLengthQuaternionFallsBackToIdentity) {
    // A default-constructed/garbage quaternion must not poison the GPU with NaNs.
    InstanceDesc d; d.rotation = glm::quat(0.0f, 0.0f, 0.0f, 0.0f);
    const Packed p = pack1(d, WorldCoord(0, 0, 0));
    EXPECT_FLOAT_EQ(p.r0[0], 1.0f);
    EXPECT_FALSE(std::isnan(p.r1[1]));
}

TEST(MeshValidation, AcceptsAWellFormedTriangle) {
    const uint32_t idx[] = {0, 1, 2};
    EXPECT_TRUE(isValidMeshData(3, idx));
}

TEST(MeshValidation, RejectsEmptyAndMalformedData) {
    const uint32_t ok[]    = {0, 1, 2};
    const uint32_t two[]   = {0, 1};
    const uint32_t oob[]   = {0, 1, 3};   // index 3 with only 3 vertices
    EXPECT_FALSE(isValidMeshData(0, ok));                              // no vertices
    EXPECT_FALSE(isValidMeshData(3, std::span<const uint32_t>{}));     // no indices
    EXPECT_FALSE(isValidMeshData(3, two));                             // not a multiple of 3
    EXPECT_FALSE(isValidMeshData(3, oob));                             // would read past the VB
}

TEST(InstancedMeshVertex, DefaultsSampleTheWhiteAtlasTile) {
    // Same convention as the voxel mesher: full-atlas sub-rect so an unconfigured mesh
    // samples the built-in white tile and shows just its vertex colour.
    InstancedMeshVertex v;
    EXPECT_FLOAT_EQ(v.atlasRect.x, 0.0f); EXPECT_FLOAT_EQ(v.atlasRect.y, 0.0f);
    EXPECT_FLOAT_EQ(v.atlasRect.z, 1.0f); EXPECT_FLOAT_EQ(v.atlasRect.w, 1.0f);
    EXPECT_EQ(v.abgr, 0xffffffffu);
}

TEST(Renderer, DefaultRendererInstancingIsInertAndInvalidHandleDrawsNothing) {
    MinimalRenderer r;
    const InstancedMeshVertex vs[3] = {};
    const uint32_t idx[]   = {0, 1, 2};
    const MeshHandle h = r.createMesh(vs, idx);
    EXPECT_EQ(h, MeshHandle::Invalid);                 // backend without instancing says so
    InstanceDesc d;
    r.submitInstances(h, std::span<const InstanceDesc>(&d, 1));   // must not crash
    r.submitInstances(MeshHandle{12345}, std::span<const InstanceDesc>(&d, 1));
    r.destroyMesh(h);
    SUCCEED();
}
