#pragma once

#include "data/GraphicsResourceHandle.h"

/**
 * @file ImageChannelConversion.h
 * @brief A copy for the display of images whose rows it cannot read directly.
 */
namespace NativeImageConversion
{
/**
 * @brief Returns an image that the display loops read, or an empty handle if there is no memory for it.
 *
 * The usual arrangements are returned as they are. Another one is copied once: numbers and filter samples keep their
 * value if 32 bits hold it, and colors become 8-bit RGB. Only the display uses the copy. Readouts, measurements and
 * files read the original.
 */
[[nodiscard]] GraphicsImageHandle displayableImage(const GraphicsImageHandle& image);
}
