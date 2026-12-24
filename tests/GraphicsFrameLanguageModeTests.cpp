// One program can hold files of several C++ language modes: an SDK is built as C++17 and its user as C++20. The linker
// keeps one copy of each inline function and object, so a function of one mode has to work with the objects of another.
//
// This file is compiled once for each mode, which gives runFrames17() and runFrames20().
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <GraphicsEngine/GraphicsFrame.h>

#include <cassert>
#include <string>
#include <utility>

namespace
{
const std::string kLongText(100, 'x');

GraphicsFrame makeFrame()
{
    GraphicsFrameBuilder builder;
    builder.metadata().sourceName = kLongText;
    builder.metadata().attributes.setText("example", kLongText);
    (void)builder.addImage("image", 4, 2, GraphicsImagePixelFormat::Mono8, kLongText);
    auto frame = builder.publish();
    assert(frame.hasValue());
    return std::move(frame).value();
}
} // namespace

void GRAPHICS_FRAME_LANGUAGE_MODE_FUNCTION()
{
    const GraphicsFrame none;
    assert(none.metadata().sourceName.empty());
    // A released frame gives its content back, which is emptied for the next one.
    for (int index = 0; index < 3; ++index)
    {
        const GraphicsFrame frame = makeFrame();
        assert(frame.metadata().sourceName == kLongText);
        assert(frame.images().size() == 1U);
    }
}
