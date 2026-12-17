#pragma once

// Bookkeeping for overlay passes, kept free of bgfx so it is unit-testable headless.
// BgfxRenderer owns one of these and supplies a `configureView` callback that does the
// bgfx-specific setViewRect/setViewMode calls.

#include "renderer/Overlay.h"

#include <algorithm>
#include <cstddef>
#include <vector>

class OverlayRegistry {
public:
    /// bgfx supports 256 views; leave the scene views and one spare.
    static constexpr size_t kMaxPasses = 256 - kFirstOverlayViewId - 1;

    /// Registers a pass; returns 0 (invalid) if the table is full or `submit` is empty.
    OverlayHandle add(OverlayPass pass) {
        if (!pass.submit || entries_.size() >= kMaxPasses) return 0;
        const OverlayHandle h = nextHandle_++;
        entries_.push_back({h, nextSeq_++, std::move(pass)});
        return h;
    }

    /// Removes a pass; unknown handles are ignored so double-removal is harmless.
    void remove(OverlayHandle h) {
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                      [h](const Entry& e) { return e.handle == h; }),
                       entries_.end());
    }

    size_t size() const { return entries_.size(); }

    /// Runs every pass in (order, registration) sequence. Pass i is given view id
    /// kFirstOverlayViewId + i; `configureView(viewId)` runs first so the renderer
    /// can set the view rect / mode before the pass submits. Entries are copied
    /// into the sorted order up front so a pass may safely add/remove passes
    /// (e.g. a UI closing itself) without invalidating the iteration.
    template <typename ConfigureFn>
    void runAll(int width, int height, ConfigureFn&& configureView) {
        std::vector<Entry> sorted = entries_;
        std::stable_sort(sorted.begin(), sorted.end(), [](const Entry& a, const Entry& b) {
            if (a.pass.order != b.pass.order) return a.pass.order < b.pass.order;
            return a.seq < b.seq;
        });
        uint16_t view = kFirstOverlayViewId;
        for (const Entry& e : sorted) {
            configureView(view);
            e.pass.submit(view, width, height);
            ++view;
        }
    }

private:
    struct Entry {
        OverlayHandle handle;
        uint64_t      seq;   // registration order, the tie-breaker for equal `order`
        OverlayPass   pass;
    };
    std::vector<Entry> entries_;
    OverlayHandle      nextHandle_ = 1;
    uint64_t           nextSeq_    = 0;
};
