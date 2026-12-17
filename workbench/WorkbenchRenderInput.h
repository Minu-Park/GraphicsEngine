#pragma once

#include "data/GraphicsRenderSource.h"
#include "engine/GraphicsViewer.h"

#include <functional>
#include <optional>
#include <utility>

namespace ge::workbench {

// Workbench's Qt boundary. The host supplies an already-admitted immutable
// frame; the Viewer still owns binding, revision conflicts and settlement.
[[nodiscard]] inline GraphicsSubmitResult submitFixtureRenderInput(
    GraphicsViewer& viewer, const GraphicsRenderSource& input,
    GraphicsPresentationRouteToken route, std::optional<GraphicsSourceRevision> expected,
    std::function<void(const GraphicsFrameEvent&)> onOutcome)
{
    const auto refuse = [](GraphicsSubmitStatus status) {
        GraphicsSubmitResult result;
        result.status = status;
        return result;
    };
    // This host stamps fixtures with its route generation and their authored
    // frame index. Neither stamp is a Viewer binding or committed revision.
    const auto revision = input.revision();
    if (revision.generation != route.generation)
        return refuse(GraphicsSubmitStatus::StaleRoute);
    if (revision.sequence != input.frame().metadata().frameIndex)
        return refuse(GraphicsSubmitStatus::InvalidPayload);

    const auto binding = viewer.sourceBinding(input.sourceId());
    if (!binding)
        return refuse(GraphicsSubmitStatus::UnregisteredSource);

    GraphicsSubmitOptions options;
    options.source = binding;
    options.expectedRevision = std::move(expected);
    options.routeToken = std::move(route);
    options.onOutcome = std::move(onOutcome);
    return viewer.setFrame(input.frame(), std::move(options));
}

} // namespace ge::workbench
