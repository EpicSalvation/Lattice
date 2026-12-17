#pragma once

// Routes window input events to UI libraries before gameplay sees them.
//
// WHY: with a UI overlay on screen (RmlUi or ImGui, possibly both) a click on a
// button must not also fire "place block" in the world, and typing in a text box
// must not move the player. Each UI adapter registers a consumer; events are offered
// to consumers from highest priority down and the first to return true swallows the
// event. Gameplay code that POLLS input (glfwGetKey, as the demos do) cannot be
// intercepted that way, so adapters also publish "wants mouse/keyboard" flags each
// frame (the same idea as ImGui's io.WantCaptureMouse) which polling code checks.
//
// No GLFW types here: `key`, `button` and `mods` carry GLFW's integer codes, which
// UI adapters (that link GLFW anyway) can use directly.

#include <cstdint>
#include <functional>
#include <vector>

namespace platform {

enum class InputEventType : uint8_t { Key, Char, MouseButton, MouseMove, Scroll };

struct InputEvent {
    InputEventType type = InputEventType::Key;
    int      key       = 0;   ///< GLFW key code (Key) or GLFW mouse button (MouseButton)
    int      action    = 0;   ///< 0 release, 1 press, 2 repeat (GLFW convention)
    int      mods      = 0;   ///< GLFW modifier bitfield
    uint32_t codepoint = 0;   ///< Unicode scalar (Char only)
    double   x = 0, y = 0;    ///< cursor position (MouseMove/MouseButton) or scroll delta (Scroll)
};

using InputConsumerHandle = uint32_t;  ///< 0 is invalid

class InputCapture {
public:
    /// A consumer returns true if it handled (swallowed) the event.
    using Consumer = std::function<bool(const InputEvent&)>;

    /// Higher `priority` is offered events first. Returns a handle for unregister().
    InputConsumerHandle registerConsumer(int priority, Consumer fn);
    void unregister(InputConsumerHandle h);

    /// Offers the event to consumers in descending priority (ties: registration
    /// order). Returns true if one swallowed it, so the caller must not forward it
    /// to gameplay.
    bool dispatch(const InputEvent& e) const;

    /// Published by UI adapters each frame so polling-style gameplay can ask
    /// "should I ignore the mouse/keyboard right now?". Flags from multiple
    /// adapters are OR-ed via setWants(owner, ...).
    void setWants(InputConsumerHandle owner, bool mouse, bool keyboard);
    bool wantsMouse() const;
    bool wantsKeyboard() const;

private:
    struct Entry { InputConsumerHandle handle; int priority; Consumer fn; };
    struct Wants { InputConsumerHandle owner; bool mouse; bool keyboard; };
    std::vector<Entry> consumers_;   // kept sorted: priority desc, then registration order
    std::vector<Wants> wants_;
    InputConsumerHandle next_ = 1;
};

}  // namespace platform
