#include <GraphicsEngine/GraphicsFrame.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

GraphicsResult<GraphicsFrame> produceFrame();
bool canDescribeStandardSampleLayout();
bool canPublishStandardSourceView();

#define EXPECT(condition) \
    do { \
        if (!(condition)) { \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #condition); \
            return EXIT_FAILURE; \
        } \
    } while (false)

int main()
{
    EXPECT(canDescribeStandardSampleLayout());
    EXPECT(canPublishStandardSourceView());
    const auto result = produceFrame();
    EXPECT(result);
    const GraphicsFrame& frame = result.value();
    EXPECT(frame.images().size() == 1 && frame.ranges().size() == 1);
    EXPECT(frame.pointClouds().size() == 1 && frame.surfaces().size() == 1);

    const GraphicsImage& image = frame.images()[0].payload;
    EXPECT(image.width == 2 && image.height == 2 && image.stride == 2);
    EXPECT(image.data()[0] == 1 && image.data()[1] == 2 && image.data()[2] == 3 && image.data()[3] == 4);

    const auto& range = frame.ranges()[0];
    EXPECT(range.descriptor.id == "range" && range.payload.isValid());
    EXPECT(range.payload.zScale == 0.5 && range.payload.zValues[5] == 4.0F && range.payload.validMask[5] == 1);
    EXPECT(!range.descriptor.capture.attributes.empty());

    EXPECT(frame.pointClouds()[0].payload.xyz[5] == 7.0F && frame.pointClouds()[0].payload.rgb[5] == 8);
    EXPECT(frame.surfaces()[0].payload.triangles[2] == 2U);

    const float depth[]{1.0F, 2.0F};
    const auto single = GraphicsFrame::fromRange(depth, 2, 1);
    EXPECT(single && single.value().ranges()[0].payload.zValues[1] == 2.0F);
    EXPECT(!GraphicsFrame::fromRange(nullptr, 2, 1));

    GraphicsFrameBuilder builder;
    auto* const reserved = builder.reserve(sizeof(depth));
    EXPECT(reserved);
    std::memcpy(reserved, depth, sizeof(depth));
    const auto fromSource = builder.addRange("source", {2, 1, reserved});
    EXPECT(fromSource.z() == nullptr);
    const auto retained = builder.publish();
    EXPECT(retained && retained.value().firstRange()->payload.zValues[1] == 2.0F);
    EXPECT(static_cast<const void*>(retained.value().firstRange()->payload.zValues.data()) == reserved);
    return EXIT_SUCCESS;
}
