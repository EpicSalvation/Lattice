// Tests for the pure Linux windowing-backend selector (platform/LinuxBackend.h).
//
// The selector is deliberately a pure function of its inputs (environment
// facts + what the linked GLFW was built with) so every combination can be
// checked here without a display server. Actually opening a Wayland window
// needs a real compositor and is verified by hand (roadmap human item H5).

#include "platform/LinuxBackend.h"

#include <gtest/gtest.h>

using platform::LinuxBackend;
using platform::LinuxBackendInputs;
using platform::chooseLinuxBackend;

namespace {
// A typical Wayland desktop with a GLFW that has both backends compiled in.
LinuxBackendInputs waylandDesktop() {
    LinuxBackendInputs in;
    in.waylandSession = true;  in.x11Session = true;   // XWayland also sets DISPLAY
    in.glfwHasWayland = true;  in.glfwHasX11 = true;
    return in;
}
}  // namespace

TEST(LinuxBackendSelect, WaylandSessionPrefersWayland) {
    EXPECT_EQ(chooseLinuxBackend(waylandDesktop()), LinuxBackend::Wayland);
}

TEST(LinuxBackendSelect, PlainX11SessionUsesX11) {
    auto in = waylandDesktop();
    in.waylandSession = false;
    EXPECT_EQ(chooseLinuxBackend(in), LinuxBackend::X11);
}

TEST(LinuxBackendSelect, ForceX11OverridesWaylandSession) {
    auto in = waylandDesktop();
    in.forceX11 = true;     // LATTICE_FORCE_X11=1 escape hatch for driver/compositor bugs
    EXPECT_EQ(chooseLinuxBackend(in), LinuxBackend::X11);
}

TEST(LinuxBackendSelect, WaylandSessionButGlfwLacksWaylandFallsBackToX11) {
    auto in = waylandDesktop();
    in.glfwHasWayland = false;   // GLFW built without the Wayland backend
    EXPECT_EQ(chooseLinuxBackend(in), LinuxBackend::X11);
}

TEST(LinuxBackendSelect, ForceX11IgnoredWhenGlfwHasNoX11) {
    auto in = waylandDesktop();
    in.forceX11 = true;
    in.glfwHasX11 = false;       // honouring the override would make glfwInit fail
    EXPECT_EQ(chooseLinuxBackend(in), LinuxBackend::Wayland);
}

TEST(LinuxBackendSelect, NoSessionHintsLeavesChoiceToGlfw) {
    LinuxBackendInputs in;       // headless / unknown: nothing set
    in.glfwHasWayland = true; in.glfwHasX11 = true;
    EXPECT_EQ(chooseLinuxBackend(in), LinuxBackend::X11)
        << "with no hints we keep the historical X11 default (works under xvfb)";
}

TEST(LinuxBackendSelect, NeitherBackendCompiledInReturnsAuto) {
    LinuxBackendInputs in;
    EXPECT_EQ(chooseLinuxBackend(in), LinuxBackend::Auto);
}
