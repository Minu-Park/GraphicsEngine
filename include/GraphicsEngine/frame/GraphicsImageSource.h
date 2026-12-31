#pragma once

/**
 * @file GraphicsImageSource.h
 * @brief Description of existing image samples that a frame takes over.
 */

#include "GraphicsPixelFormat.h"
#include "GraphicsSampleChannels.h"

#include <cstddef>
#include <cstdint>
#include <optional>

/**
 * @brief Existing image samples and their layout.
 *
 * Only the first four members are needed for an image whose rows follow each other without padding. The samples stay as
 * they are: a frame describes their format and their byte order, and converts neither.
 */
struct GraphicsImageSource
{
    /** First sample. */
    const void* data = nullptr;
    int width = 0;
    int height = 0;
    /**
     * A format in one plane. Planes and formats without a standard code need GraphicsFrameBuilder::addSourceComponent().
     * A code that this version does not know is kept, and the reader of the image tells that it cannot read the samples.
     */
    GraphicsPixelFormat format = GraphicsPixelFormat::Unknown;
    /** Bytes from one row to the next; zero means no padding between rows. */
    int stride = 0;
    /**
     * Bytes received behind `data`. Samples past the end are missing, and zero bytes are no image. Leave it out when every
     * row is complete.
     */
    std::optional<std::size_t> bytes;
    /** Bits that the sensor delivers, if the format has more: 12 for a 12-bit sensor whose samples come as Mono16. Zero if unknown. */
    std::uint8_t significantBits = 0;
    /** Order of the bytes in samples of 16 bits and more. Unspecified means the order of this computer. */
    GraphicsSampleByteOrder byteOrder = GraphicsSampleByteOrder::Unspecified;
};
