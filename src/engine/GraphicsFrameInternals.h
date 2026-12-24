#pragma once

/**
 * @file GraphicsFrameInternals.h
 * @brief Names of the frame types that only GraphicsEngine code uses.
 *
 * The installed headers declare them in `graphics_frame_detail`, so that a consumer of
 * `GraphicsEngine/GraphicsFrame.h` does not meet them. This header is not installed.
 */

#include <GraphicsEngine/GraphicsFrame.h>

using graphics_frame_detail::GraphicsAllocation;
using graphics_frame_detail::GraphicsAllocationAdmission;
using graphics_frame_detail::GraphicsAllocationLife;
using graphics_frame_detail::GraphicsAllocationLifeRef;
using graphics_frame_detail::GraphicsAllocationOrigin;
using graphics_frame_detail::GraphicsAllocationRef;
using graphics_frame_detail::GraphicsAllocationSlice;
using graphics_frame_detail::GraphicsAllocationState;
using graphics_frame_detail::GraphicsBorrow;
using graphics_frame_detail::GraphicsExternalBacking;
using graphics_frame_detail::GraphicsFrameAccess;
using graphics_frame_detail::GraphicsFrameAllocator;
using graphics_frame_detail::GraphicsFrameAssembler;
using graphics_frame_detail::GraphicsFrameComponent;
using graphics_frame_detail::GraphicsFrameContent;
using graphics_frame_detail::GraphicsFrameContentPool;
using graphics_frame_detail::GraphicsFrameContext;
using graphics_frame_detail::GraphicsFrameContextAccess;
using graphics_frame_detail::GraphicsFrameFileOrigin;
using graphics_frame_detail::GraphicsImportAction;
using graphics_frame_detail::GraphicsImportDecision;
using graphics_frame_detail::GraphicsMaterializeReason;
using graphics_frame_detail::GraphicsRangeFrameChannels;
using graphics_frame_detail::GraphicsRangeFrameLayout;
using graphics_frame_detail::GraphicsRangeWriteLayout;
using graphics_frame_detail::GraphicsReservedRecords;
using graphics_frame_detail::GraphicsResourceList;
using graphics_frame_detail::GraphicsWriteRegion;
using graphics_frame_detail::appendGraphicsAligned;
using graphics_frame_detail::hasGraphicsFrameComponent;
using graphics_frame_detail::kGraphicsImportMaxBackings;
using graphics_frame_detail::kGraphicsMaterializeReasonCount;
using graphics_frame_detail::makeGraphicsExternalBacking;
using graphics_frame_detail::planGraphicsRangeWrite;
