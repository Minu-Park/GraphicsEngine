#include "GraphicsViewerFileService.h"

#include "data/GraphicsCpuColorDecode.h"
#include "data/GraphicsCpuUnpack.h"
#include "data/GraphicsRangeGeometry.h"
#include "engine/GraphicsFrameInternals.h"

#include "io/GraphicsInputFileLoader.h"
#include "io/GraphicsLoadFormatPlan.h"

#include <cstdint>
#include <new>
#include <optional>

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

// A missing result means the original does not already qualify for an exact
// raster image alias. Keep it original-only; never arrange different sample
// storage just to make a file displayable. The assembler still performs its
// normal structural, alias and publication-domain checks on any added view.
[[nodiscard]] std::optional<GraphicsResult<GraphicsFrame>> aliasOriginalRaster(
    GraphicsFrameContext& context, const GraphicsFrame& root, const GraphicsSampleComponentResource& original)
{
    const auto& source = original.payload;
    if (source.layout.parts.size() != 1U || source.partBytes.size() != 1U
        || source.layout.parts.front().kind != GraphicsSampleStorageKind::Raster)
        return std::nullopt;
    const auto shape = graphics_frame_detail::sourceViewShape(source.layout, 0U);
    const auto& bytes = source.partBytes.front();
    if (!shape || shape->kind != graphics_frame_detail::SourceViewKind::Image
        || !shape->matchesReadableBytes(bytes.size())
        || reinterpret_cast<std::uintptr_t>(bytes.data()) % shape->alignment != 0U)
        return std::nullopt;

    try
    {
        GraphicsFrameAssembler builder(context);
        builder.revise(root);
        // The same layout fields as the producer's addSourceImageView. No
        // sample reservation: resolveSourceAliases installs the original span.
        GraphicsImage image;
        image.width = shape->width;
        image.height = shape->height;
        image.stride = shape->stride;
        image.pixelFormat = shape->pixelFormat;
        image.packing = shape->packing;
        const char* imageId = original.descriptor.id == "source-raster-view"
            ? "source-raster-image" : "source-raster-view";
        builder.addImage(imageId, std::move(image), original.descriptor.displayName, original.descriptor.groupId);
        auto& descriptor = builder.content().images.back().descriptor;
        descriptor.capture = original.descriptor.capture;
        descriptor.sampleAliases.push_back({GraphicsAliasedSample::ImagePixels, original.descriptor.id, 0U});
        return builder.publish();
    }
    catch (const std::bad_alloc&)
    {
        return GraphicsResult<GraphicsFrame>(GraphicsFrameError::Allocation);
    }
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
    if (auto alias = aliasOriginalRaster(context, root, original))
    {
        if (!*alias)
            return wrapSingleSource(GraphicsFrameFileLoadResult::frameFailure(alias->error(),
                QStringLiteral("The original raster image view could not be prepared."), scene.kind));
        scene.sources.front().root = std::make_shared<const GraphicsFrame>(std::move(*alias).value());
        return scene;
    }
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
    struct Projection
    {
        bool (*qualifies)(const GraphicsSampleComponent&) noexcept;
        GraphicsResult<GraphicsFrame> (*derive)(GraphicsFrameContext&, const GraphicsFrame&,
            std::string_view, std::string_view);
        const char* viewId;
        const char* alternateId;
        const char* failure;
        bool (*acceptsContent)(GraphicsContentKind) noexcept = nullptr;
    };
    // Each candidate supplies the same exact row description used by its CPU
    // projection; do not guess eligibility from the source format code here.
    static constexpr Projection projections[]{
        {GraphicsCpu::canDeriveRgbPlanarView, GraphicsCpu::deriveRgbPlanarView,
            "rgb-planar-view", "rgb-planar-image", "The original RGB planar view could not be prepared."},
        {GraphicsCpu::canDeriveLowBitMonoView, GraphicsCpu::deriveLowBitMonoView,
            "mono-lowbit-view", "mono-lowbit-image", "The original low-bit Mono view could not be prepared."},
        {GraphicsCpu::canDeriveContinuousBinaryView, GraphicsCpu::deriveContinuousBinaryView,
            "mono-binary-view", "mono-binary-image", "The original continuous Mono1p Binary view could not be prepared."},
        {GraphicsCpu::canDeriveConfidence1pView, GraphicsCpu::deriveConfidence1pView,
            "confidence-binary-view", "confidence-binary-image", "The original packed Confidence1p view could not be prepared."},
        {GraphicsCpu::canDeriveConfidence1View, GraphicsCpu::deriveConfidence1View,
            "confidence-bit-view", "confidence-bit-image", "The original unpacked Confidence1 view could not be prepared."},
        {GraphicsCpu::canDeriveContinuousHighBitMonoView, GraphicsCpu::deriveContinuousHighBitMonoView,
            "mono-highbit-view", "mono-highbit-image", "The original continuous high-bit Mono view could not be prepared."},
        {GraphicsCpu::canDeriveContinuousBayerView, GraphicsCpu::deriveContinuousBayerView,
            "bayer-continuous-view", "bayer-continuous-image", "The original continuous Bayer view could not be prepared."},
        {GraphicsCpu::canDeriveConfidenceView, GraphicsCpu::deriveConfidenceView,
            "confidence-view", "confidence-image", "The original Confidence diagnostic view could not be prepared."},
        {GraphicsCpu::canDeriveConfidence32fView, GraphicsCpu::deriveConfidence32fView,
            "confidence32f-view", "confidence32f-image", "The original Confidence32f view could not be prepared.",
            GraphicsCpu::hasConfidence32fContent},
        {GraphicsCpu::canDeriveC16DiagnosticView, GraphicsCpu::deriveC16DiagnosticView,
            "coordinate-code-view", "coordinate-code-image", "The original C16 diagnostic view could not be prepared.",
            GraphicsCpu::hasC16DiagnosticContent},
        {GraphicsCpu::canDeriveShortCoordinateCodeView, GraphicsCpu::deriveShortCoordinateCodeView,
            "short-coordinate-code-view", "short-coordinate-code-image", "The original coordinate code view could not be prepared.",
            GraphicsCpu::hasC16DiagnosticContent},
        {GraphicsCpu::canDeriveC32fDiagnosticView, GraphicsCpu::deriveC32fDiagnosticView,
            "c32f-coordinate-code-view", "c32f-coordinate-code-image", "The original C32f diagnostic view could not be prepared.",
            GraphicsCpu::hasC16DiagnosticContent},
        {GraphicsCpu::canDeriveSignedMonoView, GraphicsCpu::deriveSignedMonoView,
            "mono-signed-view", "mono-signed-image", "The original signed Mono view could not be prepared."},
        {GraphicsCpu::canDeriveYcbcr420View, GraphicsCpu::deriveYcbcr420View,
            "ycbcr420-view", "ycbcr420-image", "The original YCbCr420 view could not be prepared."},
        {GraphicsCpu::canDeriveYcbcr422SemiplanarView, GraphicsCpu::deriveYcbcr422SemiplanarView,
            "ycbcr422-semiplanar-view", "ycbcr422-semiplanar-image", "The original YCbCr422 semiplanar view could not be prepared."},
        {GraphicsCpu::canDeriveBgrAlignedView, GraphicsCpu::deriveBgrAlignedView,
            "bgr-aligned-view", "bgr-aligned-image", "The original BGR aligned view could not be prepared."},
        {GraphicsCpu::canDeriveYcbcr411View, GraphicsCpu::deriveYcbcr411View,
            "ycbcr411-view", "ycbcr411-image", "The original YCbCr411 view could not be prepared."},
        {GraphicsCpu::canDeriveRgb10p32View, GraphicsCpu::deriveRgb10p32View,
            "rgb10p32-view", "rgb10p32-image", "The original RGB10p32 view could not be prepared."},
        {GraphicsCpu::canDeriveYcbcrRgbPresentation, GraphicsCpu::deriveYcbcrRgbPresentation,
            "ycbcr-rgb-view", "ycbcr-rgb-image", "The original YCbCr RGB presentation could not be prepared."},
    };
    const Projection* projection = nullptr;
    for (const auto& candidate : projections)
        if ((!candidate.acceptsContent || candidate.acceptsContent(original.descriptor.capture.content))
            && candidate.qualifies(original.payload))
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
