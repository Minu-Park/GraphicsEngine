# GenICam format coverage

Which of the published GenICam formats GraphicsEngine reads, and how the 2D view shows them. The arrangement of the
samples comes from [`GraphicsStandardChannels.h`](../../include/GraphicsEngine/frame/GraphicsStandardChannels.h), the
identities from [`GraphicsFormatRegistry.h`](../../include/GraphicsEngine/frame/GraphicsFormatRegistry.h) and
[its sources](../architecture/frame.md#registry-reference-snapshot). [Frame](../architecture/frame.md#images) describes
the data contract. This page does not say what a camera can deliver.

| Formats | Count |
| --- | ---: |
| Registered | 288 (276 PFNC, 12 GigE Vision) |
| Samples can be read through channels | 280 |
| Shown as an image from the original rows | 165 |
| Shown as an image through a copy | 91 |
| No image: several coordinates in one format, which belong to a Range or a point cloud | 24 |
| Samples cannot be read: arrangement not published, or deprecated | 8 |

## Rules

- A frame keeps the samples of every format, also of an unknown one, and never converts them. A format that the table does
  not describe needs declared channels, or its bytes stay without a meaning. An image of it has one channel that cannot be
  read.
- GigE Vision shares many codes with PFNC. The registry has only the formats that GigE Vision defines itself. For a shared
  one, a producer that reports the GigE Vision namespace sets `standardLayoutFormat` to the PFNC format with the same code.
- A compressed part has one channel, whatever format is reported for the decoded image.
- Hover, pixel labels and analysis read the original, whether the view shows it directly or through a copy.
  Only the colors on the screen come from the copy.
- The display and the analysis calculate with `double`. An integer of more than 53 bits is rounded there and nowhere else:
  hover, pixel labels and files have the stored number.
- `direct` holds for rows with padding or without. An image-continuous source whose rows do not begin at a byte, words of
  the other byte order, samples in planes and an image with missing samples are shown through a copy.
- The colors of YCbCr follow the name of the format: BT.601 with the full range for the plain names, and matrix and range
  of BT.601, BT.709 or BT.2020 for the others. `GraphicsImage::color` states what a name does not say.
  Only for a format without a standard name can both be missing; the status bar then marks the colors as assumed.
- A mosaic of 2x2 colors is interpolated. Others, with white or 4x4 cells, are shown as single numbers.
- Coordinates and confidence are shown as stored numbers. Neither the identity nor the image says what unit they have or
  which number means that a measurement is missing. A `RangeFrame` says that.
- Compressed JPEG images have a GenTL payload type and no entry here.

## Matrix

`Kind` is `I` image, `C` coordinate, `Q` confidence, `D` generic data or `X` deprecated. `Image` is `direct`, `copy` or
`—` as above. The columns `Samples`, `Stored as` and `Image` were generated from the code.
`GraphicsEngineSampleChannelTests` reads every described format against a second description of the published layouts.

`Candidate` marks formats that a manufacturer of a supported device names, as a help for planning and not as a proof that
a device delivers them: `B` Basler, `B?` a Basler color name whose exact identity is not confirmed, `F` the
Framegrabber plugin, `L` the list of the LMI GoPxL SDK. `ABC` marks the calibrated coordinate formats.

### PFNC identities (276)

| Standard ID | Name | Kind | Samples | Stored as | Image | Candidate |
| --- | --- | --- | --- | --- | --- | --- |
| `0x01010037` | `Mono1p` | I | mono | uint1, packed | direct | — |
| `0x010100C5` | `Confidence1p` | Q | confidence | uint1, packed | direct | — |
| `0x01020038` | `Mono2p` | I | mono | uint2, packed | copy | — |
| `0x01040039` | `Mono4p` | I | mono | uint4, packed | copy | — |
| `0x0104010D` | `BayerGR4p` | I | mosaic | uint4, packed | copy | — |
| `0x0104010E` | `BayerRG4p` | I | mosaic | uint4, packed | copy | — |
| `0x0104010F` | `BayerGB4p` | I | mosaic | uint4, packed | copy | — |
| `0x01040110` | `BayerBG4p` | I | mosaic | uint4, packed | copy | — |
| `0x01080001` | `Mono8` | I | mono | uint8 | direct | B/F/L |
| `0x01080002` | `Mono8s` | I | mono | int8 | copy | — |
| `0x01080008` | `BayerGR8` | I | mosaic | uint8 | direct | B/F/L |
| `0x01080009` | `BayerRG8` | I | mosaic | uint8 | direct | B/F/L |
| `0x0108000A` | `BayerGB8` | I | mosaic | uint8 | direct | B/F/L |
| `0x0108000B` | `BayerBG8` | I | mosaic | uint8 | direct | B/F/L |
| `0x01080067` | `SCF1WBWG8` | I | mosaic | uint8 | direct | — |
| `0x0108006E` | `SCF1WGWB8` | I | mosaic | uint8 | direct | — |
| `0x01080075` | `SCF1WGWR8` | I | mosaic | uint8 | direct | — |
| `0x0108007C` | `SCF1WRWG8` | I | mosaic | uint8 | direct | — |
| `0x010800AF` | `Coord3D_A8` | C | A | uint8 | direct | — |
| `0x010800B0` | `Coord3D_B8` | C | B | uint8 | direct | — |
| `0x010800B1` | `Coord3D_C8` | C | C | uint8 | direct | — |
| `0x010800C4` | `Confidence1` | Q | confidence | uint1 in bytes | copy | — |
| `0x010800C6` | `Confidence8` | Q | confidence | uint8 | direct | B |
| `0x010800C9` | `R8` | I | R | uint8 | direct | — |
| `0x010800CD` | `G8` | I | G | uint8 | direct | — |
| `0x010800D1` | `B8` | I | B | uint8 | direct | — |
| `0x01080116` | `Data8` | D | data | uint8 | direct | — |
| `0x01080117` | `Data8s` | D | data | int8 | copy | — |
| `0x010A0046` | `Mono10p` | I | mono | uint10, packed | direct | B/F/L |
| `0x010A0052` | `BayerBG10p` | I | mosaic | uint10, packed | direct | B/F/L |
| `0x010A0054` | `BayerGB10p` | I | mosaic | uint10, packed | direct | B/F/L |
| `0x010A0056` | `BayerGR10p` | I | mosaic | uint10, packed | direct | F/L |
| `0x010A0058` | `BayerRG10p` | I | mosaic | uint10, packed | direct | B/F/L |
| `0x010A0069` | `SCF1WBWG10p` | I | mosaic | uint10, packed | direct | — |
| `0x010A0070` | `SCF1WGWB10p` | I | mosaic | uint10, packed | direct | — |
| `0x010A0077` | `SCF1WGWR10p` | I | mosaic | uint10, packed | direct | — |
| `0x010A007E` | `SCF1WRWG10p` | I | mosaic | uint10, packed | direct | — |
| `0x010A00CA` | `R10_Deprecated` | X | — | — | — | — |
| `0x010A00CE` | `G10_Deprecated` | X | — | — | — | — |
| `0x010A00D2` | `B10_Deprecated` | X | — | — | — | — |
| `0x010A00D5` | `Coord3D_A10p` | C | A | uint10, packed | direct | — |
| `0x010A00D6` | `Coord3D_B10p` | C | B | uint10, packed | direct | — |
| `0x010A00D7` | `Coord3D_C10p` | C | C | uint10, packed | direct | — |
| `0x010C0047` | `Mono12p` | I | mono | uint12, packed | direct | B/F/L |
| `0x010C0053` | `BayerBG12p` | I | mosaic | uint12, packed | direct | B/F/L |
| `0x010C0055` | `BayerGB12p` | I | mosaic | uint12, packed | direct | B/F/L |
| `0x010C0057` | `BayerGR12p` | I | mosaic | uint12, packed | direct | F/L |
| `0x010C0059` | `BayerRG12p` | I | mosaic | uint12, packed | direct | B/F/L |
| `0x010C006B` | `SCF1WBWG12p` | I | mosaic | uint12, packed | direct | — |
| `0x010C0072` | `SCF1WGWB12p` | I | mosaic | uint12, packed | direct | — |
| `0x010C0079` | `SCF1WGWR12p` | I | mosaic | uint12, packed | direct | — |
| `0x010C0080` | `SCF1WRWG12p` | I | mosaic | uint12, packed | direct | — |
| `0x010C00CB` | `R12_Deprecated` | X | — | — | — | — |
| `0x010C00CF` | `G12_Deprecated` | X | — | — | — | — |
| `0x010C00D3` | `B12_Deprecated` | X | — | — | — | — |
| `0x010C00D8` | `Coord3D_A12p` | C | A | uint12, packed | direct | — |
| `0x010C00D9` | `Coord3D_B12p` | C | B | uint12, packed | direct | — |
| `0x010C00DA` | `Coord3D_C12p` | C | C | uint12, packed | direct | — |
| `0x010E0104` | `Mono14p` | I | mono | uint14, packed | direct | F |
| `0x010E0105` | `BayerGR14p` | I | mosaic | uint14, packed | direct | F |
| `0x010E0106` | `BayerRG14p` | I | mosaic | uint14, packed | direct | F |
| `0x010E0107` | `BayerGB14p` | I | mosaic | uint14, packed | direct | F |
| `0x010E0108` | `BayerBG14p` | I | mosaic | uint14, packed | direct | F |
| `0x01100003` | `Mono10` | I | mono | uint10 in 16-bit words | direct | B/L |
| `0x01100005` | `Mono12` | I | mono | uint12 in 16-bit words | direct | B/L |
| `0x01100007` | `Mono16` | I | mono | uint16 in 16-bit words | direct | B/F/L |
| `0x0110000C` | `BayerGR10` | I | mosaic | uint10 in 16-bit words | direct | L |
| `0x0110000D` | `BayerRG10` | I | mosaic | uint10 in 16-bit words | direct | B/L |
| `0x0110000E` | `BayerGB10` | I | mosaic | uint10 in 16-bit words | direct | B/L |
| `0x0110000F` | `BayerBG10` | I | mosaic | uint10 in 16-bit words | direct | B/L |
| `0x01100010` | `BayerGR12` | I | mosaic | uint12 in 16-bit words | direct | B/L |
| `0x01100011` | `BayerRG12` | I | mosaic | uint12 in 16-bit words | direct | B/L |
| `0x01100012` | `BayerGB12` | I | mosaic | uint12 in 16-bit words | direct | B/L |
| `0x01100013` | `BayerBG12` | I | mosaic | uint12 in 16-bit words | direct | B/L |
| `0x01100025` | `Mono14` | I | mono | uint14 in 16-bit words | direct | B/L |
| `0x0110002E` | `BayerGR16` | I | mosaic | uint16 in 16-bit words | direct | F/L |
| `0x0110002F` | `BayerRG16` | I | mosaic | uint16 in 16-bit words | direct | F/L |
| `0x01100030` | `BayerGB16` | I | mosaic | uint16 in 16-bit words | direct | F/L |
| `0x01100031` | `BayerBG16` | I | mosaic | uint16 in 16-bit words | direct | F/L |
| `0x01100068` | `SCF1WBWG10` | I | mosaic | uint10 in 16-bit words | direct | — |
| `0x0110006A` | `SCF1WBWG12` | I | mosaic | uint12 in 16-bit words | direct | — |
| `0x0110006C` | `SCF1WBWG14` | I | mosaic | uint14 in 16-bit words | direct | — |
| `0x0110006D` | `SCF1WBWG16` | I | mosaic | uint16 in 16-bit words | direct | — |
| `0x0110006F` | `SCF1WGWB10` | I | mosaic | uint10 in 16-bit words | direct | — |
| `0x01100071` | `SCF1WGWB12` | I | mosaic | uint12 in 16-bit words | direct | — |
| `0x01100073` | `SCF1WGWB14` | I | mosaic | uint14 in 16-bit words | direct | — |
| `0x01100074` | `SCF1WGWB16` | I | mosaic | uint16 in 16-bit words | direct | — |
| `0x01100076` | `SCF1WGWR10` | I | mosaic | uint10 in 16-bit words | direct | — |
| `0x01100078` | `SCF1WGWR12` | I | mosaic | uint12 in 16-bit words | direct | — |
| `0x0110007A` | `SCF1WGWR14` | I | mosaic | uint14 in 16-bit words | direct | — |
| `0x0110007B` | `SCF1WGWR16` | I | mosaic | uint16 in 16-bit words | direct | — |
| `0x0110007D` | `SCF1WRWG10` | I | mosaic | uint10 in 16-bit words | direct | — |
| `0x0110007F` | `SCF1WRWG12` | I | mosaic | uint12 in 16-bit words | direct | — |
| `0x01100081` | `SCF1WRWG14` | I | mosaic | uint14 in 16-bit words | direct | — |
| `0x01100082` | `SCF1WRWG16` | I | mosaic | uint16 in 16-bit words | direct | — |
| `0x011000B6` | `Coord3D_A16` | C | A | uint16 in 16-bit words | direct | — |
| `0x011000B7` | `Coord3D_B16` | C | B | uint16 in 16-bit words | direct | — |
| `0x011000B8` | `Coord3D_C16` | C | C | uint16 in 16-bit words | direct | B |
| `0x011000C7` | `Confidence16` | Q | confidence | uint16 in 16-bit words | direct | B |
| `0x011000CC` | `R16` | I | R | uint16 in 16-bit words | direct | — |
| `0x011000D0` | `G16` | I | G | uint16 in 16-bit words | direct | — |
| `0x011000D4` | `B16` | I | B | uint16 in 16-bit words | direct | — |
| `0x01100109` | `BayerGR14` | I | mosaic | uint14 in 16-bit words | direct | — |
| `0x0110010A` | `BayerRG14` | I | mosaic | uint14 in 16-bit words | direct | — |
| `0x0110010B` | `BayerGB14` | I | mosaic | uint14 in 16-bit words | direct | — |
| `0x0110010C` | `BayerBG14` | I | mosaic | uint14 in 16-bit words | direct | — |
| `0x01100118` | `Data16` | D | data | uint16 in 16-bit words | direct | — |
| `0x01100119` | `Data16s` | D | data | int16 in 16-bit words | copy | — |
| `0x01100120` | `R10` | I | R | uint10 in 16-bit words | direct | — |
| `0x01100121` | `R12` | I | R | uint12 in 16-bit words | direct | — |
| `0x01100122` | `G10` | I | G | uint10 in 16-bit words | direct | — |
| `0x01100123` | `G12` | I | G | uint12 in 16-bit words | direct | — |
| `0x01100124` | `B10` | I | B | uint10 in 16-bit words | direct | — |
| `0x01100125` | `B12` | I | B | uint12 in 16-bit words | direct | — |
| `0x012000BD` | `Coord3D_A32f` | C | A | float32 in 32-bit words | direct | — |
| `0x012000BE` | `Coord3D_B32f` | C | B | float32 in 32-bit words | direct | — |
| `0x012000BF` | `Coord3D_C32f` | C | C | float32 in 32-bit words | direct | — |
| `0x012000C8` | `Confidence32f` | Q | confidence | float32 in 32-bit words | direct | — |
| `0x01200111` | `Mono32` | I | mono | uint32 in 32-bit words | direct | — |
| `0x0120011A` | `Data32` | D | data | uint32 in 32-bit words | direct | — |
| `0x0120011B` | `Data32s` | D | data | int32 in 32-bit words | direct | — |
| `0x0120011C` | `Data32f` | D | data | float32 in 32-bit words | direct | — |
| `0x0120012F` | `Mono32f` | I | mono | float32 in 32-bit words | direct | — |
| `0x0140011D` | `Data64` | D | data | uint64 in 64-bit words | copy | — |
| `0x0140011E` | `Data64s` | D | data | int64 in 64-bit words | copy | — |
| `0x0140011F` | `Data64f` | D | data | float64 in 64-bit words | direct | — |
| `0x01400126` | `Coord3D_A64f` | C | A | float64 in 64-bit words | direct | — |
| `0x01400127` | `Coord3D_B64f` | C | B | float64 in 64-bit words | direct | — |
| `0x01400128` | `Coord3D_C64f` | C | C | float64 in 64-bit words | direct | — |
| `0x020C001E` | `YUV411_8_UYYVYY` | I | Cb Y Cr | uint8 | copy | L |
| `0x020C003C` | `YCbCr411_8_CbYYCrYY` | I | Cb Y Cr | uint8 | copy | L |
| `0x020C003F` | `YCbCr601_411_8_CbYYCrYY` | I | Cb Y Cr | uint8 | copy | L |
| `0x020C0042` | `YCbCr709_411_8_CbYYCrYY` | I | Cb Y Cr | uint8 | copy | L |
| `0x020C005A` | `YCbCr411_8` | I | Y Cb Cr | uint8 | copy | B/L |
| `0x020C00F9` | `YCbCr2020_411_8_CbYYCrYY` | I | Cb Y Cr | uint8 | copy | — |
| `0x020C0112` | `YCbCr420_8_YY_CbCr_Semiplanar` | I | Y Cb Cr | uint8, 2 planes | copy | B |
| `0x020C0114` | `YCbCr420_8_YY_CrCb_Semiplanar` | I | Y Cr Cb | uint8, 2 planes | copy | — |
| `0x0210001F` | `YUV422_8_UYVY` | I | Cb Y Cr | uint8 | direct | B?/L |
| `0x02100032` | `YUV422_8` | I | Y Cb Cr | uint8 | direct | B?/L |
| `0x02100035` | `RGB565p` | I | R G B | uint5 (5-6-5), packed | copy | — |
| `0x02100036` | `BGR565p` | I | B G R | uint5 (5-6-5), packed | copy | — |
| `0x0210003B` | `YCbCr422_8` | I | Y Cb Cr | uint8 | direct | B/L |
| `0x0210003E` | `YCbCr601_422_8` | I | Y Cb Cr | uint8 | copy | L |
| `0x02100041` | `YCbCr709_422_8` | I | Y Cb Cr | uint8 | copy | L |
| `0x02100043` | `YCbCr422_8_CbYCrY` | I | Cb Y Cr | uint8 | direct | L |
| `0x02100044` | `YCbCr601_422_8_CbYCrY` | I | Cb Y Cr | uint8 | copy | L |
| `0x02100045` | `YCbCr709_422_8_CbYCrY` | I | Cb Y Cr | uint8 | copy | L |
| `0x021000A5` | `BiColorRGBG8` | I | R G B | uint8 | direct | B/F |
| `0x021000A6` | `BiColorBGRG8` | I | B G R | uint8 | direct | B/F |
| `0x021000B4` | `Coord3D_AC8` | C | A C | uint8 | — | — |
| `0x021000B5` | `Coord3D_AC8_Planar` | C | A C | uint8, 2 planes | — | — |
| `0x021000FA` | `YCbCr2020_422_8` | I | Y Cb Cr | uint8 | copy | — |
| `0x021000FB` | `YCbCr2020_422_8_CbYCrY` | I | Cb Y Cr | uint8 | copy | — |
| `0x02100113` | `YCbCr422_8_YY_CbCr_Semiplanar` | I | Y Cb Cr | uint8, 2 planes | copy | — |
| `0x02100115` | `YCbCr422_8_YY_CrCb_Semiplanar` | I | Y Cr Cb | uint8, 2 planes | copy | — |
| `0x02140087` | `YCbCr422_10p` | I | Y Cb Cr | uint10, packed | copy | — |
| `0x0214008E` | `YCbCr601_422_10p` | I | Y Cb Cr | uint10, packed | copy | — |
| `0x02140096` | `YCbCr709_422_10p` | I | Y Cb Cr | uint10, packed | copy | — |
| `0x0214009A` | `YCbCr422_10p_CbYCrY` | I | Cb Y Cr | uint10, packed | copy | — |
| `0x0214009E` | `YCbCr601_422_10p_CbYCrY` | I | Cb Y Cr | uint10, packed | copy | — |
| `0x021400A2` | `YCbCr709_422_10p_CbYCrY` | I | Cb Y Cr | uint10, packed | copy | — |
| `0x021400A8` | `BiColorRGBG10p` | I | R G B | uint10, packed | direct | F |
| `0x021400AA` | `BiColorBGRG10p` | I | B G R | uint10, packed | direct | F |
| `0x021400F0` | `Coord3D_AC10p` | C | A C | uint10, packed | — | — |
| `0x021400F1` | `Coord3D_AC10p_Planar` | C | A C | uint10, packed, 2 planes | — | — |
| `0x021400FE` | `YCbCr2020_422_10p` | I | Y Cb Cr | uint10, packed | copy | — |
| `0x021400FF` | `YCbCr2020_422_10p_CbYCrY` | I | Cb Y Cr | uint10, packed | copy | — |
| `0x02180014` | `RGB8` | I | R G B | uint8 | direct | B/F/L |
| `0x02180015` | `BGR8` | I | B G R | uint8 | direct | B/F/L |
| `0x02180020` | `YUV8_UYV` | I | Cb Y Cr | uint8 | copy | L |
| `0x02180021` | `RGB8_Planar` | I | R G B | uint8, 3 planes | copy | — |
| `0x0218003A` | `YCbCr8_CbYCr` | I | Cb Y Cr | uint8 | copy | L |
| `0x0218003D` | `YCbCr601_8_CbYCr` | I | Cb Y Cr | uint8 | copy | L |
| `0x02180040` | `YCbCr709_8_CbYCr` | I | Cb Y Cr | uint8 | copy | L |
| `0x0218005B` | `YCbCr8` | I | Y Cb Cr | uint8 | copy | L |
| `0x02180088` | `YCbCr422_12p` | I | Y Cb Cr | uint12, packed | copy | — |
| `0x02180090` | `YCbCr601_422_12p` | I | Y Cb Cr | uint12, packed | copy | — |
| `0x02180098` | `YCbCr709_422_12p` | I | Y Cb Cr | uint12, packed | copy | — |
| `0x0218009C` | `YCbCr422_12p_CbYCrY` | I | Cb Y Cr | uint12, packed | copy | — |
| `0x021800A0` | `YCbCr601_422_12p_CbYCrY` | I | Cb Y Cr | uint12, packed | copy | — |
| `0x021800A4` | `YCbCr709_422_12p_CbYCrY` | I | Cb Y Cr | uint12, packed | copy | — |
| `0x021800AC` | `BiColorRGBG12p` | I | R G B | uint12, packed | direct | F |
| `0x021800AE` | `BiColorBGRG12p` | I | B G R | uint12, packed | direct | F |
| `0x021800B2` | `Coord3D_ABC8` | C | A B C | uint8 | — | — |
| `0x021800B3` | `Coord3D_ABC8_Planar` | C | A B C | uint8, 3 planes | — | — |
| `0x021800F2` | `Coord3D_AC12p` | C | A C | uint12, packed | — | — |
| `0x021800F3` | `Coord3D_AC12p_Planar` | C | A C | uint12, packed, 2 planes | — | — |
| `0x021800F4` | `YCbCr2020_8_CbYCr` | I | Cb Y Cr | uint8 | copy | — |
| `0x02180102` | `YCbCr2020_422_12p` | I | Y Cb Cr | uint12, packed | copy | — |
| `0x02180103` | `YCbCr2020_422_12p_CbYCrY` | I | Cb Y Cr | uint12, packed | copy | — |
| `0x021E0048` | `BGR10p` | I | B G R | uint10, packed | direct | F |
| `0x021E005C` | `RGB10p` | I | R G B | uint10, packed | direct | F |
| `0x021E0084` | `YCbCr10p_CbYCr` | I | Cb Y Cr | uint10, packed | copy | — |
| `0x021E008A` | `YCbCr601_10p_CbYCr` | I | Cb Y Cr | uint10, packed | copy | — |
| `0x021E0092` | `YCbCr709_10p_CbYCr` | I | Cb Y Cr | uint10, packed | copy | — |
| `0x021E00DB` | `Coord3D_ABC10p` | C | A B C | uint10, packed | — | — |
| `0x021E00DC` | `Coord3D_ABC10p_Planar` | C | A B C | uint10, packed, 3 planes | — | — |
| `0x021E00F6` | `YCbCr2020_10p_CbYCr` | I | Cb Y Cr | uint10, packed | copy | — |
| `0x02200016` | `RGBa8` | I | R G B alpha | uint8 | direct | B/F/L |
| `0x02200017` | `BGRa8` | I | B G R alpha | uint8 | direct | F/L |
| `0x0220001D` | `RGB10p32` | I | R G B | uint10, packed | copy | — |
| `0x02200065` | `YCbCr422_10` | I | Y Cb Cr | uint10 in 16-bit words | copy | — |
| `0x02200066` | `YCbCr422_12` | I | Y Cb Cr | uint12 in 16-bit words | copy | — |
| `0x0220008D` | `YCbCr601_422_10` | I | Y Cb Cr | uint10 in 16-bit words | copy | — |
| `0x0220008F` | `YCbCr601_422_12` | I | Y Cb Cr | uint12 in 16-bit words | copy | — |
| `0x02200095` | `YCbCr709_422_10` | I | Y Cb Cr | uint10 in 16-bit words | copy | — |
| `0x02200097` | `YCbCr709_422_12` | I | Y Cb Cr | uint12 in 16-bit words | copy | — |
| `0x02200099` | `YCbCr422_10_CbYCrY` | I | Cb Y Cr | uint10 in 16-bit words | copy | — |
| `0x0220009B` | `YCbCr422_12_CbYCrY` | I | Cb Y Cr | uint12 in 16-bit words | copy | — |
| `0x0220009D` | `YCbCr601_422_10_CbYCrY` | I | Cb Y Cr | uint10 in 16-bit words | copy | — |
| `0x0220009F` | `YCbCr601_422_12_CbYCrY` | I | Cb Y Cr | uint12 in 16-bit words | copy | — |
| `0x022000A1` | `YCbCr709_422_10_CbYCrY` | I | Cb Y Cr | uint10 in 16-bit words | copy | — |
| `0x022000A3` | `YCbCr709_422_12_CbYCrY` | I | Cb Y Cr | uint12 in 16-bit words | copy | — |
| `0x022000A7` | `BiColorRGBG10` | I | R G B | uint10 in 16-bit words | direct | — |
| `0x022000A9` | `BiColorBGRG10` | I | B G R | uint10 in 16-bit words | direct | B |
| `0x022000AB` | `BiColorRGBG12` | I | R G B | uint12 in 16-bit words | direct | — |
| `0x022000AD` | `BiColorBGRG12` | I | B G R | uint12 in 16-bit words | direct | B |
| `0x022000BB` | `Coord3D_AC16` | C | A C | uint16 in 16-bit words | — | — |
| `0x022000BC` | `Coord3D_AC16_Planar` | C | A C | uint16 in 16-bit words, 2 planes | — | — |
| `0x022000FC` | `YCbCr2020_422_10` | I | Y Cb Cr | uint10 in 16-bit words | copy | — |
| `0x022000FD` | `YCbCr2020_422_10_CbYCrY` | I | Cb Y Cr | uint10 in 16-bit words | copy | — |
| `0x02200100` | `YCbCr2020_422_12` | I | Y Cb Cr | uint12 in 16-bit words | copy | — |
| `0x02200101` | `YCbCr2020_422_12_CbYCrY` | I | Cb Y Cr | uint12 in 16-bit words | copy | — |
| `0x0220012D` | `RGB8a32` | I | R G B | uint8 | direct | — |
| `0x0220012E` | `BGR8a32` | I | B G R | uint8 | direct | — |
| `0x02240049` | `BGR12p` | I | B G R | uint12, packed | direct | F |
| `0x0224005D` | `RGB12p` | I | R G B | uint12, packed | direct | F |
| `0x02240086` | `YCbCr12p_CbYCr` | I | Cb Y Cr | uint12, packed | copy | — |
| `0x0224008C` | `YCbCr601_12p_CbYCr` | I | Cb Y Cr | uint12, packed | copy | — |
| `0x02240094` | `YCbCr709_12p_CbYCr` | I | Cb Y Cr | uint12, packed | copy | — |
| `0x022400DE` | `Coord3D_ABC12p` | C | A B C | uint12, packed | — | — |
| `0x022400DF` | `Coord3D_ABC12p_Planar` | C | A B C | uint12, packed, 3 planes | — | — |
| `0x022400F8` | `YCbCr2020_12p_CbYCr` | I | Cb Y Cr | uint12, packed | copy | — |
| `0x0228004D` | `BGRa10p` | I | B G R alpha | uint10, packed | direct | — |
| `0x02280060` | `RGBa10p` | I | R G B alpha | uint10, packed | direct | — |
| `0x02300018` | `RGB10` | I | R G B | uint10 in 16-bit words | direct | B/F/L |
| `0x02300019` | `BGR10` | I | B G R | uint10 in 16-bit words | direct | L |
| `0x0230001A` | `RGB12` | I | R G B | uint12 in 16-bit words | direct | B/F/L |
| `0x0230001B` | `BGR12` | I | B G R | uint12 in 16-bit words | direct | L |
| `0x02300022` | `RGB10_Planar` | I | R G B | uint10 in 16-bit words, 3 planes | copy | — |
| `0x02300023` | `RGB12_Planar` | I | R G B | uint12 in 16-bit words, 3 planes | copy | — |
| `0x02300024` | `RGB16_Planar` | I | R G B | uint16 in 16-bit words, 3 planes | copy | — |
| `0x02300033` | `RGB16` | I | R G B | uint16 in 16-bit words | direct | F/L |
| `0x0230004A` | `BGR14` | I | B G R | uint14 in 16-bit words | direct | L |
| `0x0230004B` | `BGR16` | I | B G R | uint16 in 16-bit words | direct | F/L |
| `0x0230004F` | `BGRa12p` | I | B G R alpha | uint12, packed | direct | — |
| `0x0230005E` | `RGB14` | I | R G B | uint14 in 16-bit words | direct | F/L |
| `0x02300062` | `RGBa12p` | I | R G B alpha | uint12, packed | direct | — |
| `0x02300083` | `YCbCr10_CbYCr` | I | Cb Y Cr | uint10 in 16-bit words | copy | — |
| `0x02300085` | `YCbCr12_CbYCr` | I | Cb Y Cr | uint12 in 16-bit words | copy | — |
| `0x02300089` | `YCbCr601_10_CbYCr` | I | Cb Y Cr | uint10 in 16-bit words | copy | — |
| `0x0230008B` | `YCbCr601_12_CbYCr` | I | Cb Y Cr | uint12 in 16-bit words | copy | — |
| `0x02300091` | `YCbCr709_10_CbYCr` | I | Cb Y Cr | uint10 in 16-bit words | copy | — |
| `0x02300093` | `YCbCr709_12_CbYCr` | I | Cb Y Cr | uint12 in 16-bit words | copy | — |
| `0x023000B9` | `Coord3D_ABC16` | C | A B C | uint16 in 16-bit words | — | — |
| `0x023000BA` | `Coord3D_ABC16_Planar` | C | A B C | uint16 in 16-bit words, 3 planes | — | — |
| `0x023000F5` | `YCbCr2020_10_CbYCr` | I | Cb Y Cr | uint10 in 16-bit words | copy | — |
| `0x023000F7` | `YCbCr2020_12_CbYCr` | I | Cb Y Cr | uint12 in 16-bit words | copy | — |
| `0x0240004C` | `BGRa10` | I | B G R alpha | uint10 in 16-bit words | direct | L |
| `0x0240004E` | `BGRa12` | I | B G R alpha | uint12 in 16-bit words | direct | L |
| `0x02400050` | `BGRa14` | I | B G R alpha | uint14 in 16-bit words | direct | L |
| `0x02400051` | `BGRa16` | I | B G R alpha | uint16 in 16-bit words | direct | L |
| `0x0240005F` | `RGBa10` | I | R G B alpha | uint10 in 16-bit words | direct | L |
| `0x02400061` | `RGBa12` | I | R G B alpha | uint12 in 16-bit words | direct | L |
| `0x02400063` | `RGBa14` | I | R G B alpha | uint14 in 16-bit words | direct | L |
| `0x02400064` | `RGBa16` | I | R G B alpha | uint16 in 16-bit words | direct | L |
| `0x024000C2` | `Coord3D_AC32f` | C | A C | float32 in 32-bit words | — | — |
| `0x024000C3` | `Coord3D_AC32f_Planar` | C | A C | float32 in 32-bit words, 2 planes | — | — |
| `0x026000C0` | `Coord3D_ABC32f` | C | A B C | float32 in 32-bit words | — | B |
| `0x026000C1` | `Coord3D_ABC32f_Planar` | C | A B C | float32 in 32-bit words, 3 planes | — | B |
| `0x02600130` | `RGB32f` | I | R G B | float32 in 32-bit words | copy | — |
| `0x02600131` | `BGR32f` | I | B G R | float32 in 32-bit words | copy | — |
| `0x0280012B` | `Coord3D_AC64f` | C | A C | float64 in 64-bit words | — | — |
| `0x0280012C` | `Coord3D_AC64f_Planar` | C | A C | float64 in 64-bit words, 2 planes | — | — |
| `0x02C00129` | `Coord3D_ABC64f` | C | A B C | float64 in 64-bit words | — | — |
| `0x02C0012A` | `Coord3D_ABC64f_Planar` | C | A B C | float64 in 64-bit words, 3 planes | — | — |

### GigE Vision 2.0 identities (12)

| Standard ID | Name | Kind | Samples | Stored as | Image | Candidate |
| --- | --- | --- | --- | --- | --- | --- |
| `0x010C0004` | `Mono10Packed` | I | mono | uint10, pairs in 3 bytes | direct | B |
| `0x010C0006` | `Mono12Packed` | I | mono | uint12, pairs in 3 bytes | direct | B/L |
| `0x010C0026` | `BayerGR10Packed` | I | mosaic | uint10, pairs in 3 bytes | direct | — |
| `0x010C0027` | `BayerRG10Packed` | I | mosaic | uint10, pairs in 3 bytes | direct | B |
| `0x010C0028` | `BayerGB10Packed` | I | mosaic | uint10, pairs in 3 bytes | direct | — |
| `0x010C0029` | `BayerBG10Packed` | I | mosaic | uint10, pairs in 3 bytes | direct | B |
| `0x010C002A` | `BayerGR12Packed` | I | mosaic | uint12, pairs in 3 bytes | direct | B/L |
| `0x010C002B` | `BayerRG12Packed` | I | mosaic | uint12, pairs in 3 bytes | direct | B/L |
| `0x010C002C` | `BayerGB12Packed` | I | mosaic | uint12, pairs in 3 bytes | direct | B/L |
| `0x010C002D` | `BayerBG12Packed` | I | mosaic | uint12, pairs in 3 bytes | direct | B/L |
| `0x0220001C` | `RGB10V1Packed` | I | — | — | — | — |
| `0x02240034` | `RGB12V1Packed` | I | — | — | — | — |

## Manufacturers

| Producer | Published or reported data |
| --- | --- |
| Basler Camera | [Area and line cameras](https://docs.baslerweb.com/pixel-format): Mono, Bayer, RGB, BGR, BiColor and generic YCbCr 4:2:2. [blaze](https://docs.baslerweb.com/pixel-format-(blaze)): Mono16 intensity, `Coord3D_C16`, `Coord3D_ABC32f`, `Confidence16`. [stereo ace](https://docs.baslerweb.com/pixel-format-(stereo-ace)) and [stereo mini](https://docs.baslerweb.com/pixel-format-(stereo-mini)): intensity, disparity, confidence. [rc_cube](https://docs.baslerweb.com/stereovisard/rc_cube/pdf/rc_cube_manual_en.pdf#page=396): `YCbCr411_8`. [dart E](https://docs.baslerweb.com/pixel-format-(dart-e)): YCbCr 4:2:0 in two planes. The [disparity error](https://docs.baslerweb.com/stereovisard/rc_cube/en/gigevision#provided-image-streams) (`0x81080001`) is a Basler code without a standard identity; its producer declares the channel. |
| Basler Framegrabber | The [CXP area](https://docs.baslerweb.com/pdf/cxp12-ic-2c/Acq_SingleCXP12Area_fglib.pdf#page=101) and [line](https://ja.docs.baslerweb.com/frame-grabbers/pdf/if-cxp12-p/Acq_PentaCXP12Line_fglib.pdf#page=117) applets list 38 and 24 output formats. RGB and BGR with 14 bits in 42 are a vendor arrangement with declared channels, not a standard identity. The label of an applet does not say the byte order, matrix or range of YUV. |
| Heliotis C4 | The [H8](https://www.heliotis.com/en/h8/) delivers height as host arrays of `uint16` or `double`. They are samples of a Range, not a standard format. |
| LMI Gocator | [GoPxL](https://em.lmi3d.com/manuals/gopxl/gopxl-1.0/G5/Content/WebInterface/Acquire/DataViewer/IntensityOutput.htm) documents 8-bit intensity; its SDK lists 74 standard identities as candidates. The combined height, intensity and stamp image of its GenTL producer is not a color image. |
| OneGen and other GenTL sources | Every identity above, and vendor identities with declared channels. |
