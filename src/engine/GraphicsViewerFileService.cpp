#include "GraphicsViewerFileService.h"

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
    return GraphicsLoadFormatPlan::isImageRoute(GraphicsLoadFormatPlan::routeForPath(path, Context::File))
        ? wrapSingleSource(GraphicsInputFileLoader::loadFrame(path, context))
        : GraphicsSceneFileLoader::loadScene(path, context);
}
}

const GraphicsViewerFileService* configuredGraphicsViewerFileService() noexcept
{
    static const GraphicsViewerFileService service{supportsInput, openPatterns, load,
        GraphicsSaveFormatPlan::prepare, GraphicsSaveFormatPlan::execute};
    return &service;
}
