#ifdef NDEBUG
#undef NDEBUG
#endif

#include "PortableRender.h"
#include <engine/GraphicsImageWriter.h>

#include <cassert>
#include <cstdint>
#include <optional>
#include <utility>

int main()
{
    std::optional<GraphicsRenderSource> retained;
    const std::uint8_t* backing = nullptr;
    {
        const std::uint8_t rows[]{3, 9, 253, 33, 99, 254};
        GraphicsImageWriterSource spec;
        spec.data = rows;
        spec.size = sizeof(rows);
        spec.width = spec.height = 2;
        spec.stride = 3;
        spec.pixelFormat = GraphicsImagePixelFormat::Mono8;
        GraphicsFrameBuilder builder;
        auto image = writeGraphicsImage(builder, spec);
        assert(image.isValid());
        backing = image.data();
        builder.addImage("padded", std::move(image));
        auto frame = std::move(builder).publish();
        assert(frame && !GraphicsRenderSource::make("external", {0, 7}, frame.value()));
        retained = GraphicsRenderSource::make("external", {2, 7}, std::move(frame).value());
    }
    assert(retained && retained->sourceId() == "external");
    assert((retained->revision() == GraphicsRenderRevision{2, 7}));
    const auto view = retained->images();
    assert(view.size() == 1 && view.front().descriptor.id == "padded");
    assert(view.front().payload.data() == backing && view.front().payload.stride == 3);
    const auto raster = ge::workbench::portable::renderImage(*retained, "padded");
    assert(raster && raster.value().width == 2 && raster.value().height == 2);
    assert(raster.value().rgb.size() == 12);
    assert(raster.value().rgb[0] == 3 && raster.value().rgb[3] == 9
        && raster.value().rgb[6] == 33 && raster.value().rgb[9] == 99);
}
