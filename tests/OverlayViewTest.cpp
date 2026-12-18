// Overlay-pass bookkeeping and input routing (plan Task 1). Both are bgfx/GLFW-free
// by design so the "RmlUi and ImGui side by side" guarantees are testable headless.

#include "renderer/OverlayRegistry.h"
#include "platform/InputCapture.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {
// Records "<tag>@<viewId>" in call order so tests can assert both sequence and ids.
OverlayPass recorder(std::vector<std::string>& log, const std::string& tag, int order) {
    OverlayPass p;
    p.order = order;
    p.submit = [&log, tag](uint16_t view, int, int) { log.push_back(tag + "@" + std::to_string(view)); };
    return p;
}
}  // namespace

TEST(OverlayView, TwoPassesGetDistinctAscendingViewIdsFrom2) {
    std::vector<std::string> log;
    OverlayRegistry reg;
    reg.add(recorder(log, "a", 0));
    reg.add(recorder(log, "b", 100));
    reg.runAll(800, 600, [](uint16_t) {});
    ASSERT_EQ(log.size(), 2u);
    EXPECT_EQ(log[0], "a@2");
    EXPECT_EQ(log[1], "b@3");
}

TEST(OverlayView, OrderControlsDrawSequenceNotRegistrationOrder) {
    std::vector<std::string> log;
    OverlayRegistry reg;
    reg.add(recorder(log, "imgui", kOverlayOrderDebugUi));  // registered first...
    reg.add(recorder(log, "rml", kOverlayOrderGameUi));     // ...but must draw first
    reg.runAll(1, 1, [](uint16_t) {});
    EXPECT_EQ(log[0], "rml@2");
    EXPECT_EQ(log[1], "imgui@3");
}

TEST(OverlayView, EqualOrderFallsBackToRegistrationOrder) {
    std::vector<std::string> log;
    OverlayRegistry reg;
    reg.add(recorder(log, "first", 5));
    reg.add(recorder(log, "second", 5));
    reg.runAll(1, 1, [](uint16_t) {});
    EXPECT_EQ(log[0], "first@2");
}

TEST(OverlayView, RemovedPassNotCalledAndViewIdsCompact) {
    std::vector<std::string> log;
    OverlayRegistry reg;
    const OverlayHandle a = reg.add(recorder(log, "a", 0));
    reg.add(recorder(log, "b", 1));
    reg.remove(a);
    reg.remove(a);  // double removal is harmless
    reg.runAll(1, 1, [](uint16_t) {});
    ASSERT_EQ(log.size(), 1u);
    EXPECT_EQ(log[0], "b@2");  // ids are reassigned each frame, no gaps
}

TEST(OverlayView, EachPassCalledOncePerRunAndConfigureRunsFirst) {
    std::vector<std::string> log;
    OverlayRegistry reg;
    reg.add(recorder(log, "a", 0));
    reg.runAll(10, 20, [&log](uint16_t v) { log.push_back("cfg@" + std::to_string(v)); });
    ASSERT_EQ(log.size(), 2u);
    EXPECT_EQ(log[0], "cfg@2");
    EXPECT_EQ(log[1], "a@2");
}

TEST(OverlayView, PassMayRemoveItselfWhileRunning) {
    OverlayRegistry reg;
    int calls = 0;
    OverlayHandle self = 0;
    OverlayPass p;
    p.submit = [&](uint16_t, int, int) { ++calls; reg.remove(self); };
    self = reg.add(p);
    reg.runAll(1, 1, [](uint16_t) {});
    reg.runAll(1, 1, [](uint16_t) {});
    EXPECT_EQ(calls, 1);
}

TEST(OverlayView, EmptyCallbackRejected) {
    OverlayRegistry reg;
    EXPECT_EQ(reg.add(OverlayPass{}), 0u);
}

TEST(InputCapture, HigherPriorityConsumerSwallowsEvent) {
    platform::InputCapture in;
    int rmlSaw = 0, imguiSaw = 0;
    in.registerConsumer(0,   [&](const platform::InputEvent&) { ++rmlSaw;   return true; });
    in.registerConsumer(100, [&](const platform::InputEvent&) { ++imguiSaw; return true; });
    EXPECT_TRUE(in.dispatch({}));
    EXPECT_EQ(imguiSaw, 1);
    EXPECT_EQ(rmlSaw, 0);  // never offered: ImGui (higher priority) swallowed it
}

TEST(InputCapture, UnhandledEventFallsThroughToLowerPriorityThenGameplay) {
    platform::InputCapture in;
    int rmlSaw = 0;
    in.registerConsumer(100, [](const platform::InputEvent&) { return false; });
    in.registerConsumer(0,   [&](const platform::InputEvent&) { ++rmlSaw; return false; });
    EXPECT_FALSE(in.dispatch({}));  // nobody swallowed: gameplay may use it
    EXPECT_EQ(rmlSaw, 1);
}

TEST(InputCapture, UnregisteredConsumerIgnoredAndItsWantsCleared) {
    platform::InputCapture in;
    int saw = 0;
    const auto h = in.registerConsumer(0, [&](const platform::InputEvent&) { ++saw; return true; });
    in.setWants(h, true, true);
    EXPECT_TRUE(in.wantsMouse());
    in.unregister(h);
    EXPECT_FALSE(in.dispatch({}));
    EXPECT_EQ(saw, 0);
    EXPECT_FALSE(in.wantsMouse());     // closed UI must not leave the mouse "captured"
    EXPECT_FALSE(in.wantsKeyboard());
}

TEST(InputCapture, WantsAreOredAcrossAdapters) {
    platform::InputCapture in;
    const auto a = in.registerConsumer(0, [](const platform::InputEvent&) { return false; });
    const auto b = in.registerConsumer(1, [](const platform::InputEvent&) { return false; });
    in.setWants(a, false, true);
    in.setWants(b, true, false);
    EXPECT_TRUE(in.wantsMouse());
    EXPECT_TRUE(in.wantsKeyboard());
    in.setWants(b, false, false);
    EXPECT_FALSE(in.wantsMouse());
}
