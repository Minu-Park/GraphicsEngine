#pragma once

#include <GraphicsEngine/GraphicsFrame.h>
#include <cstdint>

// Independent expected identities and typed meanings for normal high-depth
// color, from the published PFNC value list and PFNC 2.5 component order,
// word or contiguous LSB layout. These do not consult the production alias table.
namespace GraphicsStandardHighDepthColorFixture
{
using Format = GraphicsPixelFormat;
struct Case
{
    std::uint32_t code;
    Format format;
    int bits, channels;
    bool bgr;
    bool bitPacked = false;
};
inline constexpr Case cases[] = {
    {0x0230005EU, Format::RGB14, 14, 3, false},
    {0x0230004AU, Format::BGR14, 14, 3, true},
    {0x0240005FU, Format::RGBa10, 10, 4, false},
    {0x0240004CU, Format::BGRa10, 10, 4, true},
    {0x02400061U, Format::RGBa12, 12, 4, false},
    {0x0240004EU, Format::BGRa12, 12, 4, true},
    {0x02400063U, Format::RGBa14, 14, 4, false},
    {0x02400050U, Format::BGRa14, 14, 4, true},
    {0x02400064U, Format::RGBa16, 16, 4, false},
    {0x02400051U, Format::BGRa16, 16, 4, true},
    // PFNC 2.5 §§6.3.1, 6.6, 6.7 and 7.3: component stream, with
    // no per-pixel gap; these fixtures explicitly declare line padding.
    {0x021E005CU, Format::RGB10p, 10, 3, false, true},
    {0x021E0048U, Format::BGR10p, 10, 3, true, true},
    {0x0224005DU, Format::RGB12p, 12, 3, false, true},
    {0x02240049U, Format::BGR12p, 12, 3, true, true},
    {0x02280060U, Format::RGBa10p, 10, 4, false, true},
    {0x0228004DU, Format::BGRa10p, 10, 4, true, true},
    {0x02300062U, Format::RGBa12p, 12, 4, false, true},
    {0x0230004FU, Format::BGRa12p, 12, 4, true, true},
};
}
