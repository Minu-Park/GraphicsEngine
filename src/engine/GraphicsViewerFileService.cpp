#include "GraphicsViewerFileService.h"

#include "data/GraphicsCpuColorDecode.h"

#include "io/GraphicsInputFileLoader.h"
#include "io/GraphicsLoadFormatPlan.h"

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

GraphicsSceneFileLoadResult load(const QString& path, GraphicsFrameContext& context)
{
    const auto route = GraphicsLoadFormatPlan::routeForPath(path, Context::File);
    if (GraphicsLoadFormatPlan::isImageRoute(route))
        return wrapSingleSource(GraphicsInputFileLoader::loadFrame(path, context));
    auto scene = GraphicsSceneFileLoader::loadScene(path, context);

    // Explicit GFD Open is the only caller of this projection. Leave the
    // general GFD codec, live frame ingress and existing typed/derived views
    // untouched. A single original is an unambiguous presentation request.
    if (route != GraphicsLoadFormatPlan::Route::GraphicsFrame || !scene.succeeded()
        || scene.sources.size() != 1U || !scene.sources.front().root)
        return scene;
    const auto& root = *scene.sources.front().root;
    if (root.sourceComponents().size() != 1U || !root.images().empty()
        || !root.ranges().empty() || !root.pointClouds().empty() || !root.surfaces().empty())
        return scene;
    const auto& original = *root.firstSourceComponent();
    if (!GraphicsCpu::canDeriveRgbPlanarView(original.payload)) return scene;
    // There is exactly one resource. Use a stable presentation ID that
    // cannot collide with it, without changing its opaque original ID.
    const char* imageId = original.descriptor.id == "rgb-planar-view"
        ? "rgb-planar-image" : "rgb-planar-view";
    auto projected = GraphicsCpu::deriveRgbPlanarView(context, root, original.descriptor.id, imageId);
    if (!projected)
        return wrapSingleSource(GraphicsFrameFileLoadResult::frameFailure(projected.error(),
            QStringLiteral("The original RGB planar view could not be prepared."), scene.kind));
    scene.sources.front().root = std::make_shared<const GraphicsFrame>(std::move(projected).value());
    return scene;
}
}

const GraphicsViewerFileService* configuredGraphicsViewerFileService() noexcept
{
    static const GraphicsViewerFileService service{supportsInput, openPatterns, load,
        GraphicsSaveFormatPlan::prepare, GraphicsSaveFormatPlan::execute};
    return &service;
}
