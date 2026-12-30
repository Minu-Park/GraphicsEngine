#pragma once

#include "data/GraphicsImageReader.h"

/**
 * @file GraphicsImageFileWriter.h
 * @brief Writes the full-resolution 2D image representation used by GraphicsViewer.
 */

#include <GraphicsEngine/GraphicsFrame.h>
#include <QImage>
#include "engine/io/GraphicsFileSaveResult.h"

#include <QString>
#include <QStringList>

namespace GraphicsImageFileWriter
{

/**
 * @brief Returns the image-writer entries for a Save dialog.
 *
 * @return Format-specific filters without an All Files fallback. TIFF is
 *         included when libtiff or a Qt TIFF writer is present.
 */
[[nodiscard]] QStringList saveFileFilterEntries();

/** @brief Returns runtime-backed filters with PNM aliases resolved for the source image. */
[[nodiscard]] QStringList saveFileFilterEntries(const QImage& image);

/** @brief Returns runtime-backed filters for a known grayscale/color source without converting it. */
[[nodiscard]] QStringList saveFileFilterEntries(bool grayscaleSource);

/**
 * @brief Returns the image formats exposed by the Save dialog.
 *
 * @return A Qt file-dialog filter containing formats available in the current
 *         runtime. TIFF is included when libtiff or a Qt TIFF writer is present.
 */
[[nodiscard]] QString saveFileFilter();

/**
 * @brief Reports whether an image file extension has a usable writer.
 * @param extension An extension with or without a leading period.
 * @return `true` when the extension is supported by the current runtime.
 */
[[nodiscard]] bool isSupportedExtension(const QString& extension);

/**
 * @brief Reports whether @p image can be written with @p extension.
 * @param extension An extension with or without a leading period.
 * @param image Image that disambiguates PNM's PGM/PPM writer choice.
 * @return `true` when the concrete writer for this color model is available.
 */
[[nodiscard]] bool isSupportedExtension(const QString& extension, const QImage& image);

/** @brief Reports writer availability for a known grayscale/color source without converting it. */
[[nodiscard]] bool isSupportedExtension(const QString& extension, bool grayscaleSource);

/**
 * @brief Saves an image using the writer selected by its file extension.
 * @param image Full-resolution source image to write.
 * @param filePath Destination path; a missing extension defaults to PNG.
 * @return The actual path and an error message when writing fails.
 * @note JPEG uses a high-quality lossy encode. PNG, TIFF, PGM, and PPM retain
 *       their supported source precision without display-view transforms.
 */
[[nodiscard]] GraphicsFileSaveResult saveImage(const QImage& image, const QString& filePath);
/** @brief Saves a wide native scalar as TIFF without display conversion; integer channels use their 8/16/32/64-bit container and missing or unmeasured samples are refused with a GFD recommendation. */
[[nodiscard]] GraphicsFileSaveResult saveImage(const GraphicsImageHandle& image, const QString& filePath);
}
