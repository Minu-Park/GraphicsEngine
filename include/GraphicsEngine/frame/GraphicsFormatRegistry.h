#pragma once

/**
 * @file GraphicsFormatRegistry.h
 * @brief Authoritative inventory of standardized GenICam format identities.
 *
 * A registry hit identifies the published format; it does not imply decoder,
 * analysis, presentation, direct receive, or file conformance.
 */

#include "GraphicsSampleLayout.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

enum class GraphicsRegisteredFormatKind : std::uint8_t
{
    Image,
    Coordinate,
    Confidence,
    Data,
    Deprecated
};

/** Standard identity facts. Interpretation rules and transport aliases are separate work. */
struct GraphicsRegisteredFormat
{
    std::string_view authority;
    std::uint32_t code;
    std::string_view name;
    GraphicsRegisteredFormatKind kind;

    [[nodiscard]] GraphicsFormatIdentity identity() const
    {
        return {std::string(authority), code, std::nullopt, {}};
    }
};

namespace graphics_format_detail
{
// Generated from the numeric identifier macros of the official PFNC.h (276 entries)
// and the 12 GigE Vision 2.0 entries in the official GenICam Pixel Format Values PDF.
// The authority/name/number facts are kept, not the documents' descriptive text.
// Source edition and digests: docs/architecture/frame.md.
// Sorted by exact authority and numeric identifier, not by name or effective pixel size.
inline constexpr GraphicsRegisteredFormat kStandardFormats[] = {
    {GraphicsFormatAuthority::GigEVision, 0x010C0004U, "Mono10Packed", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::GigEVision, 0x010C0006U, "Mono12Packed", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::GigEVision, 0x010C0026U, "BayerGR10Packed", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::GigEVision, 0x010C0027U, "BayerRG10Packed", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::GigEVision, 0x010C0028U, "BayerGB10Packed", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::GigEVision, 0x010C0029U, "BayerBG10Packed", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::GigEVision, 0x010C002AU, "BayerGR12Packed", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::GigEVision, 0x010C002BU, "BayerRG12Packed", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::GigEVision, 0x010C002CU, "BayerGB12Packed", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::GigEVision, 0x010C002DU, "BayerBG12Packed", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::GigEVision, 0x0220001CU, "RGB10V1Packed", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::GigEVision, 0x02240034U, "RGB12V1Packed", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01010037U, "Mono1p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010100C5U, "Confidence1p", GraphicsRegisteredFormatKind::Confidence},
    {GraphicsFormatAuthority::Pfnc, 0x01020038U, "Mono2p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01040039U, "Mono4p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0104010DU, "BayerGR4p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0104010EU, "BayerRG4p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0104010FU, "BayerGB4p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01040110U, "BayerBG4p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01080001U, "Mono8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01080002U, "Mono8s", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01080008U, "BayerGR8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01080009U, "BayerRG8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0108000AU, "BayerGB8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0108000BU, "BayerBG8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01080067U, "SCF1WBWG8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0108006EU, "SCF1WGWB8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01080075U, "SCF1WGWR8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0108007CU, "SCF1WRWG8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010800AFU, "Coord3D_A8", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x010800B0U, "Coord3D_B8", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x010800B1U, "Coord3D_C8", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x010800C4U, "Confidence1", GraphicsRegisteredFormatKind::Confidence},
    {GraphicsFormatAuthority::Pfnc, 0x010800C6U, "Confidence8", GraphicsRegisteredFormatKind::Confidence},
    {GraphicsFormatAuthority::Pfnc, 0x010800C9U, "R8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010800CDU, "G8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010800D1U, "B8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01080116U, "Data8", GraphicsRegisteredFormatKind::Data},
    {GraphicsFormatAuthority::Pfnc, 0x01080117U, "Data8s", GraphicsRegisteredFormatKind::Data},
    {GraphicsFormatAuthority::Pfnc, 0x010A0046U, "Mono10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010A0052U, "BayerBG10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010A0054U, "BayerGB10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010A0056U, "BayerGR10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010A0058U, "BayerRG10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010A0069U, "SCF1WBWG10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010A0070U, "SCF1WGWB10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010A0077U, "SCF1WGWR10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010A007EU, "SCF1WRWG10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010A00CAU, "R10_Deprecated", GraphicsRegisteredFormatKind::Deprecated},
    {GraphicsFormatAuthority::Pfnc, 0x010A00CEU, "G10_Deprecated", GraphicsRegisteredFormatKind::Deprecated},
    {GraphicsFormatAuthority::Pfnc, 0x010A00D2U, "B10_Deprecated", GraphicsRegisteredFormatKind::Deprecated},
    {GraphicsFormatAuthority::Pfnc, 0x010A00D5U, "Coord3D_A10p", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x010A00D6U, "Coord3D_B10p", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x010A00D7U, "Coord3D_C10p", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x010C0047U, "Mono12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010C0053U, "BayerBG12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010C0055U, "BayerGB12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010C0057U, "BayerGR12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010C0059U, "BayerRG12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010C006BU, "SCF1WBWG12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010C0072U, "SCF1WGWB12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010C0079U, "SCF1WGWR12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010C0080U, "SCF1WRWG12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010C00CBU, "R12_Deprecated", GraphicsRegisteredFormatKind::Deprecated},
    {GraphicsFormatAuthority::Pfnc, 0x010C00CFU, "G12_Deprecated", GraphicsRegisteredFormatKind::Deprecated},
    {GraphicsFormatAuthority::Pfnc, 0x010C00D3U, "B12_Deprecated", GraphicsRegisteredFormatKind::Deprecated},
    {GraphicsFormatAuthority::Pfnc, 0x010C00D8U, "Coord3D_A12p", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x010C00D9U, "Coord3D_B12p", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x010C00DAU, "Coord3D_C12p", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x010E0104U, "Mono14p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010E0105U, "BayerGR14p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010E0106U, "BayerRG14p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010E0107U, "BayerGB14p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x010E0108U, "BayerBG14p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100003U, "Mono10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100005U, "Mono12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100007U, "Mono16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110000CU, "BayerGR10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110000DU, "BayerRG10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110000EU, "BayerGB10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110000FU, "BayerBG10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100010U, "BayerGR12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100011U, "BayerRG12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100012U, "BayerGB12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100013U, "BayerBG12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100025U, "Mono14", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110002EU, "BayerGR16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110002FU, "BayerRG16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100030U, "BayerGB16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100031U, "BayerBG16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100068U, "SCF1WBWG10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110006AU, "SCF1WBWG12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110006CU, "SCF1WBWG14", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110006DU, "SCF1WBWG16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110006FU, "SCF1WGWB10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100071U, "SCF1WGWB12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100073U, "SCF1WGWB14", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100074U, "SCF1WGWB16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100076U, "SCF1WGWR10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100078U, "SCF1WGWR12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110007AU, "SCF1WGWR14", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110007BU, "SCF1WGWR16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110007DU, "SCF1WRWG10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110007FU, "SCF1WRWG12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100081U, "SCF1WRWG14", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100082U, "SCF1WRWG16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x011000B6U, "Coord3D_A16", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x011000B7U, "Coord3D_B16", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x011000B8U, "Coord3D_C16", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x011000C7U, "Confidence16", GraphicsRegisteredFormatKind::Confidence},
    {GraphicsFormatAuthority::Pfnc, 0x011000CCU, "R16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x011000D0U, "G16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x011000D4U, "B16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100109U, "BayerGR14", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110010AU, "BayerRG14", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110010BU, "BayerGB14", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0110010CU, "BayerBG14", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100118U, "Data16", GraphicsRegisteredFormatKind::Data},
    {GraphicsFormatAuthority::Pfnc, 0x01100119U, "Data16s", GraphicsRegisteredFormatKind::Data},
    {GraphicsFormatAuthority::Pfnc, 0x01100120U, "R10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100121U, "R12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100122U, "G10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100123U, "G12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100124U, "B10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x01100125U, "B12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x012000BDU, "Coord3D_A32f", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x012000BEU, "Coord3D_B32f", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x012000BFU, "Coord3D_C32f", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x012000C8U, "Confidence32f", GraphicsRegisteredFormatKind::Confidence},
    {GraphicsFormatAuthority::Pfnc, 0x01200111U, "Mono32", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0120011AU, "Data32", GraphicsRegisteredFormatKind::Data},
    {GraphicsFormatAuthority::Pfnc, 0x0120011BU, "Data32s", GraphicsRegisteredFormatKind::Data},
    {GraphicsFormatAuthority::Pfnc, 0x0120011CU, "Data32f", GraphicsRegisteredFormatKind::Data},
    {GraphicsFormatAuthority::Pfnc, 0x0120012FU, "Mono32f", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0140011DU, "Data64", GraphicsRegisteredFormatKind::Data},
    {GraphicsFormatAuthority::Pfnc, 0x0140011EU, "Data64s", GraphicsRegisteredFormatKind::Data},
    {GraphicsFormatAuthority::Pfnc, 0x0140011FU, "Data64f", GraphicsRegisteredFormatKind::Data},
    {GraphicsFormatAuthority::Pfnc, 0x01400126U, "Coord3D_A64f", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x01400127U, "Coord3D_B64f", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x01400128U, "Coord3D_C64f", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x020C001EU, "YUV411_8_UYYVYY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x020C003CU, "YCbCr411_8_CbYYCrYY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x020C003FU, "YCbCr601_411_8_CbYYCrYY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x020C0042U, "YCbCr709_411_8_CbYYCrYY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x020C005AU, "YCbCr411_8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x020C00F9U, "YCbCr2020_411_8_CbYYCrYY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x020C0112U, "YCbCr420_8_YY_CbCr_Semiplanar", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x020C0114U, "YCbCr420_8_YY_CrCb_Semiplanar", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0210001FU, "YUV422_8_UYVY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02100032U, "YUV422_8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02100035U, "RGB565p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02100036U, "BGR565p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0210003BU, "YCbCr422_8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0210003EU, "YCbCr601_422_8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02100041U, "YCbCr709_422_8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02100043U, "YCbCr422_8_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02100044U, "YCbCr601_422_8_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02100045U, "YCbCr709_422_8_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021000A5U, "BiColorRGBG8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021000A6U, "BiColorBGRG8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021000B4U, "Coord3D_AC8", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x021000B5U, "Coord3D_AC8_Planar", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x021000FAU, "YCbCr2020_422_8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021000FBU, "YCbCr2020_422_8_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02100113U, "YCbCr422_8_YY_CbCr_Semiplanar", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02100115U, "YCbCr422_8_YY_CrCb_Semiplanar", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02140087U, "YCbCr422_10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0214008EU, "YCbCr601_422_10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02140096U, "YCbCr709_422_10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0214009AU, "YCbCr422_10p_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0214009EU, "YCbCr601_422_10p_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021400A2U, "YCbCr709_422_10p_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021400A8U, "BiColorRGBG10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021400AAU, "BiColorBGRG10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021400F0U, "Coord3D_AC10p", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x021400F1U, "Coord3D_AC10p_Planar", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x021400FEU, "YCbCr2020_422_10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021400FFU, "YCbCr2020_422_10p_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02180014U, "RGB8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02180015U, "BGR8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02180020U, "YUV8_UYV", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02180021U, "RGB8_Planar", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0218003AU, "YCbCr8_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0218003DU, "YCbCr601_8_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02180040U, "YCbCr709_8_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0218005BU, "YCbCr8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02180088U, "YCbCr422_12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02180090U, "YCbCr601_422_12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02180098U, "YCbCr709_422_12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0218009CU, "YCbCr422_12p_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021800A0U, "YCbCr601_422_12p_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021800A4U, "YCbCr709_422_12p_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021800ACU, "BiColorRGBG12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021800AEU, "BiColorBGRG12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021800B2U, "Coord3D_ABC8", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x021800B3U, "Coord3D_ABC8_Planar", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x021800F2U, "Coord3D_AC12p", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x021800F3U, "Coord3D_AC12p_Planar", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x021800F4U, "YCbCr2020_8_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02180102U, "YCbCr2020_422_12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02180103U, "YCbCr2020_422_12p_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021E0048U, "BGR10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021E005CU, "RGB10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021E0084U, "YCbCr10p_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021E008AU, "YCbCr601_10p_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021E0092U, "YCbCr709_10p_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x021E00DBU, "Coord3D_ABC10p", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x021E00DCU, "Coord3D_ABC10p_Planar", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x021E00F6U, "YCbCr2020_10p_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02200016U, "RGBa8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02200017U, "BGRa8", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0220001DU, "RGB10p32", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02200065U, "YCbCr422_10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02200066U, "YCbCr422_12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0220008DU, "YCbCr601_422_10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0220008FU, "YCbCr601_422_12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02200095U, "YCbCr709_422_10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02200097U, "YCbCr709_422_12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02200099U, "YCbCr422_10_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0220009BU, "YCbCr422_12_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0220009DU, "YCbCr601_422_10_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0220009FU, "YCbCr601_422_12_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x022000A1U, "YCbCr709_422_10_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x022000A3U, "YCbCr709_422_12_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x022000A7U, "BiColorRGBG10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x022000A9U, "BiColorBGRG10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x022000ABU, "BiColorRGBG12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x022000ADU, "BiColorBGRG12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x022000BBU, "Coord3D_AC16", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x022000BCU, "Coord3D_AC16_Planar", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x022000FCU, "YCbCr2020_422_10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x022000FDU, "YCbCr2020_422_10_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02200100U, "YCbCr2020_422_12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02200101U, "YCbCr2020_422_12_CbYCrY", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0220012DU, "RGB8a32", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0220012EU, "BGR8a32", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02240049U, "BGR12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0224005DU, "RGB12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02240086U, "YCbCr12p_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0224008CU, "YCbCr601_12p_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02240094U, "YCbCr709_12p_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x022400DEU, "Coord3D_ABC12p", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x022400DFU, "Coord3D_ABC12p_Planar", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x022400F8U, "YCbCr2020_12p_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0228004DU, "BGRa10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02280060U, "RGBa10p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02300018U, "RGB10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02300019U, "BGR10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0230001AU, "RGB12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0230001BU, "BGR12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02300022U, "RGB10_Planar", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02300023U, "RGB12_Planar", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02300024U, "RGB16_Planar", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02300033U, "RGB16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0230004AU, "BGR14", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0230004BU, "BGR16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0230004FU, "BGRa12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0230005EU, "RGB14", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02300062U, "RGBa12p", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02300083U, "YCbCr10_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02300085U, "YCbCr12_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02300089U, "YCbCr601_10_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0230008BU, "YCbCr601_12_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02300091U, "YCbCr709_10_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02300093U, "YCbCr709_12_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x023000B9U, "Coord3D_ABC16", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x023000BAU, "Coord3D_ABC16_Planar", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x023000F5U, "YCbCr2020_10_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x023000F7U, "YCbCr2020_12_CbYCr", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0240004CU, "BGRa10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0240004EU, "BGRa12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02400050U, "BGRa14", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02400051U, "BGRa16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0240005FU, "RGBa10", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02400061U, "RGBa12", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02400063U, "RGBa14", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02400064U, "RGBa16", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x024000C2U, "Coord3D_AC32f", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x024000C3U, "Coord3D_AC32f_Planar", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x026000C0U, "Coord3D_ABC32f", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x026000C1U, "Coord3D_ABC32f_Planar", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x02600130U, "RGB32f", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x02600131U, "BGR32f", GraphicsRegisteredFormatKind::Image},
    {GraphicsFormatAuthority::Pfnc, 0x0280012BU, "Coord3D_AC64f", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x0280012CU, "Coord3D_AC64f_Planar", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x02C00129U, "Coord3D_ABC64f", GraphicsRegisteredFormatKind::Coordinate},
    {GraphicsFormatAuthority::Pfnc, 0x02C0012AU, "Coord3D_ABC64f_Planar", GraphicsRegisteredFormatKind::Coordinate},
};

[[nodiscard]] constexpr bool sortedAndUnique() noexcept
{
    for (std::size_t i = 1U; i < sizeof(kStandardFormats) / sizeof(kStandardFormats[0]); ++i)
    {
        const auto& previous = kStandardFormats[i - 1U];
        const auto& current = kStandardFormats[i];
        if (previous.authority > current.authority
            || (previous.authority == current.authority && previous.code >= current.code))
            return false;
    }
    return true;
}
static_assert(sortedAndUnique(), "standard format identities must be sorted and unique");
}

namespace GraphicsFormatRegistry
{
[[nodiscard]] constexpr std::size_t count() noexcept
{
    return sizeof(graphics_format_detail::kStandardFormats) / sizeof(graphics_format_detail::kStandardFormats[0]);
}
[[nodiscard]] constexpr const GraphicsRegisteredFormat* begin() noexcept
{
    return graphics_format_detail::kStandardFormats;
}
[[nodiscard]] constexpr const GraphicsRegisteredFormat* end() noexcept { return begin() + count(); }

/** Finds an exact canonical standard identity. No format is inferred from a size or numeric code alone. */
[[nodiscard]] constexpr const GraphicsRegisteredFormat* find(
    const std::string_view authority, const std::uint64_t code) noexcept
{
    std::size_t lo = 0U;
    std::size_t hi = count();
    while (lo < hi)
    {
        const std::size_t mid = lo + (hi - lo) / 2U;
        const auto& value = begin()[mid];
        if (value.authority < authority || (value.authority == authority && value.code < code))
            lo = mid + 1U;
        else
            hi = mid;
    }
    if (lo == count()) return nullptr;
    const auto& value = begin()[lo];
    return value.authority == authority && value.code == code ? &value : nullptr;
}

/** A transport or vendor namespace is not a canonical standard identity; keep the original key intact. */
[[nodiscard]] inline const GraphicsRegisteredFormat* find(const GraphicsFormatIdentity& identity) noexcept
{
    if (identity.namespaceCode || !identity.vendorAuthority.empty()) return nullptr;
    return find(identity.authority, identity.code);
}
} // namespace GraphicsFormatRegistry
