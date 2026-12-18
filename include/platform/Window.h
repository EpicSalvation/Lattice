#pragma once

#include "platform/NativeWindowHandles.h"
#include "platform/InputCapture.h"

#include <string>

struct GLFWwindow;

namespace platform {

// A GLFW-backed application window.
//
// The window creates no graphics context of its own (GLFW_NO_API) — bgfx owns
// the device and renders into the native handle exposed by nativeHandles().
// One Window owns GLFW's global state for the process; construct exactly one.
//
// Linux note: the backend is chosen at construction by platform::chooseLinuxBackend
// (native Wayland on a Wayland session, else X11). Set LATTICE_FORCE_X11=1 to force
// X11/XWayland if a compositor or driver misbehaves.
class Window {
public:
    // Throws std::runtime_error if GLFW or window creation fails.
    Window(int width, int height, const std::string& title);
    ~Window();

    Window(const Window&)            = delete;
    Window& operator=(const Window&) = delete;

    // Native handles for the renderer to populate bgfx::PlatformData.
    NativeWindowHandles nativeHandles() const;

    bool shouldClose() const;
    void pollEvents();

    // Framebuffer size in pixels (may differ from window size on HiDPI displays).
    void framebufferSize(int& width, int& height) const;

    GLFWwindow* glfwHandle() const { return window_; }

    /// Event routing for UI overlays. The window forwards GLFW key/char/mouse/scroll
    /// events here; gameplay that consumes events should only act on those for which
    /// input().dispatch() returned false. Polling-style gameplay (glfwGetKey) should
    /// consult wantsMouse()/wantsKeyboard() instead. Note: GLFW permits one callback
    /// per event kind, so a UI adapter must NOT install its own GLFW callbacks on this
    /// window; it registers a consumer here instead.
    InputCapture&       input()       { return input_; }
    const InputCapture& input() const { return input_; }

private:
    GLFWwindow*  window_ = nullptr;
    InputCapture input_;
};

}  // namespace platform
