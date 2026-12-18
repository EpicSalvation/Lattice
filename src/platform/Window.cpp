#include "platform/Window.h"
#include "platform/LinuxBackend.h"

#include <GLFW/glfw3.h>

// Native-access entry points must be requested per platform before including
// the native header. bgfx renders into the handles these expose.
#if defined(_WIN32)
  #define GLFW_EXPOSE_NATIVE_WIN32
#elif defined(__APPLE__)
  #define GLFW_EXPOSE_NATIVE_COCOA
#elif defined(__linux__)
  #define GLFW_EXPOSE_NATIVE_X11
  #define GLFW_EXPOSE_NATIVE_WAYLAND   // needed for glfwGetWaylandWindow/Display
#endif
#include <GLFW/glfw3native.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <stdexcept>

namespace platform {

namespace {
void glfwErrorCallback(int code, const char* description) {
    std::fprintf(stderr, "[Window] GLFW error %d: %s\n", code, description);
}

// GLFW callbacks are plain C function pointers, so the owning Window is recovered
// from the window user pointer set in the constructor. Each handler translates the
// GLFW event into an InputEvent and offers it to the registered UI consumers; the
// return value is deliberately dropped here because polling gameplay cannot be
// intercepted — adapters publish wantsMouse/wantsKeyboard for that case.
InputCapture* captureOf(GLFWwindow* w) {
    auto* win = static_cast<Window*>(glfwGetWindowUserPointer(w));
    return win ? &win->input() : nullptr;
}
void onKey(GLFWwindow* w, int key, int, int action, int mods) {
    if (auto* c = captureOf(w)) { InputEvent e; e.type = InputEventType::Key; e.key = key; e.action = action; e.mods = mods; c->dispatch(e); }
}
void onChar(GLFWwindow* w, unsigned int cp) {
    if (auto* c = captureOf(w)) { InputEvent e; e.type = InputEventType::Char; e.codepoint = cp; c->dispatch(e); }
}
void onMouseButton(GLFWwindow* w, int button, int action, int mods) {
    if (auto* c = captureOf(w)) {
        InputEvent e; e.type = InputEventType::MouseButton; e.key = button; e.action = action; e.mods = mods;
        glfwGetCursorPos(w, &e.x, &e.y);  // UI hit-testing needs the position at click time
        c->dispatch(e);
    }
}
void onCursor(GLFWwindow* w, double x, double y) {
    if (auto* c = captureOf(w)) { InputEvent e; e.type = InputEventType::MouseMove; e.x = x; e.y = y; c->dispatch(e); }
}
void onScroll(GLFWwindow* w, double dx, double dy) {
    if (auto* c = captureOf(w)) { InputEvent e; e.type = InputEventType::Scroll; e.x = dx; e.y = dy; c->dispatch(e); }
}
}  // namespace

Window::Window(int width, int height, const std::string& title) {
    glfwSetErrorCallback(glfwErrorCallback);

#if defined(__linux__) && defined(GLFW_PLATFORM_X11) && defined(GLFW_PLATFORM_WAYLAND)
    {
        // Gather the facts, then let the (unit-tested) pure policy decide. See
        // platform/LinuxBackend.h for why this is not a one-line hint any more.
        // glfwPlatformSupported is legal before glfwInit and tells us what THIS
        // GLFW build contains, so we never request a backend it lacks (that would
        // make glfwInit fail instead of falling back).
        auto envSet = [](const char* name) {
            const char* v = std::getenv(name);
            return v && *v;
        };
        LinuxBackendInputs in;
        in.waylandSession = envSet("WAYLAND_DISPLAY");
        in.x11Session     = envSet("DISPLAY");
        const char* force = std::getenv("LATTICE_FORCE_X11");
        in.forceX11       = force && std::string(force) == "1";
        in.glfwHasWayland = glfwPlatformSupported(GLFW_PLATFORM_WAYLAND) == GLFW_TRUE;
        in.glfwHasX11     = glfwPlatformSupported(GLFW_PLATFORM_X11) == GLFW_TRUE;
        switch (chooseLinuxBackend(in)) {
            case LinuxBackend::Wayland: glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_WAYLAND); break;
            case LinuxBackend::X11:     glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_X11);     break;
            case LinuxBackend::Auto:    break;  // GLFW's own default order
        }
    }
#endif

    if (!glfwInit())
        throw std::runtime_error("[Window] glfwInit failed");

    // bgfx owns the graphics device; GLFW must not create a GL/GLES context.
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);

    window_ = glfwCreateWindow(width, height, title.c_str(), nullptr, nullptr);
    if (!window_) {
        glfwTerminate();
        throw std::runtime_error("[Window] glfwCreateWindow failed");
    }

    // Route events to UI overlays (see InputCapture.h). Installed after creation so
    // the user pointer is valid before any callback can fire.
    glfwSetWindowUserPointer(window_, this);
    glfwSetKeyCallback(window_, onKey);
    glfwSetCharCallback(window_, onChar);
    glfwSetMouseButtonCallback(window_, onMouseButton);
    glfwSetCursorPosCallback(window_, onCursor);
    glfwSetScrollCallback(window_, onScroll);
}

Window::~Window() {
    if (window_) glfwDestroyWindow(window_);
    glfwTerminate();
}

NativeWindowHandles Window::nativeHandles() const {
    NativeWindowHandles handles;
#if defined(_WIN32)
    handles.window = static_cast<void*>(glfwGetWin32Window(window_));
#elif defined(__APPLE__)
    handles.window = glfwGetCocoaWindow(window_);  // 'id' is void* in non-ObjC builds
#elif defined(__linux__)
    // The backend was chosen at construction, so ask GLFW which one it actually
    // initialised: an X11 fallback must still hand out X11 handles.
    if (glfwGetPlatform() == GLFW_PLATFORM_WAYLAND) {
        // bgfx wants the raw wl_surface + wl_display and wraps the surface in a
        // wl_egl_window itself (glcontext_egl.cpp), so do NOT create one here.
        handles.window  = static_cast<void*>(glfwGetWaylandWindow(window_));
        handles.display = static_cast<void*>(glfwGetWaylandDisplay());
        handles.wayland = true;  // BgfxRenderer sets bgfx::NativeWindowHandleType::Wayland from this
    } else {
        handles.window =
            reinterpret_cast<void*>(static_cast<uintptr_t>(glfwGetX11Window(window_)));
        handles.display = glfwGetX11Display();
    }
#endif
    return handles;
}

bool Window::shouldClose() const {
    return glfwWindowShouldClose(window_) != 0;
}

void Window::pollEvents() {
    glfwPollEvents();
}

void Window::framebufferSize(int& width, int& height) const {
    glfwGetFramebufferSize(window_, &width, &height);
}

}  // namespace platform
