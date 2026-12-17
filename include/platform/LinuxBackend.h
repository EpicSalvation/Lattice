#pragma once

/**
 * @file LinuxBackend.h
 * @brief Pure policy for choosing GLFW's Linux windowing backend (Wayland vs X11).
 *
 * WHY THIS IS A SEPARATE PURE FUNCTION: the engine used to hard-force X11, so on a
 * Wayland desktop every game ran through XWayland (blurry fractional scaling,
 * worse input latency, no native HiDPI). Choosing correctly depends on four
 * independent facts (is this a Wayland session, is there an X11 display, what
 * backends was GLFW compiled with, did the user override) and a wrong choice
 * makes glfwInit() fail outright. Keeping the decision free of GLFW calls lets
 * every combination be unit-tested without a display server; Window.cpp only
 * gathers the facts and applies the answer.
 *
 * No GLFW types appear here (architecture.md §12: public headers stay library-free).
 */

namespace platform {

/// Which GLFW platform to request via glfwInitHint(GLFW_PLATFORM, ...).
enum class LinuxBackend {
    Wayland,  ///< native Wayland (wl_surface / wl_display handles)
    X11,      ///< X11 (or XWayland)
    Auto,     ///< let GLFW decide (neither backend is known to be available)
};

/// The facts the decision depends on, gathered by the caller.
struct LinuxBackendInputs {
    bool waylandSession = false;  ///< WAYLAND_DISPLAY is set and non-empty
    bool x11Session     = false;  ///< DISPLAY is set and non-empty (informational; XWayland sets it too)
    bool forceX11       = false;  ///< LATTICE_FORCE_X11=1: user escape hatch for compositor/driver bugs
    bool glfwHasWayland = false;  ///< glfwPlatformSupported(GLFW_PLATFORM_WAYLAND)
    bool glfwHasX11     = false;  ///< glfwPlatformSupported(GLFW_PLATFORM_X11)
};

/**
 * @brief Pick the backend. Rules, in priority order:
 *  1. forceX11 and GLFW can do X11  -> X11 (an override that GLFW cannot honour is
 *     ignored, because requesting an unavailable platform makes glfwInit fail).
 *  2. Wayland session and GLFW can do Wayland -> Wayland.
 *  3. GLFW can do X11 -> X11 (also the historical default, and what xvfb/headless
 *     CI sessions with neither variable set rely on).
 *  4. GLFW can only do Wayland -> Wayland.
 *  5. otherwise Auto.
 */
inline LinuxBackend chooseLinuxBackend(const LinuxBackendInputs& in) {
    if (in.forceX11 && in.glfwHasX11)        return LinuxBackend::X11;
    if (in.waylandSession && in.glfwHasWayland) return LinuxBackend::Wayland;
    if (in.glfwHasX11)                       return LinuxBackend::X11;
    if (in.glfwHasWayland)                   return LinuxBackend::Wayland;
    return LinuxBackend::Auto;
}

}  // namespace platform
