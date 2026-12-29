# GenICam format coverage

This is the SDK-user inventory of the frozen standard identifiers and the GE
interpretation available for each. It complements the authoritative data contract
in [frame](../architecture/frame.md#registry-reference-snapshot), not the
producer's camera capability catalog. The current transport-independent GF model
retains a declared original and its actual bytes even when GE does not have an
interpretation. A registry hit, a compatible image alias, an explicitly derived
presentation and physical acquisition acceptance are different facts.

## Snapshot and counts

Source baseline GE `8c9129ce1f8d5cfbd354d22d5c4e50915d84de0d` (including
the accepted generic YCbCr411, YCbCr420, qualified Cartesian ABC32f and
BGRX32 projections), plus the separate qualified 8-bit generic/BT.601/709
YCbCr RGB presentations, the explicit vendor DisparityError content role and
the qualified RGB10p32 derived view, plus the three remaining generic
semiplanar orders, standalone Confidence32f view and three explicitly reported
coordinate code views, plus the standalone explicitly reported C32f diagnostic.
The [official value list](https://www.emva.org/wp-content/uploads/GenICamPixelFormatValues.pdf)
(2026-05-13) and [PFNC.h](https://www.emva.org/wp-content/uploads/PFNC.h)
(generated 2026-08-31) match the pinned SHA-256 digests in the frame contract.
The extracted 288 authority/name/number facts match
[GraphicsFormatRegistry.h](../../include/GraphicsEngine/frame/GraphicsFormatRegistry.h)
exactly, including the 276 PFNC macros after excluding its three non-format
masks. [PFNC 2.5](https://www.emva.org/wp-content/uploads/GenICam_PFNC_2_5.pdf)
(2026-11-04) establishes the component semantics. The matrix uses the published
names and numbers, not a separately invented format schema.

| Coverage | Count of distinct identities |
| --- | ---: |
| Registry recognition | 288 (276 PFNC, 12 GigE Vision) |
| Active imaging / coordinate / confidence | 272 |
| Exact native raster alias only | 78 |
| Exact raster alias and separate qualified derived layout | 17 |
| Derived raster only | 33 |
| Exact Range Z alias and separate qualified raster diagnostic | 1 |
| Derived calibrated Cartesian Range only | 2 |
| Active identities with no independent standardized GE interpretation established | 141 |
| Non-imaging generic data / deprecated identifiers | 10 / 6 |

Thus there are **95** raster alias IDs (85 PFNC + 10 GigE Vision) and **51**
derived raster IDs, with 17 IDs in both sets because their byte-strided and
continuous layouts can have different interpretations or an explicit
separate three-channel derived view remains available. The distinct raster union is
129. The same C32f ID also has the exact Range Z alias, so add only the two
other derived organized Range IDs (do not count C32f twice). This makes
**131 of 272 active IDs with at least one specific implemented
interpretation**, including ten generic/BT.601/709 RGB presentation-only IDs
without an original-code readout. This is not complete PFNC
support, all-layout conformance, performance or physical model certification.

## How to use the matrix

Use the exact reported authority and identity. A separately documented canonical
layout may qualify an actual reported vendor layout; do not infer equivalence
from the numeric value, vendor label or effective bits per pixel. Producers
can retain the source through `GraphicsFrameBuilder::addSourceComponent`.
The existing public `graphicsSourceCanAliasImage` / `graphicsSourceCanAliasRangeZ`
queries and `addSourceImageView` / `addSourceRangeView` consume the exact
declared layout contract, not a format capability boolean. See
[GraphicsSourceView.h](../../include/GraphicsEngine/frame/GraphicsSourceView.h)
and [frame](../architecture/frame.md). An alias shares original storage; a
derived image or Range has its own representation and `derivedFromSources` provenance.
Its display codes or colors do not replace the original. General GFD load and
Live ingress do not automatically convert every original.

The exact alias column describes the current supported byte-strided image
layout, not arbitrary storage sharing. `byte` is byte-oriented; `LE`
requires the actual little-endian word layout; `low-word LE` uses low bits of
a little-endian word; `native` requires the reported native word order
(binary32 for Float32); `LSB` is the compatible LSB-packed line layout;
`GEV-pair` is the legacy grouped two-sample layout, not PFNC continuous
packing. Alignment, actual readable data, declared grid and original
storage still have to qualify. Explicitly incompatible or unreported
required metadata must not be guessed. The Range Z alias additionally needs
the actual dense native Float32 source and separately supplied Range geometry,
calibration and validity; the identifier alone is not a physical unit.

The derived column describes the current explicit CPU interpretation, not a
public decoder enum: `L` = qualified line-padded raster, `C` = complete
explicitly LSB-first image-continuous sequence, `P` = three matching ordered
R/G/B planes, `S` = exact ordered two-plane 4:2:0 semiplanar declaration,
`ABC` = qualified explicitly calibrated native Cartesian Range (interleaved
A/B/C or three matching ordered individual Float32 coordinate planes).
Its exact source-local SFNC identity-calibration requirements are described
in [frame](../architecture/frame.md). Packed derived layouts retain the specifically described LSB
order. Word planar inputs and 16-bit diagnostic originals require the
reported little-endian order. `role` requires explicit Range or Disparity
for C16. Only defined unpacked Confidence1 numeric codes become a measured
Binary value. Low-bit mono display follows the existing bit window rather
than changing the measured value. Applicable explicitly reported same-grid
coverage remains separate from numeric validity, including measured zero.
See [image](image.md) and the
[internal decoder declarations](../../src/data/GraphicsCpuUnpack.h).

### Evidence legend

Every row is a recognized exact authority/ID. The kind column is `I` image,
`C` coordinate, `Q` confidence, `D` generic data, `X` deprecated.
`—` in an interpretation column means no independent standardized GE
interpretation was established at this baseline; existing producer-authored
typed views can still be valid. The evidence columns refer to normal positive
fixture **coverage in source**, not test execution of every row in this
documentation change. No full native suite, CI, live camera, worker, GPU framebuffer,
formal standards certification or physical acquisition was run for this matrix.

- Value `V`: independent exact original-code/value assertion through the compatible
  view. `V+H`: also explicit full/compact readout or hover evidence for at least
  one stated interpretation of that identity. `Z`: original Float32 Z and
  independent Range scale/offset/mask tested; no inferred calibration.
  `XYZ+H`: exact native XYZ and physical unit, independent source/derived
  provenance and full physical-coordinate Range hover. `RGB`: original
  code bytes are retained, and separately derived full-scale RGB values
  and presentation hover are tested. This does not claim direct Y/Cb/Cr
  code readout or a lossless color transform.
- Render `2D`: per-ID ordinary raster/presentation or comparison against
  an independently authored corresponding typed view. Bayer and BiColor
  interpolate display colors, not new measured components. Generic 4:2:2
  hover reports original Y and associated shared chroma codes separately
  from derived RGB. `Range*`: existing typed Range consumer; the dedicated
  Z fixture establishes its values/metadata and typed publication rather
  than a separate physical GPU rendering test. `Range+`: exact native
  coordinate hover and actual CPU point-cloud/surface construction; no
  native GPU framebuffer or hardware claim.
- GFD `T`: normal per-ID original + typed/derived representation roundtrip
  fixture, including applicable bytes and relationship; `P`: the named
  identifier is retained as an ordered plane of a tested planar parent,
  not an independently interpreted image; `R`: an ordinary complete original
  survives GFD raw-only without an interpreted view; `?`: no per-ID ordinary
  GFD conformance fixture established by this inventory. This does not
  make that original non-representable in GF.
- Open `A`: qualified direct raster **can** use the existing single-original
  explicit GFD Open path, but this audit found no dedicated raw-only Open
  fixture for that ID. `A+`: such a fixture exists. `D+`: the stated
  derived layout has a dedicated ordinary GFD Open fixture (file service
  or Viewer). `D`: explicit CPU-derived view exists, but raw-only Open now
  uses the exact native alias in preference when qualified. `R+`: normal raw-only Open preserves the original without
  substituting a different color interpretation. A dash does not prohibit opening a file that already holds
  a producer-authored typed view. Explicit raw-only Open applies only to
  the supported single-component, otherwise unpresented source; generic
  GFD decode and Live do not automatically create the view.
- Priority `B`: explicit model/product-listed Basler name (or unambiguous
  published standard label); `B?`: documented legacy color family but
  exact report/colorimetry still requires confirmation; `F`: existing
  Framegrabber adapter's conditional canonical candidate; `L`: numeric
  standard candidate listed in the accepted GoPxL SDK enum, not evidence
  of a sensor's actual output. No flag means no specific vendor candidate
  checked here, not proof of incompatibility. These are planning flags,
  not another source of format identity authority.

### Ordinary fixture references

The selectors below are the evidence keys in the table. They refer to
existing normal data rows; their full executables contain other tests and
must not be inferred to have run from this inventory.

| Key | Exact fixture(s) and scope |
| --- | --- |
| A | [GraphicsSceneFileLoaderTests.cpp](../../tests/GraphicsSceneFileLoaderTests.cpp), `standardImageAliasesKeepCodesAndExistingDecode`: 88 explicit standard IDs, including [high-depth cases](../../tests/GraphicsStandardHighDepthColorFixture.h); independent code samples, ordinary raster parity and original/alias GFD roundtrip. High-depth color adds full-channel hover/analysis assertions. |
| W | `standardWideMonoAliasesKeepOriginalValues`, [wide Mono fixture](../../tests/GraphicsStandardWideMonoSourceFixture.h): UInt32 and Float32 original values, precise hover, raster and GFD. |
| Y | `standardYcbcr422AliasesKeepOriginalValues`, [YCbCr fixture](../../tests/GraphicsStandardYcbcr422SourceFixture.h): both exact generic full-scale orders, original shared chroma, raster and GFD. |
| Y411 | `standardYcbcr411GfdKeepsSharedChroma`: both exact generic 4:1:1 orders, complete four-column line groups, actual direct CPU projection and GFD Open service, shared chroma associations, exact original bytes and coverage, typed reopen and relocated record. |
| Y411-limit | `standardYcbcr411OtherColorimetryStaysDistinct`: original complete BT.601 and BT.709 4:1:1 inputs retain exact identity and bytes and open a distinct derived RGB (not generic 422). |
| YRGB | `standardYcbcrGfdDerivesDistinctRgbPresentation`: all ten SDK-enumerated generic/BT.601/709 444 and limited 422/411 identities, complete groups and separate byte orders, exact original/padding/coverage and distinct full-scale RGB vectors (PFNC §8.2.1 and equations 5/9), normal GFD Open/typed reopen and relocated frame record. RGB hover is derived; original color-code hover remains separate work. |
| Y420 | `dartESemiplanarGfdProjectsOriginalColorCodes`, `--standard-ycbcr420` and [semiplanar fixture](../../tests/GraphicsStandardYcbcr420SourceFixture.h): PFNC 2.5 §§7.2,9.1; complete two-plane dense/padded source, derived 4:2:2 shared chroma, RGB/readout and normal GFD Open/roundtrip. No Live or direct alias claim. |
| YS | `standardYcbcrSemiplanarVariantsKeepOriginalCodes`: exact remaining 420 CrCb and 422 CbCr/CrCb orders, dense/padded complete independent plane grids, exact associated Y/Cb/Cr codes, full/compact hover and RGB, original bytes/coverage and separate GFD/Record. Prior 420 CbCr behavior retained. |
| ABC | `standardCartesianAbcGfdKeepsCalibratedCoordinates`: exact native interleaved C0 / ordered planar C1, explicitly calibrated Cartesian identity subset, original bytes and per-part identities, Range XYZ/hover/cloud/mesh, typed GFD and relocated record; no-report and whole Complete remain independent of numeric validity. Other reported calibration, configured invalid marker, unreported scale and noncomplete or plane-only coverage stay original-only. |
| ABC-part | The same planar parent fixture retains its exact individually identified A32f, B32f and C32f parts; A/B do not acquire independent interpreters. |
| B1 | `standardMono1pAliasKeepsOriginalCodes`, [Binary fixture](../../tests/GraphicsStandardMono1pSourceFixture.h): complete byte-strided LSB Binary, codes 0/1 and black/white presentation. |
| X | `standardRgb8a32AliasKeepsThreeOriginalCodes`, [aligned color fixture](../../tests/GraphicsStandardRgbAlignedSourceFixture.h): three measured codes and original alignment byte, GFD and record. |
| AO | [GraphicsEngineFrameRoutingTests.cpp](../../tests/GraphicsEngineFrameRoutingTests.cpp), `rawCanonicalImageGfdOpenKeepsExactAlias`: four normal raw-only Mono8/Mono1p/RGB8a32/Mono32 cases; exact source pointer and existing producer view retained. |
| I | `standardIntensityGfdOpenKeepsExplicitRole`: Mono8/Mono16 complete original GFD file service, explicit role/independent coverage and absent-role controls. |
| ML | `standardLowBitMonoDerivedViewKeepsOriginalCodes` and `rawPackedAndSignedGfdOpenPreservesOriginalCodes`: both 2p/4p, line and continuous, exact codes, display window, original + derived record/GFD and Viewer. |
| MC | `standardContinuousMono1pKeepsBinaryCodes` and `rawContinuousMono1pGfdOpenShowsBinaryCodes`: complete continuous Binary projection, original bytes and provenance, black/white and code readout. |
| MH | `standardHighBitContinuousDerivedViewKeepsOriginalCodes` and `rawHighBitContinuousGfdOpenPreservesOriginalCodes`: three complete continuous high-depth Mono IDs, original measured depths and applicable coverage. |
| BC | `standardContinuousBayerDerivedViewKeepsCfaCodes` and `rawContinuousBayerGfdOpenPreservesCfaCodes`: all twelve CFA phase/depth IDs, code labels, typed word-view raster comparison, GFD and record. |
| S | `standardSignedMonoDerivedViewKeepsOriginalCodes` and `rawPackedAndSignedGfdOpenPreservesOriginalCodes`: Mono8s signed container, original values and separate presentation. |
| CF | `standardConfidenceDiagnosticGfdRoundTrip` and `rawConfidenceGfdOpenShowsOriginalDiagnosticCodes`: Confidence8 and Confidence16, exact unsigned codes, explicit label, coverage and original + derived file/record. |
| CF32 | `standardConfidence32fGfdKeepsOriginalValues`: native IEEE Float32 original values, separate explicit Confidence descriptor, exact adjacent values, measured zero and independent coverage, GFD/Record and existing typed raster comparison. No normalization or inferred Range association. |
| CFP | `standardConfidence1pKeepsBinaryCodes` and `rawConfidence1pGfdOpenShowsBinaryCodes`: packed line/continuous Confidence1p. |
| CF1 | `standardConfidence1KeepsBinaryCodes`, `confidence1ScalarCodeClassification` and `rawConfidence1GfdOpenShowsBinaryCodes`: distinct complete unpacked Confidence1; ordinary defined codes. |
| CS | `standardShortCoordinateCodesGfdKeepExplicitRole`: exact C8/C10p/C12p byte/LSB-first packed code views with explicitly reported Range or Disparity role, original/padding/coverage and exact measured depth, GFD/Record and hover. Ordinary unreported roles remain source-only; no physical coordinate inference. |
| C16 | `standardC16DiagnosticGfdKeepsExplicitRole` and `rawC16GfdOpenShowsExplicitDiagnosticRole`: Range/Disparity code image, no physical inference, explicit role required. |
| BX | `standardBgr8a32DerivedViewKeepsThreeOriginalCodes`: explicit BGR24 derived code raster, original alignment byte preserved. |
| R10-32 | `standardRgb10p32GfdKeepsOriginalCodes`: explicit complete PFNC RGB10p32, separate native RGB10 LowBits with exact measured codes, immutable original padding/coverage, native display and full/compact hover, ordinary GFD/Record. |
| BX-native | `standardBgr8a32NativeAliasKeepsPadding`, `bgrx32PreservesOpaqueColorWithoutAlpha` and normal BGR8a32 row in `rawPackedAndSignedGfdOpenPreservesOriginalCodes`: exact native source alias, original one-span GFD/Record, opaque B/G/R readout with non-sample X retained, true-alpha controls. |
| PL | `standardRgbPlanarDerivedViewKeepsOriginalParts`, `viewerFileServiceProjectsOnlySingleRawPlanarSource`, `rawColorGfdOpenKeepsApplicableCoverage` and [planar fixture](../../tests/GraphicsStandardRgbPlanarSourceFixture.h): four independently specified planar RGB identities, exact components, ordered part bytes and same-grid coverage. |
| PL-part | The same planar fixture declares individual 8/10/12/16-bit R/G/B plane identities and verifies the ordered plane layouts/bytes in the planar parent; no independent standalone plane interpreter is asserted. |
| C32 | `standardC32fDiagnosticGfdKeepsExplicitRole` and `standardC32fAuthoredRangeStaysNativeAlias`: native IEEE32 exact original codes, explicitly reported Range/Disparity precision hover, preserved independent coverage, original and separate GFD/Record. Unreported role stays raw-only; existing calibrated Z alias remains native. |
| Z | `gfdCanonicalSourcesAndTypedAliasesRoundTrip`, [source SDK producer fixture](../../tests/EmbeddedPluginSdk/consumer/producer.cpp): exact dense C32f Z typed alias, original pointer/values, Range calibration and independent mask retained. |

The [registry contract test](../../tests/GraphicsFrameContractCompileTests.cpp)
checks the frozen count and identities. The [normal image tests](../../tests/ImageDisplayPlanTests.cpp)
cover native decoded view families and typed values; the matrix does not count
an existing typed consumer on its own as a new raw PFNC decoder. An encoded
JPEG alias is separately specified by actual GenTL payload/part encoding and
reported dimensions, not one of these 288 pixel identities. Its ordinary
encoded-view test and compressed decoded-pixel readout are not added to the
raster count. No per-ID FramePlane/DR or installed-device admission verdict
is inferred from a GFD or local FrameRecord fixture.

## Manufacturer priority and remaining work

This crosswalk is ordered by the product priorities, not by the number of
registry rows. Producer integration and physical acceptance remain separate.

| Priority | Established product/producer data | GE interpretation and remaining work |
| --- | --- | --- |
| 1: Basler Camera | [Area/line model list](https://docs.baslerweb.com/pixel-format): audited 440 model rows, 50 display labels after removing footnote markers (some spelling artifacts, not 50 distinct PFNC IDs). Actual Mono/Bayer depths, RGB/BGR, BiColor and generic YCbCr422 families; [blaze](https://docs.baslerweb.com/pixel-format-(blaze)) Mono16 Intensity, C16/ABC32f and Confidence16; [stereo ace](https://docs.baslerweb.com/pixel-format-(stereo-ace)) and [stereo mini](https://docs.baslerweb.com/pixel-format-(stereo-mini)) documented intensity, disparity, confidence or specialized coordinate resources. Camera owner [5712df89](https://github.com/Minu-Park/Camera/tree/5712df8997c91fe66601fcb7f7c079c63dcd7a48) retains explicitly reported original roles. | Qualified ordinary listed raster layouts and standalone C16/Confidence diagnostics as in the matrix. Do not infer coordinate calibration, paired Range validity or physical coverage. A model-listed Mono14 does not prove the producer can report that exact layout through the current pylon enum. [rc_cube](https://docs.baslerweb.com/stereovisard/rc_cube/pdf/rc_cube_manual_en.pdf#page=396) color Intensity/IntensityCombined YCbCr411_8 now has an explicit GFD Open projection for qualified complete line-padded four-column groups, retaining original and associated codes in the separate typed 422 image. Other group layouts and actual producer/physical acceptance remain separate. [dart E](https://docs.baslerweb.com/pixel-format-(dart-e)) documents YCbCr420 semiplanar on daA2500-60mci and daA4200-30mci with i.MX8M Mini. The exact two-plane GFD projection preserves original codes and replicates shared chroma vertically into a separate derived 4:2:2 view. Legacy YUV order/range, vendor BslMJPG transfer framing, other compound 3D and provider calibration still require qualified evidence. [Stereo ace Error8](https://docs.baslerweb.com/pixel-format-(stereo-ace)) and the [rc_cube vendor format table](https://docs.baslerweb.com/stereovisard/rc_cube/en/gigevision#provided-image-streams) define the proprietary unsigned 8-bit disparity-error codes (0x81080001), not a PFNC identity. The explicit DisparityError content role supports code-only native typed hover with the reported vendor original retained and separate coverage; `reportedDisparityErrorGfdKeepsRawCodes` verifies an authored diagnostic image, original-only retention, GFD and FrameRecord. The original alone is not a vendor decoder; production Camera reporting and typed publication are separate acceptance. The organized C0/C1 Cartesian identity subset now has an explicitly authored native Float32 Range projection in GE; Camera already interprets blaze interleaved data independently, but PFNC identity and the manufacturer’s [millimetre XYZ description](https://docs.baslerweb.com/processing-measurement-results) alone do not establish all selected A/B/C calibration and invalid-data facts for generic raw-only Open. Do not infer Stereo mini units or claim physical activation. |
| 1: Basler Framegrabber | [CXP area applet](https://docs.baslerweb.com/pdf/cxp12-ic-2c/Acq_SingleCXP12Area_fglib.pdf#page=101) and [line applet](https://ja.docs.baslerweb.com/frame-grabbers/pdf/if-cxp12-p/Acq_PentaCXP12Line_fglib.pdf#page=117) document 38 and 24 nominal DMA output entries (44 distinct names together). Accepted adapter [d05fc77b](https://github.com/Minu-Park/Framegrabber/tree/d05fc77b5cddea02088d1dfdcb2fb338a0e81b63) names 44 conditional canonical identity candidates including alternate word/packed RGB choices. These counts are different objects, not a physical acceptance count. | Existing exact Mono/Bayer/RGB/BGR/alpha/BiColor interpretation when actual advertised layout and bit alignment qualify. Actual 42-bit RGB/BGR14p is a vendor-derived output, not a new invented standard ID; a 48-bit alternative is distinct. FG YUV byte order and matrix/range cannot be established from the applet display label alone. |
| 2: Heliotis C4 plugin | Official [H8](https://www.heliotis.com/en/h8/) and [H8/H9 documentation](https://www.heliotis.com/en/dl_documentation/) establish WLI height; accepted plugin [f49dbd3d](https://github.com/Minu-Park/HeliotisC4/tree/f49dbd3dabcf1d0283aa0b41cba68b0d5cf6b341) describes H8 normal Range/Reflectance with actual C4Hdl UInt16/Float64 host arrays and reported vendor facts. The separate [heliCam C4](https://www.heliotis.com/en/c4/) I/Q, amplitude and phase capabilities are not proof of H8 wire formats. | Existing calibrated Range/native integer Intensity, floating auxiliary measurements as Range channels. No per-ID PFNC priority flag: native host arrays and vendor identities must not be relabelled as standard wire packing. Obtain the actual model/part/getter contract and reported calibration, not assumed Phase/Confidence or standalone Float64 semantics. Manufacturer [programming documentation](https://www.heliotis.com/en/tutorial/getting-started-with-the-heliotis-gen4-sdk-part-2-programming-examples-and-documentation/) identifies installed feature documents; exact standalone part formats are unverified here. |
| 3: LMI Gocator | [GoPxL intensity output](https://em.lmi3d.com/manuals/gopxl/gopxl-1.0/G5/Content/WebInterface/Acquire/DataViewer/IntensityOutput.htm) documents ordinary per-point 8-bit data; [G2520 example](https://support.lmi3d.com/hc/en-us/articles/360033663351-Maximum-number-of-frames-that-can-be-stored-on-a-Gocator-sensor) distinguishes uniform height and nonuniform XYZ plus intensity. Accepted native GDP adapter [b940d49a](https://github.com/Minu-Park/Gocator/tree/b940d49a17fe4161698df6695ab0d5e10c9ed378) handles image, range/surface/profile data and vendor-native tuples; SDK GoGdpPixelFormat.h has 74 distinct numeric standard ID candidates. Model-family support and enum values do not prove actual data output. | Native typed GE Mono/RGB/Range, calibrated Float32 physical Z and independent intensity when produced. Preserve the actual SDK-reported original IntensityPixelFormat metadata when available; a producer-owner task, not a new synthetic PFNC alias. SDK includes both generic 4:1:1 orders and separate BT.601/709 colors, so the same qualified generic 411 interpretation can benefit this producer when actual layout/identity is established; the other colorimetries remain distinct. The ten exact SDK-enumerated generic/BT.601/709 4:4:4 and limited 4:2:2/4:1:1 IDs now have qualified RGB presentation on GFD Open, without aliasing their codes to generic YCbCr or claiming actual sensor output. Direct original Y/Cb/Cr readout is not supported for these newly derived RGB views. Do not reinterpret LMI's separate GenTL composite height/intensity/stamp data as scene RGB. |
| 4: OneGen / other standard sources | Common exact PFNC and GEV formats reuse the above GE contracts; producer-specific residuals require explicit reported namespace and documented layout. | Retain unknown or unsupported originals; no blanket namespace conversion, automatic raw Confidence32f alias or guessed calibration. Existing typed producer resources remain valid and are not duplicated by the explicit raw-only file path. |

The [4:1:1 design in #175](https://github.com/Minu-Park/GraphicsEngine/issues/175#issuecomment-8164567139)
now has the explicit ordinary generic source interpretation: 0x020C005A and
0x020C003C have distinct component orders, with the same full-scale shared chroma
association. The existing generic 4:2:2 typed display-code consumer is reused;
BT.601/709 4:1:1 use the separate RGB presentation below. Board-specific dart E
YCbCr420 semiplanar now has an exact ordered two-plane projection for GFD Open;
co-sited chroma replicates into the second row of each group in a distinct
YCbCr422 view while original Y and CbCr codes, padding and provenance remain.
The other documented generic semiplanar orders (420 CrCb, 422 CbCr/CrCb)
reuse the exact typed code presenter. Only the 420 layouts repeat co-sited
chroma vertically; 422 has one chroma row per luma row. No vendor emission
is asserted for these three additional IDs.

The exact LMI SDK-enumerated 8-bit generic/BT.601/709 4:4:4 and
limited BT.601/709 4:2:2/4:1:1 IDs have a separate full-scale RGB24
presentation based on their own color equations and complete sample groups.
444 retains independent chroma per pixel; 422/411 associate the original
co-sited group chroma with the appropriate two or four lumas. The original
code bytes and coverage remain, but RGB hover is the derived color, not a
direct Y/Cb/Cr inspection. Other bit depths and colorimetries remain separate.
This is not a Live or Direct acceptance claim.
Bayer4p also needs a truthful CFA measured-depth/presentation contract rather
than scaling the original codes into an unsupported alias. The C0/C1 derived Cartesian view is restricted to explicit source-local
SFNC calibration and coverage facts: general calibrated, transformed,
unit-unknown or incomplete coordinate sets still require distinct
interpretation evidence. Other recognized color, spectral, coordinate and
data families remain identified below.

## Per-identity matrix

Sorted by numeric code within the exact authority. No ID is omitted because
it is unsupported, generic data or deprecated.


### PFNC identities (276)

| Standard ID | Name | Kind | Exact typed alias (type / order) | Derived view (type / layout) | Value | Render | GFD | Open | Evidence | Priority |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `0x01010037` | `Mono1p` | I | Binary LSB | Binary C | V+H | 2D | T | A+ / D+ | B1, AO, MC | — |
| `0x010100C5` | `Confidence1p` | Q | — | Binary L/C | V+H | 2D | T | D+ | CFP | — |
| `0x01020038` | `Mono2p` | I | — | Mono16 L/C | V+H | 2D | T | D+ | ML | — |
| `0x01040039` | `Mono4p` | I | — | Mono16 L/C | V+H | 2D | T | D+ | ML | — |
| `0x0104010D` | `BayerGR4p` | I | — | — | — | — | ? | — | — | — |
| `0x0104010E` | `BayerRG4p` | I | — | — | — | — | ? | — | — | — |
| `0x0104010F` | `BayerGB4p` | I | — | — | — | — | ? | — | — | — |
| `0x01040110` | `BayerBG4p` | I | — | — | — | — | ? | — | — | — |
| `0x01080001` | `Mono8` | I | Mono8 byte | — | V+H | 2D | T | A+ | A, AO, I | B/F/L |
| `0x01080002` | `Mono8s` | I | — | Mono32Signed L | V+H | 2D | T | D+ | S | — |
| `0x01080008` | `BayerGR8` | I | BayerGR8 byte | — | V | 2D | T | A | A | B/F/L |
| `0x01080009` | `BayerRG8` | I | BayerRG8 byte | — | V | 2D | T | A | A | B/F/L |
| `0x0108000A` | `BayerGB8` | I | BayerGB8 byte | — | V | 2D | T | A | A | B/F/L |
| `0x0108000B` | `BayerBG8` | I | BayerBG8 byte | — | V | 2D | T | A | A | B/F/L |
| `0x01080067` | `SCF1WBWG8` | I | — | — | — | — | ? | — | — | — |
| `0x0108006E` | `SCF1WGWB8` | I | — | — | — | — | ? | — | — | — |
| `0x01080075` | `SCF1WGWR8` | I | — | — | — | — | ? | — | — | — |
| `0x0108007C` | `SCF1WRWG8` | I | — | — | — | — | ? | — | — | — |
| `0x010800AF` | `Coord3D_A8` | C | — | — | — | — | ? | — | — | — |
| `0x010800B0` | `Coord3D_B8` | C | — | — | — | — | ? | — | — | — |
| `0x010800B1` | `Coord3D_C8` | C | — | Mono16 L (role) | V+H | 2D | T | D+ | CS | — |
| `0x010800C4` | `Confidence1` | Q | — | Binary L (0/1) | V+H | 2D | T | D+ | CF1 | — |
| `0x010800C6` | `Confidence8` | Q | — | Mono16 L | V+H | 2D | T | D+ | CF | B |
| `0x010800C9` | `R8` | I | — | — | — | — | P | — | PL-part | — |
| `0x010800CD` | `G8` | I | — | — | — | — | P | — | PL-part | — |
| `0x010800D1` | `B8` | I | — | — | — | — | P | — | PL-part | — |
| `0x01080116` | `Data8` | D | — | — | — | — | ? | — | — | — |
| `0x01080117` | `Data8s` | D | — | — | — | — | ? | — | — | — |
| `0x010A0046` | `Mono10p` | I | Mono10 LSB | Mono16 C | V+H | 2D | T | A / D+ | A, MH | B/F/L |
| `0x010A0052` | `BayerBG10p` | I | BayerBG10 LSB | BayerBG10 low-word C | V+H | 2D | T | A / D+ | A, BC | B/F/L |
| `0x010A0054` | `BayerGB10p` | I | BayerGB10 LSB | BayerGB10 low-word C | V+H | 2D | T | A / D+ | A, BC | B/F/L |
| `0x010A0056` | `BayerGR10p` | I | BayerGR10 LSB | BayerGR10 low-word C | V+H | 2D | T | A / D+ | A, BC | F/L |
| `0x010A0058` | `BayerRG10p` | I | BayerRG10 LSB | BayerRG10 low-word C | V+H | 2D | T | A / D+ | A, BC | B/F/L |
| `0x010A0069` | `SCF1WBWG10p` | I | — | — | — | — | ? | — | — | — |
| `0x010A0070` | `SCF1WGWB10p` | I | — | — | — | — | ? | — | — | — |
| `0x010A0077` | `SCF1WGWR10p` | I | — | — | — | — | ? | — | — | — |
| `0x010A007E` | `SCF1WRWG10p` | I | — | — | — | — | ? | — | — | — |
| `0x010A00CA` | `R10_Deprecated` | X | — | — | — | — | ? | — | — | — |
| `0x010A00CE` | `G10_Deprecated` | X | — | — | — | — | ? | — | — | — |
| `0x010A00D2` | `B10_Deprecated` | X | — | — | — | — | ? | — | — | — |
| `0x010A00D5` | `Coord3D_A10p` | C | — | — | — | — | ? | — | — | — |
| `0x010A00D6` | `Coord3D_B10p` | C | — | — | — | — | ? | — | — | — |
| `0x010A00D7` | `Coord3D_C10p` | C | — | Mono16 L (role) | V+H | 2D | T | D+ | CS | — |
| `0x010C0047` | `Mono12p` | I | Mono12 LSB | Mono16 C | V+H | 2D | T | A / D+ | A, MH | B/F/L |
| `0x010C0053` | `BayerBG12p` | I | BayerBG12 LSB | BayerBG12 low-word C | V+H | 2D | T | A / D+ | A, BC | B/F/L |
| `0x010C0055` | `BayerGB12p` | I | BayerGB12 LSB | BayerGB12 low-word C | V+H | 2D | T | A / D+ | A, BC | B/F/L |
| `0x010C0057` | `BayerGR12p` | I | BayerGR12 LSB | BayerGR12 low-word C | V+H | 2D | T | A / D+ | A, BC | F/L |
| `0x010C0059` | `BayerRG12p` | I | BayerRG12 LSB | BayerRG12 low-word C | V+H | 2D | T | A / D+ | A, BC | B/F/L |
| `0x010C006B` | `SCF1WBWG12p` | I | — | — | — | — | ? | — | — | — |
| `0x010C0072` | `SCF1WGWB12p` | I | — | — | — | — | ? | — | — | — |
| `0x010C0079` | `SCF1WGWR12p` | I | — | — | — | — | ? | — | — | — |
| `0x010C0080` | `SCF1WRWG12p` | I | — | — | — | — | ? | — | — | — |
| `0x010C00CB` | `R12_Deprecated` | X | — | — | — | — | ? | — | — | — |
| `0x010C00CF` | `G12_Deprecated` | X | — | — | — | — | ? | — | — | — |
| `0x010C00D3` | `B12_Deprecated` | X | — | — | — | — | ? | — | — | — |
| `0x010C00D8` | `Coord3D_A12p` | C | — | — | — | — | ? | — | — | — |
| `0x010C00D9` | `Coord3D_B12p` | C | — | — | — | — | ? | — | — | — |
| `0x010C00DA` | `Coord3D_C12p` | C | — | Mono16 L (role) | V+H | 2D | T | D+ | CS | — |
| `0x010E0104` | `Mono14p` | I | Mono14 LSB | Mono16 C | V+H | 2D | T | A / D+ | A, MH | F |
| `0x010E0105` | `BayerGR14p` | I | BayerGR14 LSB | BayerGR14 low-word C | V+H | 2D | T | A / D+ | A, BC | F |
| `0x010E0106` | `BayerRG14p` | I | BayerRG14 LSB | BayerRG14 low-word C | V+H | 2D | T | A / D+ | A, BC | F |
| `0x010E0107` | `BayerGB14p` | I | BayerGB14 LSB | BayerGB14 low-word C | V+H | 2D | T | A / D+ | A, BC | F |
| `0x010E0108` | `BayerBG14p` | I | BayerBG14 LSB | BayerBG14 low-word C | V+H | 2D | T | A / D+ | A, BC | F |
| `0x01100003` | `Mono10` | I | Mono10 low-word LE | — | V | 2D | T | A | A | B/L |
| `0x01100005` | `Mono12` | I | Mono12 low-word LE | — | V | 2D | T | A | A | B/L |
| `0x01100007` | `Mono16` | I | Mono16 LE | — | V+H | 2D | T | A+ | A, I | B/F/L |
| `0x0110000C` | `BayerGR10` | I | BayerGR10 low-word LE | — | V | 2D | T | A | A | L |
| `0x0110000D` | `BayerRG10` | I | BayerRG10 low-word LE | — | V | 2D | T | A | A | B/L |
| `0x0110000E` | `BayerGB10` | I | BayerGB10 low-word LE | — | V | 2D | T | A | A | B/L |
| `0x0110000F` | `BayerBG10` | I | BayerBG10 low-word LE | — | V | 2D | T | A | A | B/L |
| `0x01100010` | `BayerGR12` | I | BayerGR12 low-word LE | — | V | 2D | T | A | A | B/L |
| `0x01100011` | `BayerRG12` | I | BayerRG12 low-word LE | — | V | 2D | T | A | A | B/L |
| `0x01100012` | `BayerGB12` | I | BayerGB12 low-word LE | — | V | 2D | T | A | A | B/L |
| `0x01100013` | `BayerBG12` | I | BayerBG12 low-word LE | — | V | 2D | T | A | A | B/L |
| `0x01100025` | `Mono14` | I | Mono14 low-word LE | — | V | 2D | T | A | A | B/L |
| `0x0110002E` | `BayerGR16` | I | BayerGR16 LE | — | V | 2D | T | A | A | F/L |
| `0x0110002F` | `BayerRG16` | I | BayerRG16 LE | — | V | 2D | T | A | A | F/L |
| `0x01100030` | `BayerGB16` | I | BayerGB16 LE | — | V | 2D | T | A | A | F/L |
| `0x01100031` | `BayerBG16` | I | BayerBG16 LE | — | V | 2D | T | A | A | F/L |
| `0x01100068` | `SCF1WBWG10` | I | — | — | — | — | ? | — | — | — |
| `0x0110006A` | `SCF1WBWG12` | I | — | — | — | — | ? | — | — | — |
| `0x0110006C` | `SCF1WBWG14` | I | — | — | — | — | ? | — | — | — |
| `0x0110006D` | `SCF1WBWG16` | I | — | — | — | — | ? | — | — | — |
| `0x0110006F` | `SCF1WGWB10` | I | — | — | — | — | ? | — | — | — |
| `0x01100071` | `SCF1WGWB12` | I | — | — | — | — | ? | — | — | — |
| `0x01100073` | `SCF1WGWB14` | I | — | — | — | — | ? | — | — | — |
| `0x01100074` | `SCF1WGWB16` | I | — | — | — | — | ? | — | — | — |
| `0x01100076` | `SCF1WGWR10` | I | — | — | — | — | ? | — | — | — |
| `0x01100078` | `SCF1WGWR12` | I | — | — | — | — | ? | — | — | — |
| `0x0110007A` | `SCF1WGWR14` | I | — | — | — | — | ? | — | — | — |
| `0x0110007B` | `SCF1WGWR16` | I | — | — | — | — | ? | — | — | — |
| `0x0110007D` | `SCF1WRWG10` | I | — | — | — | — | ? | — | — | — |
| `0x0110007F` | `SCF1WRWG12` | I | — | — | — | — | ? | — | — | — |
| `0x01100081` | `SCF1WRWG14` | I | — | — | — | — | ? | — | — | — |
| `0x01100082` | `SCF1WRWG16` | I | — | — | — | — | ? | — | — | — |
| `0x011000B6` | `Coord3D_A16` | C | — | — | — | — | ? | — | — | — |
| `0x011000B7` | `Coord3D_B16` | C | — | — | — | — | ? | — | — | — |
| `0x011000B8` | `Coord3D_C16` | C | — | Mono16 L (LE, role) | V+H | 2D | T | D+ | C16 | B |
| `0x011000C7` | `Confidence16` | Q | — | Mono16 L (LE) | V+H | 2D | T | D+ | CF | B |
| `0x011000CC` | `R16` | I | — | — | — | — | P | — | PL-part | — |
| `0x011000D0` | `G16` | I | — | — | — | — | P | — | PL-part | — |
| `0x011000D4` | `B16` | I | — | — | — | — | P | — | PL-part | — |
| `0x01100109` | `BayerGR14` | I | BayerGR14 low-word LE | — | V | 2D | T | A | A | — |
| `0x0110010A` | `BayerRG14` | I | BayerRG14 low-word LE | — | V | 2D | T | A | A | — |
| `0x0110010B` | `BayerGB14` | I | BayerGB14 low-word LE | — | V | 2D | T | A | A | — |
| `0x0110010C` | `BayerBG14` | I | BayerBG14 low-word LE | — | V | 2D | T | A | A | — |
| `0x01100118` | `Data16` | D | — | — | — | — | ? | — | — | — |
| `0x01100119` | `Data16s` | D | — | — | — | — | ? | — | — | — |
| `0x01100120` | `R10` | I | — | — | — | — | P | — | PL-part | — |
| `0x01100121` | `R12` | I | — | — | — | — | P | — | PL-part | — |
| `0x01100122` | `G10` | I | — | — | — | — | P | — | PL-part | — |
| `0x01100123` | `G12` | I | — | — | — | — | P | — | PL-part | — |
| `0x01100124` | `B10` | I | — | — | — | — | P | — | PL-part | — |
| `0x01100125` | `B12` | I | — | — | — | — | P | — | PL-part | — |
| `0x012000BD` | `Coord3D_A32f` | C | — | — | — | — | P | — | ABC-part | — |
| `0x012000BE` | `Coord3D_B32f` | C | — | — | — | — | P | — | ABC-part | — |
| `0x012000BF` | `Coord3D_C32f` | C | Range Z native | Mono32Float L (native, role) | Z, V+H | Range*, 2D | T | D+ | Z, C32 | — |
| `0x012000C8` | `Confidence32f` | Q | — | Mono32Float L (native, role) | V+H | 2D | T | D+ | CF32 | — |
| `0x01200111` | `Mono32` | I | Mono32 native | — | V+H | 2D | T | A+ | W, AO | — |
| `0x0120011A` | `Data32` | D | — | — | — | — | ? | — | — | — |
| `0x0120011B` | `Data32s` | D | — | — | — | — | ? | — | — | — |
| `0x0120011C` | `Data32f` | D | — | — | — | — | ? | — | — | — |
| `0x0120012F` | `Mono32f` | I | Mono32Float native | — | V+H | 2D | T | A | W | — |
| `0x0140011D` | `Data64` | D | — | — | — | — | ? | — | — | — |
| `0x0140011E` | `Data64s` | D | — | — | — | — | ? | — | — | — |
| `0x0140011F` | `Data64f` | D | — | — | — | — | ? | — | — | — |
| `0x01400126` | `Coord3D_A64f` | C | — | — | — | — | ? | — | — | — |
| `0x01400127` | `Coord3D_B64f` | C | — | — | — | — | ? | — | — | — |
| `0x01400128` | `Coord3D_C64f` | C | — | — | — | — | ? | — | — | — |
| `0x020C001E` | `YUV411_8_UYYVYY` | I | — | — | — | — | ? | — | — | L |
| `0x020C003C` | `YCbCr411_8_CbYYCrYY` | I | — | YCbCr422_8 L | V+H | 2D | T | D+ | Y411 | L |
| `0x020C003F` | `YCbCr601_411_8_CbYYCrYY` | I | — | RGB24 L (color only) | RGB | 2D | T | D+ | YRGB, Y411-limit | L |
| `0x020C0042` | `YCbCr709_411_8_CbYYCrYY` | I | — | RGB24 L (color only) | RGB | 2D | T | D+ | YRGB, Y411-limit | L |
| `0x020C005A` | `YCbCr411_8` | I | — | YCbCr422_8 L | V+H | 2D | T | D+ | Y411 | B/L |
| `0x020C00F9` | `YCbCr2020_411_8_CbYYCrYY` | I | — | — | — | — | ? | — | — | — |
| `0x020C0112` | `YCbCr420_8_YY_CbCr_Semiplanar` | I | — | YCbCr422_8 S | V+H | 2D | T | D+ | Y420 | B |
| `0x020C0114` | `YCbCr420_8_YY_CrCb_Semiplanar` | I | — | YCbCr422_8 S | V+H | 2D | T | D+ | YS | — |
| `0x0210001F` | `YUV422_8_UYVY` | I | — | — | — | — | ? | — | — | B?/L |
| `0x02100032` | `YUV422_8` | I | — | — | — | — | ? | — | — | B?/L |
| `0x02100035` | `RGB565p` | I | — | — | — | — | ? | — | — | — |
| `0x02100036` | `BGR565p` | I | — | — | — | — | ? | — | — | — |
| `0x0210003B` | `YCbCr422_8` | I | YCbCr422_8 byte | — | V+H | 2D | T | A | Y | B/L |
| `0x0210003E` | `YCbCr601_422_8` | I | — | RGB24 L (color only) | RGB | 2D | T | D+ | YRGB | L |
| `0x02100041` | `YCbCr709_422_8` | I | — | RGB24 L (color only) | RGB | 2D | T | D+ | YRGB | L |
| `0x02100043` | `YCbCr422_8_CbYCrY` | I | YCbCr422_8_CbYCrY byte | — | V+H | 2D | T | A | Y | L |
| `0x02100044` | `YCbCr601_422_8_CbYCrY` | I | — | RGB24 L (color only) | RGB | 2D | T | D+ | YRGB | L |
| `0x02100045` | `YCbCr709_422_8_CbYCrY` | I | — | RGB24 L (color only) | RGB | 2D | T | D+ | YRGB | L |
| `0x021000A5` | `BiColorRGBG8` | I | BiColorRGBG8 byte | — | V | 2D | T | A | A | B/F |
| `0x021000A6` | `BiColorBGRG8` | I | BiColorBGRG8 byte | — | V | 2D | T | A | A | B/F |
| `0x021000B4` | `Coord3D_AC8` | C | — | — | — | — | ? | — | — | — |
| `0x021000B5` | `Coord3D_AC8_Planar` | C | — | — | — | — | ? | — | — | — |
| `0x021000FA` | `YCbCr2020_422_8` | I | — | — | — | — | ? | — | — | — |
| `0x021000FB` | `YCbCr2020_422_8_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x02100113` | `YCbCr422_8_YY_CbCr_Semiplanar` | I | — | YCbCr422_8 S | V+H | 2D | T | D+ | YS | — |
| `0x02100115` | `YCbCr422_8_YY_CrCb_Semiplanar` | I | — | YCbCr422_8 S | V+H | 2D | T | D+ | YS | — |
| `0x02140087` | `YCbCr422_10p` | I | — | — | — | — | ? | — | — | — |
| `0x0214008E` | `YCbCr601_422_10p` | I | — | — | — | — | ? | — | — | — |
| `0x02140096` | `YCbCr709_422_10p` | I | — | — | — | — | ? | — | — | — |
| `0x0214009A` | `YCbCr422_10p_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x0214009E` | `YCbCr601_422_10p_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x021400A2` | `YCbCr709_422_10p_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x021400A8` | `BiColorRGBG10p` | I | BiColorRGBG10 LSB | — | V | 2D | T | A | A | F |
| `0x021400AA` | `BiColorBGRG10p` | I | BiColorBGRG10 LSB | — | V | 2D | T | A | A | F |
| `0x021400F0` | `Coord3D_AC10p` | C | — | — | — | — | ? | — | — | — |
| `0x021400F1` | `Coord3D_AC10p_Planar` | C | — | — | — | — | ? | — | — | — |
| `0x021400FE` | `YCbCr2020_422_10p` | I | — | — | — | — | ? | — | — | — |
| `0x021400FF` | `YCbCr2020_422_10p_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x02180014` | `RGB8` | I | RGB24 byte | — | V | 2D | T | A | A | B/F/L |
| `0x02180015` | `BGR8` | I | BGR24 byte | — | V | 2D | T | A | A | B/F/L |
| `0x02180020` | `YUV8_UYV` | I | — | — | — | — | ? | — | — | L |
| `0x02180021` | `RGB8_Planar` | I | — | RGB24 P | V+H | 2D | T | D+ | PL | — |
| `0x0218003A` | `YCbCr8_CbYCr` | I | — | RGB24 L (color only) | RGB | 2D | T | D+ | YRGB | L |
| `0x0218003D` | `YCbCr601_8_CbYCr` | I | — | RGB24 L (color only) | RGB | 2D | T | D+ | YRGB | L |
| `0x02180040` | `YCbCr709_8_CbYCr` | I | — | RGB24 L (color only) | RGB | 2D | T | D+ | YRGB | L |
| `0x0218005B` | `YCbCr8` | I | — | RGB24 L (color only) | RGB | 2D | T | D+ | YRGB | L |
| `0x02180088` | `YCbCr422_12p` | I | — | — | — | — | ? | — | — | — |
| `0x02180090` | `YCbCr601_422_12p` | I | — | — | — | — | ? | — | — | — |
| `0x02180098` | `YCbCr709_422_12p` | I | — | — | — | — | ? | — | — | — |
| `0x0218009C` | `YCbCr422_12p_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x021800A0` | `YCbCr601_422_12p_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x021800A4` | `YCbCr709_422_12p_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x021800AC` | `BiColorRGBG12p` | I | BiColorRGBG12 LSB | — | V | 2D | T | A | A | F |
| `0x021800AE` | `BiColorBGRG12p` | I | BiColorBGRG12 LSB | — | V | 2D | T | A | A | F |
| `0x021800B2` | `Coord3D_ABC8` | C | — | — | — | — | ? | — | — | — |
| `0x021800B3` | `Coord3D_ABC8_Planar` | C | — | — | — | — | ? | — | — | — |
| `0x021800F2` | `Coord3D_AC12p` | C | — | — | — | — | ? | — | — | — |
| `0x021800F3` | `Coord3D_AC12p_Planar` | C | — | — | — | — | ? | — | — | — |
| `0x021800F4` | `YCbCr2020_8_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x02180102` | `YCbCr2020_422_12p` | I | — | — | — | — | ? | — | — | — |
| `0x02180103` | `YCbCr2020_422_12p_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x021E0048` | `BGR10p` | I | BGR10 LSB | — | V+H | 2D | T | A | A | F |
| `0x021E005C` | `RGB10p` | I | RGB10 LSB | — | V+H | 2D | T | A | A | F |
| `0x021E0084` | `YCbCr10p_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x021E008A` | `YCbCr601_10p_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x021E0092` | `YCbCr709_10p_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x021E00DB` | `Coord3D_ABC10p` | C | — | — | — | — | ? | — | — | — |
| `0x021E00DC` | `Coord3D_ABC10p_Planar` | C | — | — | — | — | ? | — | — | — |
| `0x021E00F6` | `YCbCr2020_10p_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x02200016` | `RGBa8` | I | RGBA32 byte | — | V | 2D | T | A | A | B/F/L |
| `0x02200017` | `BGRa8` | I | BGRA32 byte | — | V | 2D | T | A | A | F/L |
| `0x0220001D` | `RGB10p32` | I | — | RGB10 low L | V+H | 2D | T | D+ | R10-32 | — |
| `0x02200065` | `YCbCr422_10` | I | — | — | — | — | ? | — | — | — |
| `0x02200066` | `YCbCr422_12` | I | — | — | — | — | ? | — | — | — |
| `0x0220008D` | `YCbCr601_422_10` | I | — | — | — | — | ? | — | — | — |
| `0x0220008F` | `YCbCr601_422_12` | I | — | — | — | — | ? | — | — | — |
| `0x02200095` | `YCbCr709_422_10` | I | — | — | — | — | ? | — | — | — |
| `0x02200097` | `YCbCr709_422_12` | I | — | — | — | — | ? | — | — | — |
| `0x02200099` | `YCbCr422_10_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x0220009B` | `YCbCr422_12_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x0220009D` | `YCbCr601_422_10_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x0220009F` | `YCbCr601_422_12_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x022000A1` | `YCbCr709_422_10_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x022000A3` | `YCbCr709_422_12_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x022000A7` | `BiColorRGBG10` | I | BiColorRGBG10 low-word LE | — | V | 2D | T | A | A | — |
| `0x022000A9` | `BiColorBGRG10` | I | BiColorBGRG10 low-word LE | — | V | 2D | T | A | A | B |
| `0x022000AB` | `BiColorRGBG12` | I | BiColorRGBG12 low-word LE | — | V | 2D | T | A | A | — |
| `0x022000AD` | `BiColorBGRG12` | I | BiColorBGRG12 low-word LE | — | V | 2D | T | A | A | B |
| `0x022000BB` | `Coord3D_AC16` | C | — | — | — | — | ? | — | — | — |
| `0x022000BC` | `Coord3D_AC16_Planar` | C | — | — | — | — | ? | — | — | — |
| `0x022000FC` | `YCbCr2020_422_10` | I | — | — | — | — | ? | — | — | — |
| `0x022000FD` | `YCbCr2020_422_10_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x02200100` | `YCbCr2020_422_12` | I | — | — | — | — | ? | — | — | — |
| `0x02200101` | `YCbCr2020_422_12_CbYCrY` | I | — | — | — | — | ? | — | — | — |
| `0x0220012D` | `RGB8a32` | I | RGBX32 byte | — | V+H | 2D | T | A+ | X, AO | — |
| `0x0220012E` | `BGR8a32` | I | BGRX32 byte | BGR24 L | V+H | 2D | T | A+ / D | BX-native, BX | — |
| `0x02240049` | `BGR12p` | I | BGR12 LSB | — | V+H | 2D | T | A | A | F |
| `0x0224005D` | `RGB12p` | I | RGB12 LSB | — | V+H | 2D | T | A | A | F |
| `0x02240086` | `YCbCr12p_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x0224008C` | `YCbCr601_12p_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x02240094` | `YCbCr709_12p_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x022400DE` | `Coord3D_ABC12p` | C | — | — | — | — | ? | — | — | — |
| `0x022400DF` | `Coord3D_ABC12p_Planar` | C | — | — | — | — | ? | — | — | — |
| `0x022400F8` | `YCbCr2020_12p_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x0228004D` | `BGRa10p` | I | BGRA10 LSB | — | V+H | 2D | T | A | A | — |
| `0x02280060` | `RGBa10p` | I | RGBA10 LSB | — | V+H | 2D | T | A | A | — |
| `0x02300018` | `RGB10` | I | RGB10 low-word LE | — | V+H | 2D | T | A | A | B/F/L |
| `0x02300019` | `BGR10` | I | BGR10 low-word LE | — | V+H | 2D | T | A | A | L |
| `0x0230001A` | `RGB12` | I | RGB12 low-word LE | — | V+H | 2D | T | A | A | B/F/L |
| `0x0230001B` | `BGR12` | I | BGR12 low-word LE | — | V+H | 2D | T | A | A | L |
| `0x02300022` | `RGB10_Planar` | I | — | RGB10 low-word P | V+H | 2D | T | D+ | PL | — |
| `0x02300023` | `RGB12_Planar` | I | — | RGB12 low-word P | V+H | 2D | T | D+ | PL | — |
| `0x02300024` | `RGB16_Planar` | I | — | RGB48 P | V+H | 2D | T | D+ | PL | — |
| `0x02300033` | `RGB16` | I | RGB48 LE | — | V | 2D | T | A | A | F/L |
| `0x0230004A` | `BGR14` | I | BGR14 low-word LE | — | V+H | 2D | T | A | A | L |
| `0x0230004B` | `BGR16` | I | BGR48 LE | — | V | 2D | T | A | A | F/L |
| `0x0230004F` | `BGRa12p` | I | BGRA12 LSB | — | V+H | 2D | T | A | A | — |
| `0x0230005E` | `RGB14` | I | RGB14 low-word LE | — | V+H | 2D | T | A | A | F/L |
| `0x02300062` | `RGBa12p` | I | RGBA12 LSB | — | V+H | 2D | T | A | A | — |
| `0x02300083` | `YCbCr10_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x02300085` | `YCbCr12_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x02300089` | `YCbCr601_10_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x0230008B` | `YCbCr601_12_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x02300091` | `YCbCr709_10_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x02300093` | `YCbCr709_12_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x023000B9` | `Coord3D_ABC16` | C | — | — | — | — | ? | — | — | — |
| `0x023000BA` | `Coord3D_ABC16_Planar` | C | — | — | — | — | ? | — | — | — |
| `0x023000F5` | `YCbCr2020_10_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x023000F7` | `YCbCr2020_12_CbYCr` | I | — | — | — | — | ? | — | — | — |
| `0x0240004C` | `BGRa10` | I | BGRA10 low-word LE | — | V+H | 2D | T | A | A | L |
| `0x0240004E` | `BGRa12` | I | BGRA12 low-word LE | — | V+H | 2D | T | A | A | L |
| `0x02400050` | `BGRa14` | I | BGRA14 low-word LE | — | V+H | 2D | T | A | A | L |
| `0x02400051` | `BGRa16` | I | BGRA64 LE | — | V+H | 2D | T | A | A | L |
| `0x0240005F` | `RGBa10` | I | RGBA10 low-word LE | — | V+H | 2D | T | A | A | L |
| `0x02400061` | `RGBa12` | I | RGBA12 low-word LE | — | V+H | 2D | T | A | A | L |
| `0x02400063` | `RGBa14` | I | RGBA14 low-word LE | — | V+H | 2D | T | A | A | L |
| `0x02400064` | `RGBa16` | I | RGBA64 LE | — | V+H | 2D | T | A | A | L |
| `0x024000C2` | `Coord3D_AC32f` | C | — | — | — | — | ? | — | — | — |
| `0x024000C3` | `Coord3D_AC32f_Planar` | C | — | — | — | — | ? | — | — | — |
| `0x026000C0` | `Coord3D_ABC32f` | C | — | Range ExplicitXY native ABC | XYZ+H | Range+ | T | D+ | ABC | B |
| `0x026000C1` | `Coord3D_ABC32f_Planar` | C | — | Range ExplicitXY native ABC | XYZ+H | Range+ | T | D+ | ABC | B |
| `0x02600130` | `RGB32f` | I | — | — | — | — | ? | — | — | — |
| `0x02600131` | `BGR32f` | I | — | — | — | — | ? | — | — | — |
| `0x0280012B` | `Coord3D_AC64f` | C | — | — | — | — | ? | — | — | — |
| `0x0280012C` | `Coord3D_AC64f_Planar` | C | — | — | — | — | ? | — | — | — |
| `0x02C00129` | `Coord3D_ABC64f` | C | — | — | — | — | ? | — | — | — |
| `0x02C0012A` | `Coord3D_ABC64f_Planar` | C | — | — | — | — | ? | — | — | — |

### GigE Vision 2.0 identities (12)

| Standard ID | Name | Kind | Exact typed alias (type / order) | Derived view (type / layout) | Value | Render | GFD | Open | Evidence | Priority |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `0x010C0004` | `Mono10Packed` | I | Mono10 GEV-pair | — | V | 2D | T | A | A | B |
| `0x010C0006` | `Mono12Packed` | I | Mono12 GEV-pair | — | V | 2D | T | A | A | B/L |
| `0x010C0026` | `BayerGR10Packed` | I | BayerGR10 GEV-pair | — | V | 2D | T | A | A | — |
| `0x010C0027` | `BayerRG10Packed` | I | BayerRG10 GEV-pair | — | V | 2D | T | A | A | B |
| `0x010C0028` | `BayerGB10Packed` | I | BayerGB10 GEV-pair | — | V | 2D | T | A | A | — |
| `0x010C0029` | `BayerBG10Packed` | I | BayerBG10 GEV-pair | — | V | 2D | T | A | A | B |
| `0x010C002A` | `BayerGR12Packed` | I | BayerGR12 GEV-pair | — | V | 2D | T | A | A | B/L |
| `0x010C002B` | `BayerRG12Packed` | I | BayerRG12 GEV-pair | — | V | 2D | T | A | A | B/L |
| `0x010C002C` | `BayerGB12Packed` | I | BayerGB12 GEV-pair | — | V | 2D | T | A | A | B/L |
| `0x010C002D` | `BayerBG12Packed` | I | BayerBG12 GEV-pair | — | V | 2D | T | A | A | B/L |
| `0x0220001C` | `RGB10V1Packed` | I | — | — | — | — | ? | — | — | — |
| `0x02240034` | `RGB12V1Packed` | I | — | — | — | — | ? | — | — | — |
