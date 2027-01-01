#pragma once

/**
 * @file GraphicsStandardChannels.h
 * @brief The channels of the standard PFNC and GigE Vision formats.
 *
 * The table follows PFNC 2.5: component order and shared chroma from section 3, packing from section 6, planes from
 * section 7. A format without an entry keeps its bytes, and its layout reports a reason.
 */

#include "GraphicsFormatRegistry.h"
#include "GraphicsSampleChannels.h"
#include "GraphicsSourceFormat.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <utility>

namespace graphics_channel_table
{
using Type = GraphicsSampleType;

enum class Packing : std::uint8_t
{
    /** Each sample begins in a new byte and needs no other one. */
    Bytes,
    /** Each sample is a word of `step` bits. The format does not say how its bytes are ordered. */
    Words,
    /** Samples follow each other without padding, least significant bit first. */
    Bits,
    /** GigE Vision: two samples in three bytes. The low bits of both are in the middle byte. */
    GigePairs
};

/** Arrangement of one format. A group is the smallest piece that repeats along a row. */
struct Format
{
    std::uint32_t code;
    /**
     * The samples of one group in storage order, `|` between planes. M mono, F behind a mosaic filter, R G B color,
     * T alpha, Y U V luma and chroma, 1 2 3 coordinate A B C, C confidence, ? generic data, x unused.
     */
    std::string_view samples;
    Type type;
    std::uint8_t bits;
    /** Distance between two samples. 0 only for the 5-6-5 formats, whose green has one more bit. */
    std::uint8_t step;
    /** Pixel columns of one group. */
    std::uint8_t columns;
    /** Pixel rows that share one chroma sample. */
    std::uint8_t chromaRows;
    /** Unused bits at the end of a group. */
    std::uint8_t padding;
    Packing packing;
    /** Colors of the filter, row by row; the pattern is square. W is white. */
    std::string_view mosaic;
};

// Earlier versions published every frame with a format that is added here, so a new entry must not make a reader refuse one.
inline constexpr Format kGigeVision[] = {
    {0x010C0004U, "M", Type::Unsigned, 10, 12, 1, 1, 0, Packing::GigePairs, ""}, // Mono10Packed
    {0x010C0006U, "M", Type::Unsigned, 12, 12, 1, 1, 0, Packing::GigePairs, ""}, // Mono12Packed
    {0x010C0026U, "F", Type::Unsigned, 10, 12, 1, 1, 0, Packing::GigePairs, "GRBG"}, // BayerGR10Packed
    {0x010C0027U, "F", Type::Unsigned, 10, 12, 1, 1, 0, Packing::GigePairs, "RGGB"}, // BayerRG10Packed
    {0x010C0028U, "F", Type::Unsigned, 10, 12, 1, 1, 0, Packing::GigePairs, "GBRG"}, // BayerGB10Packed
    {0x010C0029U, "F", Type::Unsigned, 10, 12, 1, 1, 0, Packing::GigePairs, "BGGR"}, // BayerBG10Packed
    {0x010C002AU, "F", Type::Unsigned, 12, 12, 1, 1, 0, Packing::GigePairs, "GRBG"}, // BayerGR12Packed
    {0x010C002BU, "F", Type::Unsigned, 12, 12, 1, 1, 0, Packing::GigePairs, "RGGB"}, // BayerRG12Packed
    {0x010C002CU, "F", Type::Unsigned, 12, 12, 1, 1, 0, Packing::GigePairs, "GBRG"}, // BayerGB12Packed
    {0x010C002DU, "F", Type::Unsigned, 12, 12, 1, 1, 0, Packing::GigePairs, "BGGR"}, // BayerBG12Packed
};

inline constexpr Format kPfnc[] = {
    {0x01010037U, "M", Type::Unsigned, 1, 1, 1, 1, 0, Packing::Bits, ""}, // Mono1p
    {0x010100C5U, "C", Type::Unsigned, 1, 1, 1, 1, 0, Packing::Bits, ""}, // Confidence1p
    {0x01020038U, "M", Type::Unsigned, 2, 2, 1, 1, 0, Packing::Bits, ""}, // Mono2p
    {0x01040039U, "M", Type::Unsigned, 4, 4, 1, 1, 0, Packing::Bits, ""}, // Mono4p
    {0x0104010DU, "F", Type::Unsigned, 4, 4, 1, 1, 0, Packing::Bits, "GRBG"}, // BayerGR4p
    {0x0104010EU, "F", Type::Unsigned, 4, 4, 1, 1, 0, Packing::Bits, "RGGB"}, // BayerRG4p
    {0x0104010FU, "F", Type::Unsigned, 4, 4, 1, 1, 0, Packing::Bits, "GBRG"}, // BayerGB4p
    {0x01040110U, "F", Type::Unsigned, 4, 4, 1, 1, 0, Packing::Bits, "BGGR"}, // BayerBG4p
    {0x01080001U, "M", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // Mono8
    {0x01080002U, "M", Type::Signed, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // Mono8s
    {0x01080008U, "F", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, "GRBG"}, // BayerGR8
    {0x01080009U, "F", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, "RGGB"}, // BayerRG8
    {0x0108000AU, "F", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, "GBRG"}, // BayerGB8
    {0x0108000BU, "F", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, "BGGR"}, // BayerBG8
    {0x01080067U, "F", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, "WBWGBWGWWGWRGWRW"}, // SCF1WBWG8
    {0x0108006EU, "F", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, "WGWBGWBWWRWGRWGW"}, // SCF1WGWB8
    {0x01080075U, "F", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, "WGWRGWRWWBWGBWGW"}, // SCF1WGWR8
    {0x0108007CU, "F", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, "WRWGRWGWWGWBGWBW"}, // SCF1WRWG8
    {0x010800AFU, "1", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // Coord3D_A8
    {0x010800B0U, "2", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // Coord3D_B8
    {0x010800B1U, "3", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // Coord3D_C8
    {0x010800C4U, "C", Type::Unsigned, 1, 8, 1, 1, 0, Packing::Bytes, ""}, // Confidence1
    {0x010800C6U, "C", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // Confidence8
    {0x010800C9U, "R", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // R8
    {0x010800CDU, "G", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // G8
    {0x010800D1U, "B", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // B8
    {0x01080116U, "?", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // Data8
    {0x01080117U, "?", Type::Signed, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // Data8s
    {0x010A0046U, "M", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // Mono10p
    {0x010A0052U, "F", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, "BGGR"}, // BayerBG10p
    {0x010A0054U, "F", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, "GBRG"}, // BayerGB10p
    {0x010A0056U, "F", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, "GRBG"}, // BayerGR10p
    {0x010A0058U, "F", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, "RGGB"}, // BayerRG10p
    {0x010A0069U, "F", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, "WBWGBWGWWGWRGWRW"}, // SCF1WBWG10p
    {0x010A0070U, "F", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, "WGWBGWBWWRWGRWGW"}, // SCF1WGWB10p
    {0x010A0077U, "F", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, "WGWRGWRWWBWGBWGW"}, // SCF1WGWR10p
    {0x010A007EU, "F", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, "WRWGRWGWWGWBGWBW"}, // SCF1WRWG10p
    {0x010A00D5U, "1", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // Coord3D_A10p
    {0x010A00D6U, "2", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // Coord3D_B10p
    {0x010A00D7U, "3", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // Coord3D_C10p
    {0x010C0047U, "M", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // Mono12p
    {0x010C0053U, "F", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, "BGGR"}, // BayerBG12p
    {0x010C0055U, "F", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, "GBRG"}, // BayerGB12p
    {0x010C0057U, "F", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, "GRBG"}, // BayerGR12p
    {0x010C0059U, "F", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, "RGGB"}, // BayerRG12p
    {0x010C006BU, "F", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, "WBWGBWGWWGWRGWRW"}, // SCF1WBWG12p
    {0x010C0072U, "F", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, "WGWBGWBWWRWGRWGW"}, // SCF1WGWB12p
    {0x010C0079U, "F", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, "WGWRGWRWWBWGBWGW"}, // SCF1WGWR12p
    {0x010C0080U, "F", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, "WRWGRWGWWGWBGWBW"}, // SCF1WRWG12p
    {0x010C00D8U, "1", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // Coord3D_A12p
    {0x010C00D9U, "2", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // Coord3D_B12p
    {0x010C00DAU, "3", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // Coord3D_C12p
    {0x010E0104U, "M", Type::Unsigned, 14, 14, 1, 1, 0, Packing::Bits, ""}, // Mono14p
    {0x010E0105U, "F", Type::Unsigned, 14, 14, 1, 1, 0, Packing::Bits, "GRBG"}, // BayerGR14p
    {0x010E0106U, "F", Type::Unsigned, 14, 14, 1, 1, 0, Packing::Bits, "RGGB"}, // BayerRG14p
    {0x010E0107U, "F", Type::Unsigned, 14, 14, 1, 1, 0, Packing::Bits, "GBRG"}, // BayerGB14p
    {0x010E0108U, "F", Type::Unsigned, 14, 14, 1, 1, 0, Packing::Bits, "BGGR"}, // BayerBG14p
    {0x01100003U, "M", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, ""}, // Mono10
    {0x01100005U, "M", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, ""}, // Mono12
    {0x01100007U, "M", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // Mono16
    {0x0110000CU, "F", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, "GRBG"}, // BayerGR10
    {0x0110000DU, "F", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, "RGGB"}, // BayerRG10
    {0x0110000EU, "F", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, "GBRG"}, // BayerGB10
    {0x0110000FU, "F", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, "BGGR"}, // BayerBG10
    {0x01100010U, "F", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, "GRBG"}, // BayerGR12
    {0x01100011U, "F", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, "RGGB"}, // BayerRG12
    {0x01100012U, "F", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, "GBRG"}, // BayerGB12
    {0x01100013U, "F", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, "BGGR"}, // BayerBG12
    {0x01100025U, "M", Type::Unsigned, 14, 16, 1, 1, 0, Packing::Words, ""}, // Mono14
    {0x0110002EU, "F", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, "GRBG"}, // BayerGR16
    {0x0110002FU, "F", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, "RGGB"}, // BayerRG16
    {0x01100030U, "F", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, "GBRG"}, // BayerGB16
    {0x01100031U, "F", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, "BGGR"}, // BayerBG16
    {0x01100068U, "F", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, "WBWGBWGWWGWRGWRW"}, // SCF1WBWG10
    {0x0110006AU, "F", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, "WBWGBWGWWGWRGWRW"}, // SCF1WBWG12
    {0x0110006CU, "F", Type::Unsigned, 14, 16, 1, 1, 0, Packing::Words, "WBWGBWGWWGWRGWRW"}, // SCF1WBWG14
    {0x0110006DU, "F", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, "WBWGBWGWWGWRGWRW"}, // SCF1WBWG16
    {0x0110006FU, "F", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, "WGWBGWBWWRWGRWGW"}, // SCF1WGWB10
    {0x01100071U, "F", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, "WGWBGWBWWRWGRWGW"}, // SCF1WGWB12
    {0x01100073U, "F", Type::Unsigned, 14, 16, 1, 1, 0, Packing::Words, "WGWBGWBWWRWGRWGW"}, // SCF1WGWB14
    {0x01100074U, "F", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, "WGWBGWBWWRWGRWGW"}, // SCF1WGWB16
    {0x01100076U, "F", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, "WGWRGWRWWBWGBWGW"}, // SCF1WGWR10
    {0x01100078U, "F", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, "WGWRGWRWWBWGBWGW"}, // SCF1WGWR12
    {0x0110007AU, "F", Type::Unsigned, 14, 16, 1, 1, 0, Packing::Words, "WGWRGWRWWBWGBWGW"}, // SCF1WGWR14
    {0x0110007BU, "F", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, "WGWRGWRWWBWGBWGW"}, // SCF1WGWR16
    {0x0110007DU, "F", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, "WRWGRWGWWGWBGWBW"}, // SCF1WRWG10
    {0x0110007FU, "F", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, "WRWGRWGWWGWBGWBW"}, // SCF1WRWG12
    {0x01100081U, "F", Type::Unsigned, 14, 16, 1, 1, 0, Packing::Words, "WRWGRWGWWGWBGWBW"}, // SCF1WRWG14
    {0x01100082U, "F", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, "WRWGRWGWWGWBGWBW"}, // SCF1WRWG16
    {0x011000B6U, "1", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // Coord3D_A16
    {0x011000B7U, "2", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // Coord3D_B16
    {0x011000B8U, "3", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // Coord3D_C16
    {0x011000C7U, "C", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // Confidence16
    {0x011000CCU, "R", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // R16
    {0x011000D0U, "G", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // G16
    {0x011000D4U, "B", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // B16
    {0x01100109U, "F", Type::Unsigned, 14, 16, 1, 1, 0, Packing::Words, "GRBG"}, // BayerGR14
    {0x0110010AU, "F", Type::Unsigned, 14, 16, 1, 1, 0, Packing::Words, "RGGB"}, // BayerRG14
    {0x0110010BU, "F", Type::Unsigned, 14, 16, 1, 1, 0, Packing::Words, "GBRG"}, // BayerGB14
    {0x0110010CU, "F", Type::Unsigned, 14, 16, 1, 1, 0, Packing::Words, "BGGR"}, // BayerBG14
    {0x01100118U, "?", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // Data16
    {0x01100119U, "?", Type::Signed, 16, 16, 1, 1, 0, Packing::Words, ""}, // Data16s
    {0x01100120U, "R", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, ""}, // R10
    {0x01100121U, "R", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, ""}, // R12
    {0x01100122U, "G", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, ""}, // G10
    {0x01100123U, "G", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, ""}, // G12
    {0x01100124U, "B", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, ""}, // B10
    {0x01100125U, "B", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, ""}, // B12
    {0x012000BDU, "1", Type::Float, 32, 32, 1, 1, 0, Packing::Words, ""}, // Coord3D_A32f
    {0x012000BEU, "2", Type::Float, 32, 32, 1, 1, 0, Packing::Words, ""}, // Coord3D_B32f
    {0x012000BFU, "3", Type::Float, 32, 32, 1, 1, 0, Packing::Words, ""}, // Coord3D_C32f
    {0x012000C8U, "C", Type::Float, 32, 32, 1, 1, 0, Packing::Words, ""}, // Confidence32f
    {0x01200111U, "M", Type::Unsigned, 32, 32, 1, 1, 0, Packing::Words, ""}, // Mono32
    {0x0120011AU, "?", Type::Unsigned, 32, 32, 1, 1, 0, Packing::Words, ""}, // Data32
    {0x0120011BU, "?", Type::Signed, 32, 32, 1, 1, 0, Packing::Words, ""}, // Data32s
    {0x0120011CU, "?", Type::Float, 32, 32, 1, 1, 0, Packing::Words, ""}, // Data32f
    {0x0120012FU, "M", Type::Float, 32, 32, 1, 1, 0, Packing::Words, ""}, // Mono32f
    {0x0140011DU, "?", Type::Unsigned, 64, 64, 1, 1, 0, Packing::Words, ""}, // Data64
    {0x0140011EU, "?", Type::Signed, 64, 64, 1, 1, 0, Packing::Words, ""}, // Data64s
    {0x0140011FU, "?", Type::Float, 64, 64, 1, 1, 0, Packing::Words, ""}, // Data64f
    {0x01400126U, "1", Type::Float, 64, 64, 1, 1, 0, Packing::Words, ""}, // Coord3D_A64f
    {0x01400127U, "2", Type::Float, 64, 64, 1, 1, 0, Packing::Words, ""}, // Coord3D_B64f
    {0x01400128U, "3", Type::Float, 64, 64, 1, 1, 0, Packing::Words, ""}, // Coord3D_C64f
    {0x020C001EU, "UYYVYY", Type::Unsigned, 8, 8, 4, 1, 0, Packing::Bytes, ""}, // YUV411_8_UYYVYY
    {0x020C003CU, "UYYVYY", Type::Unsigned, 8, 8, 4, 1, 0, Packing::Bytes, ""}, // YCbCr411_8_CbYYCrYY
    {0x020C003FU, "UYYVYY", Type::Unsigned, 8, 8, 4, 1, 0, Packing::Bytes, ""}, // YCbCr601_411_8_CbYYCrYY
    {0x020C0042U, "UYYVYY", Type::Unsigned, 8, 8, 4, 1, 0, Packing::Bytes, ""}, // YCbCr709_411_8_CbYYCrYY
    {0x020C005AU, "YYUYYV", Type::Unsigned, 8, 8, 4, 1, 0, Packing::Bytes, ""}, // YCbCr411_8
    {0x020C00F9U, "UYYVYY", Type::Unsigned, 8, 8, 4, 1, 0, Packing::Bytes, ""}, // YCbCr2020_411_8_CbYYCrYY
    {0x020C0112U, "YY|UV", Type::Unsigned, 8, 8, 2, 2, 0, Packing::Bytes, ""}, // YCbCr420_8_YY_CbCr_Semiplanar
    {0x020C0114U, "YY|VU", Type::Unsigned, 8, 8, 2, 2, 0, Packing::Bytes, ""}, // YCbCr420_8_YY_CrCb_Semiplanar
    {0x0210001FU, "UYVY", Type::Unsigned, 8, 8, 2, 1, 0, Packing::Bytes, ""}, // YUV422_8_UYVY
    {0x02100032U, "YUYV", Type::Unsigned, 8, 8, 2, 1, 0, Packing::Bytes, ""}, // YUV422_8
    {0x02100035U, "RGB", Type::Unsigned, 5, 0, 1, 1, 0, Packing::Bits, ""}, // RGB565p
    {0x02100036U, "BGR", Type::Unsigned, 5, 0, 1, 1, 0, Packing::Bits, ""}, // BGR565p
    {0x0210003BU, "YUYV", Type::Unsigned, 8, 8, 2, 1, 0, Packing::Bytes, ""}, // YCbCr422_8
    {0x0210003EU, "YUYV", Type::Unsigned, 8, 8, 2, 1, 0, Packing::Bytes, ""}, // YCbCr601_422_8
    {0x02100041U, "YUYV", Type::Unsigned, 8, 8, 2, 1, 0, Packing::Bytes, ""}, // YCbCr709_422_8
    {0x02100043U, "UYVY", Type::Unsigned, 8, 8, 2, 1, 0, Packing::Bytes, ""}, // YCbCr422_8_CbYCrY
    {0x02100044U, "UYVY", Type::Unsigned, 8, 8, 2, 1, 0, Packing::Bytes, ""}, // YCbCr601_422_8_CbYCrY
    {0x02100045U, "UYVY", Type::Unsigned, 8, 8, 2, 1, 0, Packing::Bytes, ""}, // YCbCr709_422_8_CbYCrY
    {0x021000A5U, "RGBG", Type::Unsigned, 8, 8, 2, 1, 0, Packing::Bytes, ""}, // BiColorRGBG8
    {0x021000A6U, "BGRG", Type::Unsigned, 8, 8, 2, 1, 0, Packing::Bytes, ""}, // BiColorBGRG8
    {0x021000B4U, "13", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // Coord3D_AC8
    {0x021000B5U, "1|3", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // Coord3D_AC8_Planar
    {0x021000FAU, "YUYV", Type::Unsigned, 8, 8, 2, 1, 0, Packing::Bytes, ""}, // YCbCr2020_422_8
    {0x021000FBU, "UYVY", Type::Unsigned, 8, 8, 2, 1, 0, Packing::Bytes, ""}, // YCbCr2020_422_8_CbYCrY
    {0x02100113U, "YY|UV", Type::Unsigned, 8, 8, 2, 1, 0, Packing::Bytes, ""}, // YCbCr422_8_YY_CbCr_Semiplanar
    {0x02100115U, "YY|VU", Type::Unsigned, 8, 8, 2, 1, 0, Packing::Bytes, ""}, // YCbCr422_8_YY_CrCb_Semiplanar
    {0x02140087U, "YUYV", Type::Unsigned, 10, 10, 2, 1, 0, Packing::Bits, ""}, // YCbCr422_10p
    {0x0214008EU, "YUYV", Type::Unsigned, 10, 10, 2, 1, 0, Packing::Bits, ""}, // YCbCr601_422_10p
    {0x02140096U, "YUYV", Type::Unsigned, 10, 10, 2, 1, 0, Packing::Bits, ""}, // YCbCr709_422_10p
    {0x0214009AU, "UYVY", Type::Unsigned, 10, 10, 2, 1, 0, Packing::Bits, ""}, // YCbCr422_10p_CbYCrY
    {0x0214009EU, "UYVY", Type::Unsigned, 10, 10, 2, 1, 0, Packing::Bits, ""}, // YCbCr601_422_10p_CbYCrY
    {0x021400A2U, "UYVY", Type::Unsigned, 10, 10, 2, 1, 0, Packing::Bits, ""}, // YCbCr709_422_10p_CbYCrY
    {0x021400A8U, "RGBG", Type::Unsigned, 10, 10, 2, 1, 0, Packing::Bits, ""}, // BiColorRGBG10p
    {0x021400AAU, "BGRG", Type::Unsigned, 10, 10, 2, 1, 0, Packing::Bits, ""}, // BiColorBGRG10p
    {0x021400F0U, "13", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // Coord3D_AC10p
    {0x021400F1U, "1|3", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // Coord3D_AC10p_Planar
    {0x021400FEU, "YUYV", Type::Unsigned, 10, 10, 2, 1, 0, Packing::Bits, ""}, // YCbCr2020_422_10p
    {0x021400FFU, "UYVY", Type::Unsigned, 10, 10, 2, 1, 0, Packing::Bits, ""}, // YCbCr2020_422_10p_CbYCrY
    {0x02180014U, "RGB", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // RGB8
    {0x02180015U, "BGR", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // BGR8
    {0x02180020U, "UYV", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // YUV8_UYV
    {0x02180021U, "R|G|B", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // RGB8_Planar
    {0x0218003AU, "UYV", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // YCbCr8_CbYCr
    {0x0218003DU, "UYV", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // YCbCr601_8_CbYCr
    {0x02180040U, "UYV", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // YCbCr709_8_CbYCr
    {0x0218005BU, "YUV", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // YCbCr8
    {0x02180088U, "YUYV", Type::Unsigned, 12, 12, 2, 1, 0, Packing::Bits, ""}, // YCbCr422_12p
    {0x02180090U, "YUYV", Type::Unsigned, 12, 12, 2, 1, 0, Packing::Bits, ""}, // YCbCr601_422_12p
    {0x02180098U, "YUYV", Type::Unsigned, 12, 12, 2, 1, 0, Packing::Bits, ""}, // YCbCr709_422_12p
    {0x0218009CU, "UYVY", Type::Unsigned, 12, 12, 2, 1, 0, Packing::Bits, ""}, // YCbCr422_12p_CbYCrY
    {0x021800A0U, "UYVY", Type::Unsigned, 12, 12, 2, 1, 0, Packing::Bits, ""}, // YCbCr601_422_12p_CbYCrY
    {0x021800A4U, "UYVY", Type::Unsigned, 12, 12, 2, 1, 0, Packing::Bits, ""}, // YCbCr709_422_12p_CbYCrY
    {0x021800ACU, "RGBG", Type::Unsigned, 12, 12, 2, 1, 0, Packing::Bits, ""}, // BiColorRGBG12p
    {0x021800AEU, "BGRG", Type::Unsigned, 12, 12, 2, 1, 0, Packing::Bits, ""}, // BiColorBGRG12p
    {0x021800B2U, "123", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // Coord3D_ABC8
    {0x021800B3U, "1|2|3", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // Coord3D_ABC8_Planar
    {0x021800F2U, "13", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // Coord3D_AC12p
    {0x021800F3U, "1|3", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // Coord3D_AC12p_Planar
    {0x021800F4U, "UYV", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // YCbCr2020_8_CbYCr
    {0x02180102U, "YUYV", Type::Unsigned, 12, 12, 2, 1, 0, Packing::Bits, ""}, // YCbCr2020_422_12p
    {0x02180103U, "UYVY", Type::Unsigned, 12, 12, 2, 1, 0, Packing::Bits, ""}, // YCbCr2020_422_12p_CbYCrY
    {0x021E0048U, "BGR", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // BGR10p
    {0x021E005CU, "RGB", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // RGB10p
    {0x021E0084U, "UYV", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // YCbCr10p_CbYCr
    {0x021E008AU, "UYV", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // YCbCr601_10p_CbYCr
    {0x021E0092U, "UYV", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // YCbCr709_10p_CbYCr
    {0x021E00DBU, "123", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // Coord3D_ABC10p
    {0x021E00DCU, "1|2|3", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // Coord3D_ABC10p_Planar
    {0x021E00F6U, "UYV", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // YCbCr2020_10p_CbYCr
    {0x02200016U, "RGBT", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // RGBa8
    {0x02200017U, "BGRT", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // BGRa8
    {0x0220001DU, "RGB", Type::Unsigned, 10, 10, 1, 1, 2, Packing::Bits, ""}, // RGB10p32
    {0x02200065U, "YUYV", Type::Unsigned, 10, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr422_10
    {0x02200066U, "YUYV", Type::Unsigned, 12, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr422_12
    {0x0220008DU, "YUYV", Type::Unsigned, 10, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr601_422_10
    {0x0220008FU, "YUYV", Type::Unsigned, 12, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr601_422_12
    {0x02200095U, "YUYV", Type::Unsigned, 10, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr709_422_10
    {0x02200097U, "YUYV", Type::Unsigned, 12, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr709_422_12
    {0x02200099U, "UYVY", Type::Unsigned, 10, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr422_10_CbYCrY
    {0x0220009BU, "UYVY", Type::Unsigned, 12, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr422_12_CbYCrY
    {0x0220009DU, "UYVY", Type::Unsigned, 10, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr601_422_10_CbYCrY
    {0x0220009FU, "UYVY", Type::Unsigned, 12, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr601_422_12_CbYCrY
    {0x022000A1U, "UYVY", Type::Unsigned, 10, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr709_422_10_CbYCrY
    {0x022000A3U, "UYVY", Type::Unsigned, 12, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr709_422_12_CbYCrY
    {0x022000A7U, "RGBG", Type::Unsigned, 10, 16, 2, 1, 0, Packing::Words, ""}, // BiColorRGBG10
    {0x022000A9U, "BGRG", Type::Unsigned, 10, 16, 2, 1, 0, Packing::Words, ""}, // BiColorBGRG10
    {0x022000ABU, "RGBG", Type::Unsigned, 12, 16, 2, 1, 0, Packing::Words, ""}, // BiColorRGBG12
    {0x022000ADU, "BGRG", Type::Unsigned, 12, 16, 2, 1, 0, Packing::Words, ""}, // BiColorBGRG12
    {0x022000BBU, "13", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // Coord3D_AC16
    {0x022000BCU, "1|3", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // Coord3D_AC16_Planar
    {0x022000FCU, "YUYV", Type::Unsigned, 10, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr2020_422_10
    {0x022000FDU, "UYVY", Type::Unsigned, 10, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr2020_422_10_CbYCrY
    {0x02200100U, "YUYV", Type::Unsigned, 12, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr2020_422_12
    {0x02200101U, "UYVY", Type::Unsigned, 12, 16, 2, 1, 0, Packing::Words, ""}, // YCbCr2020_422_12_CbYCrY
    {0x0220012DU, "RGBx", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // RGB8a32
    {0x0220012EU, "BGRx", Type::Unsigned, 8, 8, 1, 1, 0, Packing::Bytes, ""}, // BGR8a32
    {0x02240049U, "BGR", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // BGR12p
    {0x0224005DU, "RGB", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // RGB12p
    {0x02240086U, "UYV", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // YCbCr12p_CbYCr
    {0x0224008CU, "UYV", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // YCbCr601_12p_CbYCr
    {0x02240094U, "UYV", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // YCbCr709_12p_CbYCr
    {0x022400DEU, "123", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // Coord3D_ABC12p
    {0x022400DFU, "1|2|3", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // Coord3D_ABC12p_Planar
    {0x022400F8U, "UYV", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // YCbCr2020_12p_CbYCr
    {0x0228004DU, "BGRT", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // BGRa10p
    {0x02280060U, "RGBT", Type::Unsigned, 10, 10, 1, 1, 0, Packing::Bits, ""}, // RGBa10p
    {0x02300018U, "RGB", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, ""}, // RGB10
    {0x02300019U, "BGR", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, ""}, // BGR10
    {0x0230001AU, "RGB", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, ""}, // RGB12
    {0x0230001BU, "BGR", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, ""}, // BGR12
    {0x02300022U, "R|G|B", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, ""}, // RGB10_Planar
    {0x02300023U, "R|G|B", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, ""}, // RGB12_Planar
    {0x02300024U, "R|G|B", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // RGB16_Planar
    {0x02300033U, "RGB", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // RGB16
    {0x0230004AU, "BGR", Type::Unsigned, 14, 16, 1, 1, 0, Packing::Words, ""}, // BGR14
    {0x0230004BU, "BGR", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // BGR16
    {0x0230004FU, "BGRT", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // BGRa12p
    {0x0230005EU, "RGB", Type::Unsigned, 14, 16, 1, 1, 0, Packing::Words, ""}, // RGB14
    {0x02300062U, "RGBT", Type::Unsigned, 12, 12, 1, 1, 0, Packing::Bits, ""}, // RGBa12p
    {0x02300083U, "UYV", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, ""}, // YCbCr10_CbYCr
    {0x02300085U, "UYV", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, ""}, // YCbCr12_CbYCr
    {0x02300089U, "UYV", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, ""}, // YCbCr601_10_CbYCr
    {0x0230008BU, "UYV", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, ""}, // YCbCr601_12_CbYCr
    {0x02300091U, "UYV", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, ""}, // YCbCr709_10_CbYCr
    {0x02300093U, "UYV", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, ""}, // YCbCr709_12_CbYCr
    {0x023000B9U, "123", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // Coord3D_ABC16
    {0x023000BAU, "1|2|3", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // Coord3D_ABC16_Planar
    {0x023000F5U, "UYV", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, ""}, // YCbCr2020_10_CbYCr
    {0x023000F7U, "UYV", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, ""}, // YCbCr2020_12_CbYCr
    {0x0240004CU, "BGRT", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, ""}, // BGRa10
    {0x0240004EU, "BGRT", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, ""}, // BGRa12
    {0x02400050U, "BGRT", Type::Unsigned, 14, 16, 1, 1, 0, Packing::Words, ""}, // BGRa14
    {0x02400051U, "BGRT", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // BGRa16
    {0x0240005FU, "RGBT", Type::Unsigned, 10, 16, 1, 1, 0, Packing::Words, ""}, // RGBa10
    {0x02400061U, "RGBT", Type::Unsigned, 12, 16, 1, 1, 0, Packing::Words, ""}, // RGBa12
    {0x02400063U, "RGBT", Type::Unsigned, 14, 16, 1, 1, 0, Packing::Words, ""}, // RGBa14
    {0x02400064U, "RGBT", Type::Unsigned, 16, 16, 1, 1, 0, Packing::Words, ""}, // RGBa16
    {0x024000C2U, "13", Type::Float, 32, 32, 1, 1, 0, Packing::Words, ""}, // Coord3D_AC32f
    {0x024000C3U, "1|3", Type::Float, 32, 32, 1, 1, 0, Packing::Words, ""}, // Coord3D_AC32f_Planar
    {0x026000C0U, "123", Type::Float, 32, 32, 1, 1, 0, Packing::Words, ""}, // Coord3D_ABC32f
    {0x026000C1U, "1|2|3", Type::Float, 32, 32, 1, 1, 0, Packing::Words, ""}, // Coord3D_ABC32f_Planar
    {0x02600130U, "RGB", Type::Float, 32, 32, 1, 1, 0, Packing::Words, ""}, // RGB32f
    {0x02600131U, "BGR", Type::Float, 32, 32, 1, 1, 0, Packing::Words, ""}, // BGR32f
    {0x0280012BU, "13", Type::Float, 64, 64, 1, 1, 0, Packing::Words, ""}, // Coord3D_AC64f
    {0x0280012CU, "1|3", Type::Float, 64, 64, 1, 1, 0, Packing::Words, ""}, // Coord3D_AC64f_Planar
    {0x02C00129U, "123", Type::Float, 64, 64, 1, 1, 0, Packing::Words, ""}, // Coord3D_ABC64f
    {0x02C0012AU, "1|2|3", Type::Float, 64, 64, 1, 1, 0, Packing::Words, ""}, // Coord3D_ABC64f_Planar
};

template <std::size_t Size>
[[nodiscard]] constexpr bool sorted(const Format (&formats)[Size]) noexcept
{
    for (std::size_t i = 1U; i < Size; ++i)
        if (formats[i - 1U].code >= formats[i].code) return false;
    return true;
}
static_assert(sorted(kGigeVision) && sorted(kPfnc), "the formats must be sorted by code");

template <std::size_t Size>
[[nodiscard]] constexpr const Format* find(const Format (&formats)[Size], const std::uint32_t code) noexcept
{
    std::size_t low = 0U;
    std::size_t high = Size;
    while (low < high)
    {
        const std::size_t middle = low + (high - low) / 2U;
        if (formats[middle].code < code) low = middle + 1U;
        else high = middle;
    }
    return low < Size && formats[low].code == code ? &formats[low] : nullptr;
}

[[nodiscard]] constexpr const Format* find(const GraphicsRegisteredFormat& format) noexcept
{
    return format.authority == std::string_view(GraphicsFormatAuthority::GigEVision) ? find(kGigeVision, format.code)
                                                                                    : find(kPfnc, format.code);
}

[[nodiscard]] constexpr GraphicsChannelRole role(const char sample) noexcept
{
    using Role = GraphicsChannelRole;
    switch (sample)
    {
    case 'M': return Role::Mono;
    case 'F': return Role::Mosaic;
    case 'W': return Role::White;
    case 'R': return Role::Red;
    case 'G': return Role::Green;
    case 'B': return Role::Blue;
    case 'T': return Role::Alpha;
    case 'Y': return Role::Luma;
    case 'U': return Role::ChromaBlue;
    case 'V': return Role::ChromaRed;
    case '1': return Role::CoordinateA;
    case '2': return Role::CoordinateB;
    case '3': return Role::CoordinateC;
    case 'C': return Role::Confidence;
    default: return Role::Unknown;
    }
}

[[nodiscard]] inline std::uint8_t sampleBits(const Format& format, const char sample) noexcept
{
    return static_cast<std::uint8_t>(format.bits + (format.step == 0U && sample == 'G' ? 1U : 0U));
}

[[nodiscard]] inline std::size_t planeCount(const Format& format) noexcept
{
    std::size_t count = 1U;
    for (const char sample : format.samples)
        if (sample == '|') ++count;
    return count;
}

/** Calls visit(sample) for each channel in its order. Samples with the same letter in one plane belong to one channel. */
template <typename Visit>
constexpr void forEachChannel(const Format& format, Visit&& visit)
{
    std::size_t plane = 0U;
    for (std::size_t i = 0U; i < format.samples.size(); ++i)
    {
        const char sample = format.samples[i];
        if (sample == '|') plane = i + 1U;
        else if (sample != 'x' && format.samples.find(sample, plane) == i) visit(sample);
    }
}

[[nodiscard]] constexpr std::size_t channelCount(const Format& format) noexcept
{
    std::size_t count = 0U;
    forEachChannel(format, [&count](char) { ++count; });
    return count;
}

/** The letter of a channel, or '?' if there is no such channel. */
[[nodiscard]] constexpr char channelSample(const Format& format, const std::size_t channel) noexcept
{
    std::size_t next = 0U;
    char found = '?';
    forEachChannel(format, [&](const char sample) { if (next++ == channel) found = sample; });
    return found;
}

/** Adds the channels of one plane. Their positions still lack what only the part knows. */
inline void addPlane(const Format& format, const std::string_view samples, const std::uint32_t part,
                     GraphicsChannelLayout& result)
{
    const auto widthOf = [&](const char sample) -> std::uint32_t {
        return format.step != 0U ? format.step : sampleBits(format, sample);
    };
    std::uint64_t groupBits = format.padding;
    for (const char sample : samples) groupBits += widthOf(sample);

    for (std::size_t i = 0U; i < samples.size(); ++i)
    {
        const char sample = samples[i];
        if (sample == 'x' || samples.find(sample) != i) continue;
        GraphicsChannel channel;
        channel.role = role(sample);
        channel.type = format.type;
        channel.bits = sampleBits(format, sample);
        GraphicsSamplePosition position;
        position.part = part;
        if (format.packing == Packing::GigePairs)
        {
            const auto low = static_cast<std::uint8_t>(format.bits - 8U);
            position.groupColumns = 2U;
            position.groupStepBits = 24U;
            position.bitRanges = {{8U, low}, {0U, 8U}, {12U, low}, {16U, 8U}};
        }
        else
        {
            std::uint32_t first = 0U;
            for (const char other : samples)
            {
                if (other == sample) position.bitRanges.push_back({first, channel.bits});
                first += widthOf(other);
            }
            position.groupStepBits = groupBits;
            position.groupColumns = static_cast<std::uint32_t>(position.bitRanges.size());
            channel.columnsPerSample = format.columns / position.groupColumns;
            if (sample == 'U' || sample == 'V') channel.rowsPerSample = format.chromaRows;
            if (format.packing == Packing::Words) position.wordBits = format.step;
        }
        channel.position = std::move(position);
        result.channels.push_back(std::move(channel));
    }
}

/** Bits from the beginning of a row to the end of its last sample. An odd width can end inside a group. */
[[nodiscard]] inline std::uint64_t usedRowBits(const std::uint64_t width, const GraphicsChannel& channel,
                                               const GraphicsSamplePosition& position) noexcept
{
    if (width == 0U) return 0U;
    const std::uint64_t last = (width - 1U) / channel.columnsPerSample;
    const auto columns = static_cast<std::size_t>(last % position.groupColumns) + 1U;
    std::uint64_t end = 0U;
    for (std::size_t i = 0U; i < columns * (position.bitRanges.size() / position.groupColumns); ++i)
        end = (std::max)(end, std::uint64_t{position.bitRanges[i].firstBit} + position.bitRanges[i].bits);
    return last / position.groupColumns * position.groupStepBits + end;
}

/** Completes the position of a channel with the facts of its part, or returns why that is not possible. */
[[nodiscard]] inline const char* locate(const Format& format, const GraphicsSamplePartLayout& part,
                                        const GraphicsChannelLayout& layout, const GraphicsChannel& channel,
                                        GraphicsSamplePosition& position) noexcept
{
    using ByteOrder = GraphicsSampleByteOrder;
    if (part.kind == GraphicsSampleStorageKind::Encoded || part.encoding) return "the samples are compressed";
    if (part.kind == GraphicsSampleStorageKind::Opaque) return "the storage of a part is not described";
    if (part.kind > GraphicsSampleStorageKind::Opaque) return "this version does not know how the part is stored";
    if (part.raster && part.raster->boundary > GraphicsSampleRowBoundary::ImageContinuous)
        return "this version does not know how the rows of the part follow each other";
    // A later order is another way to store the samples, so also bytes would be read in the wrong one.
    if (part.byteOrder > ByteOrder::NotApplicable) return "this version does not know the byte order";
    if (part.bitOrder > GraphicsSampleBitOrder::NotApplicable) return "this version does not know the bit order";

    if (format.packing == Packing::Words)
    {
        if (part.byteOrder != ByteOrder::LittleEndian && part.byteOrder != ByteOrder::BigEndian)
            return "the byte order of the samples is not reported";
        position.byteOrder = part.byteOrder;
    }
    else if (format.packing != Packing::Bytes && part.byteOrder == ByteOrder::BigEndian)
        return "the reported byte order contradicts the format";
    if (format.packing != Packing::Bytes && part.bitOrder == GraphicsSampleBitOrder::MostSignificantFirst)
        return "the reported bit order contradicts the format";
    if (format.packing != Packing::Bits && part.firstBitOffset != 0U)
        return "the first sample does not begin at a byte";
    position.firstBit = part.firstBitOffset;

    // Rows and columns of the plane that this channel is in, counted in groups.
    const std::uint64_t groupPixels = std::uint64_t{channel.columnsPerSample} * position.groupColumns;
    const std::uint64_t groups = layout.width / groupPixels;
    constexpr auto kLimit = static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)());
    if (position.groupStepBits != 0U && groups > kLimit / position.groupStepBits) return "the rows are too long";
    const std::uint64_t rowBits =
        (std::max)(groups * position.groupStepBits, usedRowBits(layout.width, channel, position));
    if (part.raster && part.raster->rowStrideBits)
    {
        if (*part.raster->rowStrideBits > kLimit) return "the distance between rows is too large";
        if (*part.raster->rowStrideBits < rowBits) return "the distance between rows is shorter than a row";
        position.rowStepBits = static_cast<std::int64_t>(*part.raster->rowStrideBits);
    }
    else if (part.raster && part.raster->boundary == GraphicsSampleRowBoundary::ImageContinuous)
    {
        if (layout.width % groupPixels == 0U) position.rowStepBits = static_cast<std::int64_t>(rowBits);
        else if (channel.rowsPerSample == 1U) position.continuousRows = true;
        else return "samples of several rows continue in the next row";
    }
    else if (layout.height > channel.rowsPerSample)
        return "the distance between rows is not reported";
    return nullptr;
}

[[nodiscard]] inline GraphicsMosaicPattern mosaicPattern(const std::string_view colors)
{
    GraphicsMosaicPattern pattern;
    pattern.columns = pattern.rows = colors.size() == 16U ? 4U : 2U;
    for (const char color : colors) pattern.colors.push_back(role(color));
    return pattern;
}
} // namespace graphics_channel_table

namespace graphics_frame_detail
{
/**
 * The standard format that describes the channels of a component, or null. Declared channels always count: a later version
 * can describe a format that a producer had to describe itself, and a stored frame must keep its meaning.
 */
[[nodiscard]] inline const graphics_channel_table::Format* describedFormat(const GraphicsSampleComponentLayout& component) noexcept
{
    if (!component.channels.empty()) return nullptr;
    const auto* const registered = registeredSourceFormat(component);
    return registered != nullptr ? graphics_channel_table::find(*registered) : nullptr;
}

} // namespace graphics_frame_detail

namespace graphics_frame_detail
{
/** Size of a component in pixels; a size that is not known is zero. Returns why it is not known, or null. */
[[nodiscard]] inline const char* componentSize(const GraphicsSampleComponentLayout& component, std::uint64_t& width,
                                               std::uint64_t& height) noexcept
{
    width = height = 0U;
    if (component.parts.empty()) return "the component has no parts";
    const auto& firstPart = component.parts.front();
    const auto& extent = component.extent ? component.extent : firstPart.extent;
    if (!extent) return "the size of the component is not reported";
    width = extent->width;
    if (extent->height) height = *extent->height;
    else if (firstPart.kind == GraphicsSampleStorageKind::Array) height = 1U;
    else return "the height of the component is not reported";
    if (component.parts.size() == 1U && firstPart.extent
        && (firstPart.extent->width != extent->width || firstPart.extent->height != extent->height))
        return "the sizes of the component and its part differ";
    return nullptr;
}
} // namespace graphics_frame_detail

/**
 * @brief The channels of a source component, from the format and the layout that its producer reported.
 *
 * The channels that the producer declared count. Without them, GraphicsEngine derives those of a standard format. Nothing
 * is guessed. If a fact is missing, `problem` names it, and the affected channels have no position.
 */
[[nodiscard]] inline GraphicsChannelLayout graphicsChannelLayout(const GraphicsSampleComponentLayout& component)
{
    using namespace graphics_channel_table;
    GraphicsChannelLayout result;
    const auto fail = [&result](const char* problem) {
        if (result.problem == nullptr) result.problem = problem;
    };
    if (const char* const problem = graphics_frame_detail::componentSize(component, result.width, result.height))
        fail(problem);
    if (component.parts.empty()) return result;

    if (!component.channels.empty())
    {
        result.channels = component.channels;
        result.mosaic = component.mosaic;
        // Without the size of the component no sample can be located.
        const bool located = result.problem == nullptr;
        for (auto& channel : result.channels)
        {
            if (!located) channel.position.reset();
            else if (!channel.position) fail("the position of the samples is not described");
            else if (channel.position->part >= component.parts.size()) fail("the part of the channel is missing");
            else if (const char* const problem = graphics_frame_detail::laterKindProblem(component, channel))
            {
                fail(problem);
                channel.position.reset();
            }
        }
        return result;
    }
    const auto* registered = graphics_frame_detail::registeredSourceFormat(component);
    const Format* format = graphics_frame_detail::describedFormat(component);
    if (format == nullptr)
    {
        fail(registered == nullptr ? "the format is not a known standard format"
                                   : "the arrangement of this format is not described");
        return result;
    }
    if (!format->mosaic.empty()) result.mosaic = mosaicPattern(format->mosaic);

    std::string_view rest = format->samples;
    for (std::uint32_t part = 0U; !rest.empty(); ++part)
    {
        const auto end = rest.find('|');
        addPlane(*format, rest.substr(0U, end), part, result);
        rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1U);
    }
    if (planeCount(*format) != component.parts.size()) fail("the number of parts differs from the number of planes");

    const bool located = result.problem == nullptr;
    for (auto& channel : result.channels)
    {
        const char* problem = located
            ? locate(*format, component.parts[channel.position->part], result, channel, *channel.position)
            : result.problem;
        if (problem == nullptr) continue;
        fail(problem);
        channel.position.reset();
    }
    return result;
}

namespace graphics_frame_detail
{
/**
 * Alignment with which this computer reads the numbers of a part directly. A part may lie anywhere; one that is copied
 * into a frame gets this alignment, because aligned samples are faster to read.
 */
[[nodiscard]] inline std::size_t naturalPartAlignment(const GraphicsSampleComponentLayout& component,
                                                      const std::size_t part) noexcept
{
    std::size_t bits = 8U;
    if (component.channels.empty())
    {
        const auto* const registered = registeredSourceFormat(component);
        const auto* const format = registered != nullptr ? graphics_channel_table::find(*registered) : nullptr;
        if (format != nullptr && format->packing == graphics_channel_table::Packing::Words) bits = format->step;
    }
    for (const auto& channel : component.channels)
        if (channel.position && channel.position->part == part) bits = (std::max)(bits, std::size_t{channel.position->wordBits});
    return bits / 8U;
}

/** How many channels a resource can name. Counted without a channel layout, so that publishing a frame allocates nothing. */
[[nodiscard]] inline std::size_t channelCount(const GraphicsSampleComponentLayout& component) noexcept
{
    if (component.parts.empty()) return 0U;
    // Compressed samples have no channels before they are decoded, even if the format of the decoded ones is known. The
    // first one stands for all of them.
    if (component.parts.front().kind == GraphicsSampleStorageKind::Encoded) return 1U;
    if (!component.channels.empty()) return component.channels.size();
    if (const auto* const format = describedFormat(component)) return graphics_channel_table::channelCount(*format);
    // The same holds for a reported format that this version cannot read. A later one may.
    return component.format || component.standardLayoutFormat || component.parts.front().format
            || component.parts.front().standardLayoutFormat
        ? 1U : 0U;
}

/** Whether the component has channels that this version cannot name, because it does not know the reported format. */
[[nodiscard]] inline bool hasUnknownChannels(const GraphicsSampleComponentLayout& component) noexcept
{
    return !component.parts.empty() && component.parts.front().kind != GraphicsSampleStorageKind::Encoded
        && component.channels.empty() && describedFormat(component) == nullptr;
}

/** What a channel holds. Looked up without a channel layout, so that publishing a frame allocates nothing. */
[[nodiscard]] inline GraphicsChannelRole channelRole(const GraphicsSampleComponentLayout& component, const std::size_t channel) noexcept
{
    const auto* const format = describedFormat(component);
    if (format != nullptr) return graphics_channel_table::role(graphics_channel_table::channelSample(*format, channel));
    return channel < component.channels.size() ? component.channels[channel].role : GraphicsChannelRole::Unknown;
}

/** Bits of a sample of an existing channel, or zero if they are not known, as in an unknown format or before decoding. */
[[nodiscard]] inline unsigned channelBits(const GraphicsSampleComponentLayout& component, const std::size_t channel) noexcept
{
    if (component.parts.front().kind == GraphicsSampleStorageKind::Encoded) return 0U;
    const auto* const format = describedFormat(component);
    if (format != nullptr)
        return graphics_channel_table::sampleBits(*format, graphics_channel_table::channelSample(*format, channel));
    return channel < component.channels.size() ? component.channels[channel].bits : 0U;
}

/**
 * Why a grid of this size cannot refer to a channel of @p component, or null. A channel whose samples or whose size are
 * not known is not a problem: the frame keeps it, and its reader tells the reason.
 */
[[nodiscard]] inline const char* channelReferenceProblem(const GraphicsSampleComponentLayout& component,
                                                         const std::size_t channel, const int width, const int height)
{
    if (channel >= channelCount(component)) return "a field refers to a channel that does not exist";
    std::uint64_t columns = 0U;
    std::uint64_t rows = 0U;
    if (componentSize(component, columns, rows) != nullptr) return nullptr;
    return columns == static_cast<std::uint64_t>(width) && rows == static_cast<std::uint64_t>(height)
        ? nullptr : "a field refers to a channel of another size";
}
} // namespace graphics_frame_detail
