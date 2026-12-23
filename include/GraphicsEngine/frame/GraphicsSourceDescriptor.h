#pragma once

/**
 * @file GraphicsSourceDescriptor.h
 * @brief Identity of one source that delivers GraphicsFrames independently.
 */

#include <string>

/** Stable identity and title of one independently updating frame source. */
struct GraphicsSourceDescriptor
{
    unsigned int index = 0;
    std::string id;
    std::string displayName;
};
