# Native image and pixel validation

The #11/#12 regression set is `GraphicsEngineImageViewBackendRoiTests`,
`GraphicsEngineFrameRoutingTests`, and `GraphicsEngineVtkViewWidgetTests`.
`rangePixelLabelsRenderAtMaximumZoom` compares actual cell renders with/without
labels at 102400% for Range/Intensity/Confidence, aspect ratios 1/0.25/4,
calibrated 12345 µm values and invalid samples. It is included in the existing
image/ROI CTest target.
Pixel-cell cases verify source codes/Range units, missing samples, zoom thresholds,
viewport-bounded work, and current-source replacement. Set
`GE_PIXEL_OVERLAY_CAPTURE_DIR` to capture Mono8/16, float32, RGB and Range native
screenshots; run `pixelOverlayNativeFormatScreenshots` and
`pixelOverlayUsesZoomAndOnlyVisibleCurrentSourceCells` without
`QT_QPA_PLATFORM=offscreen`, at `QT_SCALE_FACTOR=1` and `2`.
Use the same configured Qt/VTK runtime paths as CTest. These synthetic captures
do not establish physical-device or packaged-runtime acceptance.

Bayer cell labels show `Raw R <code>`, `Raw G <code>` or `Raw B <code>` from the
original CFA sample, without demosaic or display-depth scaling. Hover and cell
labels share the same single-sample reader. Labels require both cell axes to
reach 40 logical pixels (4000% with square, unscaled image pixels) and enough
space for the full text in the current font. Bayer's Raw/channel qualifier can
therefore require higher zoom; the grid can appear earlier. This threshold remains separate from the Range/aspect
ratio investigation in consumer issue [#198](https://github.com/Minu-Park/Playground/issues/198).
`bayerPixelLabelsPreserveOriginalSamples` covers all four phases at 8/10/12/14/16
bits with packed, LSB- and MSB-aligned storage, padded rows, odd dimensions and
an odd requested ROI origin (aligned to the native tile grid). It compares direct sample text and tile snapshots against
original codes, checks the raster against full-frame decoding, and replaces the
source while retaining the previous accepted raster/label snapshot.
`nativePixelLabelCaptureMatchesPaintThreshold` compares painted output with and
without labels below/at/above the threshold for tiled Mono32 and direct Mono8,
and below the threshold/at readable 128x zoom for BayerRG8 on the same viewport.

For the source-neutral pixel overlay, run `transparentPixelLabelsUseDisplayedBackgroundContrast`
and `pixelOverlay4kPanPaintBudget` natively at both scale factors. The latter records
120 post-warmup 4096x4096 viewport pan/paint samples at 400%, 1600%, 6400% and 102400%;
`GE_PIXEL_OVERLAY_ENFORCE_PAINT_BUDGET=1` checks p95 against a 60 Hz CPU budget.
This measures viewport pan/paint, not acquisition, decoding or desktop-compositor completion.
`nativeMaximumZoomRasterBudget` separately measures 4K native `GraphicsImage`
inputs at 102400% over 20 post-warmup apply-through-paint samples per format.
Mono8/RGB24 must alias source storage; Mono12Packed/RGB48 must allocate at most
one raster sample per aligned source pixel and less than 1 MiB per viewport tile.
The same budget covers BayerRG8 and both YCbCr422 byte layouts. Nonuniform color
fixtures compare every tiny tile pixel with the full-frame decoder at all four
image corners and interior pan positions; rendered viewport cell colors are also
checked away from labels/grid. Reference decoding is excluded from timing.
The optional enforcement flag checks a 100 ms p95 responsiveness budget for this
asynchronous path, independently of the QImage-only CPU paint budget above.
Run both paths natively at scale factors 1 and 2; neither measures device throughput.

Viewport-edge coverage tests detect exposure with a test-only sentinel view background
that neither image fixtures nor overlays produce, not with the default white. A positive
control renders the same view with only the image item hidden (it also paints labels and
grid) and requires the sentinel at the sampled points. A changed view background or any
other item painted there, such as an underlay, fails the control instead of making the
check vacuous. From
40 logical px per cell the native tile path draws pixel labels in black or white by
source luminance, and each presented tile installs its own label provider over any
caller provider. When `nativeTileCoversPartialViewportPixels` compared against white,
white 64x glyphs over its dark fixture hit the sampled edge points on native Cocoa and
were reported as exposed background although the tile covered the viewport; offscreen
runs did not hit those points.
