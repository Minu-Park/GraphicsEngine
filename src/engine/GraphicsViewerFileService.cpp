#include "GraphicsViewerFileService.h"

#include "data/GraphicsRangeGeometry.h"
#include "engine/GraphicsFrameInternals.h"

#include "io/GraphicsInputFileLoader.h"
#include "io/GraphicsLoadFormatPlan.h"

#include <GraphicsEngine/frame/GraphicsAddedSamples.h>

#include <cstdint>
#include <limits>
#include <new>
#include <utility>

namespace
{
/** Wraps one decoded frame as a one-source scene with an empty descriptor ID. */
[[nodiscard]] GraphicsSceneFileLoadResult wrapSingleSource(GraphicsFrameFileLoadResult&& single)
{
    GraphicsSceneFileLoadResult scene;
    scene.kind = single.kind;
    scene.error = single.error;
    scene.frameError = single.frameError;
    scene.diagnostic = single.diagnostic;
    if (single.succeeded())
    {
        scene.sources.push_back({GraphicsSourceDescriptor{},
                                 std::make_shared<const GraphicsFrame>(std::move(single.frame))});
    }
    return scene;
}

using GraphicsLoadFormatPlan::Context;
using GraphicsLoadFormatPlan::Group;

bool supportsInput(const QString& path)
{
    return GraphicsLoadFormatPlan::supportsPath(path, Context::File);
}

GraphicsViewerFileService::OpenPatterns openPatterns()
{
    return {GraphicsLoadFormatPlan::patterns(Context::File),
            GraphicsLoadFormatPlan::patterns(Context::File, Group::Images),
            GraphicsLoadFormatPlan::patterns(Context::File, Group::Scene)};
}

/** Whether one image shows what the samples are: single numbers, a color or a compressed image. */
[[nodiscard]] bool isImage(const GraphicsSampleComponentLayout& source)
{
    if (graphics_frame_detail::isJpeg(source)) return true;
    const auto layout = graphicsChannelLayout(source);
    const auto has = [&](const GraphicsChannelRole role) { return layout.find(role).has_value(); };
    const auto count = layout.channels.size();
    using Role = GraphicsChannelRole;
    return layout.problem == nullptr && layout.height > 0U
        && (count == 1U || (has(Role::Red) && has(Role::Green) && has(Role::Blue) && (count == 3U || has(Role::Alpha)))
            || (count == 3U && has(Role::Luma) && has(Role::ChromaBlue) && has(Role::ChromaRed)));
}

/** Adds an image that refers to the samples of the only component of a file. */
[[nodiscard]] GraphicsResult<GraphicsFrame> showOriginal(
    GraphicsFrameContext& context, const GraphicsFrame& root, const GraphicsSampleComponentResource& original)
{
    try
    {
        GraphicsImage image;
        std::uint64_t width = 0U;
        std::uint64_t height = 0U;
        if (graphics_frame_detail::componentSize(original.payload.layout, width, height) != nullptr
            || width > (std::numeric_limits<int>::max)() || height > (std::numeric_limits<int>::max)()
            || graphics_frame_detail::referToAllChannels(original, image) != nullptr)
            return GraphicsFrameError::InvalidInput;
        image.width = static_cast<int>(width);
        image.height = static_cast<int>(height);
        GraphicsFrameAssembler builder(context);
        builder.revise(root);
        const char* const imageId = original.descriptor.id == "image" ? "original-image" : "image";
        builder.addImage(imageId, std::move(image), original.descriptor.displayName, original.descriptor.groupId);
        builder.content().images.back().descriptor.capture = original.descriptor.capture;
        return builder.publish();
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsFrameError::Allocation;
    }
}

GraphicsSceneFileLoadResult load(const QString& path, GraphicsFrameContext& context)
{
    const auto route = GraphicsLoadFormatPlan::routeForPath(path, Context::File);
    if (GraphicsLoadFormatPlan::isImageRoute(route))
        return wrapSingleSource(GraphicsInputFileLoader::loadFrame(path, context));
    auto scene = GraphicsSceneFileLoader::loadScene(path, context);

    // Explicit GFD Open is the only caller of this projection. Leave the
    // general GFD codec, live frame ingress and existing views untouched. A
    // single original is an unambiguous presentation request.
    if (route != GraphicsLoadFormatPlan::Route::GraphicsFrame || !scene.succeeded()
        || scene.sources.size() != 1U || !scene.sources.front().root)
        return scene;
    const auto& root = *scene.sources.front().root;
    if (root.sourceComponents().size() != 1U || !root.images().empty()
        || !root.ranges().empty() || !root.pointClouds().empty() || !root.surfaces().empty())
        return scene;
    const auto& original = *root.firstSourceComponent();
    if (GraphicsRangeGeometry::canDeriveCartesianAbcView(original))
    {
        const char* rangeId = original.descriptor.id == "cartesian-abc-view"
            ? "cartesian-abc-range" : "cartesian-abc-view";
        auto projected = GraphicsRangeGeometry::deriveCartesianAbcView(context,root,original.descriptor.id,rangeId);
        if (!projected)
            return wrapSingleSource(GraphicsFrameFileLoadResult::frameFailure(projected.error(),
                QStringLiteral("The original calibrated Cartesian range view could not be prepared."),scene.kind));
        scene.sources.front().root = std::make_shared<const GraphicsFrame>(std::move(projected).value());
        return scene;
    }
    if (!isImage(original.payload.layout)) return scene;
    auto shown = showOriginal(context, root, original);
    if (!shown)
        return wrapSingleSource(GraphicsFrameFileLoadResult::frameFailure(shown.error(),
            QStringLiteral("The original image could not be prepared."), scene.kind));
    scene.sources.front().root = std::make_shared<const GraphicsFrame>(std::move(shown).value());
    return scene;
}
}

const GraphicsViewerFileService* configuredGraphicsViewerFileService() noexcept
{
    static const GraphicsViewerFileService service{supportsInput, openPatterns, load,
        GraphicsSaveFormatPlan::prepare, GraphicsSaveFormatPlan::execute};
    return &service;
}
