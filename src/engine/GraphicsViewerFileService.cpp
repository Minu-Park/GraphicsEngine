#include "GraphicsViewerFileService.h"

#include "data/GraphicsCpuColorDecode.h"
#include "data/GraphicsCpuUnpack.h"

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
    struct Projection
    {
        bool (*qualifies)(const GraphicsSampleComponent&) noexcept;
        GraphicsResult<GraphicsFrame> (*derive)(GraphicsFrameContext&, const GraphicsFrame&,
            std::string_view, std::string_view);
        const char* viewId;
        const char* alternateId;
        const char* failure;
    };
    // Each candidate supplies the same exact row description used by its CPU
    // projection; do not guess eligibility from the source format code here.
    static constexpr Projection projections[]{
        {GraphicsCpu::canDeriveRgbPlanarView, GraphicsCpu::deriveRgbPlanarView,
            "rgb-planar-view", "rgb-planar-image", "The original RGB planar view could not be prepared."},
        {GraphicsCpu::canDeriveLowBitMonoView, GraphicsCpu::deriveLowBitMonoView,
            "mono-lowbit-view", "mono-lowbit-image", "The original low-bit Mono view could not be prepared."},
        {GraphicsCpu::canDeriveSignedMonoView, GraphicsCpu::deriveSignedMonoView,
            "mono-signed-view", "mono-signed-image", "The original signed Mono view could not be prepared."},
        {GraphicsCpu::canDeriveBgrAlignedView, GraphicsCpu::deriveBgrAlignedView,
            "bgr-aligned-view", "bgr-aligned-image", "The original BGR aligned view could not be prepared."},
    };
    const Projection* projection = nullptr;
    for (const auto& candidate : projections)
        if (candidate.qualifies(original.payload))
        {
            projection = &candidate;
            break;
        }
    if (!projection) return scene;
    // There is exactly one resource. Use a stable presentation ID that
    // cannot collide with it, without changing its opaque original ID.
    const char* imageId = original.descriptor.id == projection->viewId
        ? projection->alternateId : projection->viewId;
    auto projected = projection->derive(context, root, original.descriptor.id, imageId);
    if (!projected)
        return wrapSingleSource(GraphicsFrameFileLoadResult::frameFailure(projected.error(),
            QString::fromLatin1(projection->failure), scene.kind));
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
