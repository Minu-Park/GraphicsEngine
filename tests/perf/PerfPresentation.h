#pragma once

/**
 * @file PerfPresentation.h
 * @brief Event-driven observation helpers shared by the GraphicsEngine perf tools.
 *
 * The viewer exposes no wait-for-paint call. A perf tool submits through the single
 * `setFrame()` ingress and observes the exact committed resource instead.
 */

#include "engine/GraphicsViewer.h"

#include <functional>
#include <utility>

namespace perf
{
/** Completes once the active committed resource is painted or rendered, or at once when none exists. GUI thread. */
inline void whenActivePresented(GraphicsViewer& engine, std::function<void()> completion)
{
    const auto snapshot = engine.activeSourceSnapshot();
    const auto key = engine.activeFrameResource();
    if (!snapshot || !key)
    {
        completion();
        return;
    }
    const auto target = engine.presentationTarget(snapshot->revision, *key);
    if (!target
        || !engine.observePresentation(snapshot->revision, *target,
                                       [completion](GraphicsRenderResult) { completion(); }))
    {
        completion();
    }
}
}
