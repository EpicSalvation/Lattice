// Clip-plane math and slot bookkeeping (roadmap Task 6). All of it is bgfx-free:
// the GPU side only uploads what ClipPlaneSet::pack() produces, so these tests pin
// down everything except the shader's final discard (checked visually, item H5).

#include "renderer/ClipPlane.h"
#include "renderer/Renderer.h"

#include <gtest/gtest.h>

namespace {
// Smallest concrete Renderer: overrides only the pure virtuals, so it exercises the
// DEFAULT setClipPlane (a game written against Renderer& must be safe on a backend
// without clipping, e.g. a null/test renderer).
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
}  // namespace

TEST(ClipPlane, ZeroNormalIsDisabled) {
    ClipPlane p;
    EXPECT_FALSE(p.enabled());
    p.normal = glm::vec3(0.0f, 1.0f, 0.0f);
    EXPECT_TRUE(p.enabled());
    p.normal = glm::vec3(0.0f);
    EXPECT_FALSE(p.enabled());
}

TEST(ClipPlane, SignedDistanceMatchesHandComputed) {
    ClipPlane p;
    p.point  = WorldCoord(0.0, 5.0, 0.0);
    p.normal = glm::vec3(0.0f, 1.0f, 0.0f);
    EXPECT_DOUBLE_EQ(p.signedDistance(WorldCoord(0.0, 7.0, 0.0)),  2.0);  // kept side
    EXPECT_DOUBLE_EQ(p.signedDistance(WorldCoord(0.0, 3.0, 0.0)), -2.0);  // clipped side
}

TEST(ClipPlane, SignedDistanceIsInMetresEvenForUnnormalisedNormal) {
    ClipPlane p;
    p.point  = WorldCoord(0.0, 0.0, 0.0);
    p.normal = glm::vec3(0.0f, 10.0f, 0.0f);   // caller passed a long vector
    EXPECT_DOUBLE_EQ(p.signedDistance(WorldCoord(0.0, 2.0, 0.0)), 2.0);
}

TEST(ClipPlane, DisabledPlaneNeverClipsAnything) {
    ClipPlane p;   // zero normal
    EXPECT_DOUBLE_EQ(p.signedDistance(WorldCoord(1e9, -1e9, 5.0)), 0.0);
}

TEST(ClipPlaneSet, PackIsCameraLocal) {
    ClipPlaneSet set;
    ASSERT_TRUE(set.set(0, WorldCoord(0.0, 5.0, 0.0), glm::vec3(0.0f, 1.0f, 0.0f)));
    // Camera at y=2: the plane is 3 m above the camera, so for camera-local points
    // dot(n,q)+w = q.y - 3.
    const glm::vec4 v = set.pack(WorldCoord(0.0, 2.0, 0.0))[0];
    EXPECT_FLOAT_EQ(v.x, 0.0f); EXPECT_FLOAT_EQ(v.y, 1.0f); EXPECT_FLOAT_EQ(v.z, 0.0f);
    EXPECT_FLOAT_EQ(v.w, -3.0f);
}

TEST(ClipPlaneSet, FarOriginKeepsPrecision) {
    // Floating-origin invariant: the subtraction happens in double before narrowing,
    // so a plane 1 m from a camera 1e9 m from the origin still packs w == -1.
    ClipPlaneSet set;
    set.set(0, WorldCoord(0.0, 1.0e9 + 1.0, 0.0), glm::vec3(0.0f, 1.0f, 0.0f));
    EXPECT_FLOAT_EQ(set.pack(WorldCoord(0.0, 1.0e9, 0.0))[0].w, -1.0f);
}

TEST(ClipPlaneSet, PackNormalisesTheNormal) {
    ClipPlaneSet set;
    set.set(0, WorldCoord(0, 0, 0), glm::vec3(0.0f, 4.0f, 0.0f));
    EXPECT_FLOAT_EQ(set.pack(WorldCoord(0, 0, 0))[0].y, 1.0f);
}

TEST(ClipPlaneSet, DisabledSlotPacksToAllZeros) {
    // All-zero => the shader computes distance 0 => never discards, which is what
    // keeps an unclipped scene byte-identical to the pre-clip renderer.
    ClipPlaneSet set;
    const auto packed = set.pack(WorldCoord(3.0, 4.0, 5.0));
    for (const auto& v : packed) EXPECT_EQ(v, glm::vec4(0.0f));
}

TEST(ClipPlaneSet, SettingZeroNormalDisablesTheSlot) {
    ClipPlaneSet set;
    set.set(1, WorldCoord(0, 0, 0), glm::vec3(1.0f, 0.0f, 0.0f));
    ASSERT_TRUE(set.pack(WorldCoord(0, 0, 0))[1] != glm::vec4(0.0f));
    set.set(1, WorldCoord(0, 0, 0), glm::vec3(0.0f));
    EXPECT_EQ(set.pack(WorldCoord(0, 0, 0))[1], glm::vec4(0.0f));
}

TEST(ClipPlaneSet, SlotOutOfRangeIgnored) {
    ClipPlaneSet set;
    EXPECT_FALSE(set.set(-1, WorldCoord(0, 0, 0), glm::vec3(0, 1, 0)));
    EXPECT_FALSE(set.set(kMaxClipPlanes, WorldCoord(0, 0, 0), glm::vec3(0, 1, 0)));
    for (const auto& v : set.pack(WorldCoord(0, 0, 0))) EXPECT_EQ(v, glm::vec4(0.0f));
}

TEST(ClipPlaneSet, SlotsAreIndependent) {
    ClipPlaneSet set;
    set.set(0, WorldCoord(0, 1, 0), glm::vec3(0, 1, 0));
    set.set(3, WorldCoord(2, 0, 0), glm::vec3(1, 0, 0));
    const auto p = set.pack(WorldCoord(0, 0, 0));
    EXPECT_FLOAT_EQ(p[0].w, -1.0f);
    EXPECT_EQ(p[1], glm::vec4(0.0f));
    EXPECT_FLOAT_EQ(p[3].w, -2.0f);
}

TEST(Renderer, DefaultRendererIgnoresClipPlaneCall) {
    MinimalRenderer r;
    r.setClipPlane(0, WorldCoord(0, 0, 0), glm::vec3(0, 1, 0));   // must not crash or throw
    r.setClipPlane(99, WorldCoord(0, 0, 0), glm::vec3(0, 1, 0));
    SUCCEED();
}
