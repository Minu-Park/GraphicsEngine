#pragma once

/**
 * @file GraphicsFrame.h
 * @brief The GraphicsFrame types: read, create and fill a frame.
 *
 * This is the only GraphicsEngine header that a consumer of the frame types includes. The
 * headers under `frame/` are parts of it and may be split or joined in a later version.
 */

#include "frame/GraphicsChannelReader.h"
#include "frame/GraphicsFormatRegistry.h"
#include "frame/GraphicsFrameBuilder.h"
#include "frame/GraphicsFrameTypes.h"
#include "frame/GraphicsRangeHeightView.h"
#include "frame/GraphicsSourceDescriptor.h"
#include "frame/GraphicsStandardChannels.h"
