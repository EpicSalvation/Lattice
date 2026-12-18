#include "platform/InputCapture.h"

#include <algorithm>

namespace platform {

InputConsumerHandle InputCapture::registerConsumer(int priority, Consumer fn) {
    if (!fn) return 0;
    const InputConsumerHandle h = next_++;
    // Insert after the last entry whose priority is >= ours, which keeps the vector
    // sorted descending and stable (earlier registrations win ties).
    auto pos = std::find_if(consumers_.begin(), consumers_.end(),
                            [priority](const Entry& e) { return e.priority < priority; });
    consumers_.insert(pos, Entry{h, priority, std::move(fn)});
    return h;
}

void InputCapture::unregister(InputConsumerHandle h) {
    consumers_.erase(std::remove_if(consumers_.begin(), consumers_.end(),
                                    [h](const Entry& e) { return e.handle == h; }),
                     consumers_.end());
    // Drop the departing owner's published flags so a closed UI cannot leave the
    // game permanently believing the mouse is captured.
    wants_.erase(std::remove_if(wants_.begin(), wants_.end(),
                                [h](const Wants& w) { return w.owner == h; }),
                 wants_.end());
}

bool InputCapture::dispatch(const InputEvent& e) const {
    // Copy so a consumer that unregisters itself (UI closing on Escape) cannot
    // invalidate the iteration.
    const std::vector<Entry> snapshot = consumers_;
    for (const Entry& c : snapshot)
        if (c.fn(e)) return true;
    return false;
}

void InputCapture::setWants(InputConsumerHandle owner, bool mouse, bool keyboard) {
    for (Wants& w : wants_)
        if (w.owner == owner) { w.mouse = mouse; w.keyboard = keyboard; return; }
    wants_.push_back({owner, mouse, keyboard});
}

bool InputCapture::wantsMouse() const {
    return std::any_of(wants_.begin(), wants_.end(), [](const Wants& w) { return w.mouse; });
}

bool InputCapture::wantsKeyboard() const {
    return std::any_of(wants_.begin(), wants_.end(), [](const Wants& w) { return w.keyboard; });
}

}  // namespace platform
