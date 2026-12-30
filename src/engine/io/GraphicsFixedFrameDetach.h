#pragma once

/**
 * @file GraphicsFixedFrameDetach.h
 * @brief Copies fixed-buffer sample spans once into local heap storage when a frame is kept unboundedly.
 *
 * Shared by viewer snapshots and save operations so fixed capture buffers return to the producer
 * immediately without copying elastic shared or local-heap frames.
 */

#include "GraphicsEngineExport.h"
#include <GraphicsEngine/GraphicsFrame.h>

#include <memory>

struct GraphicsSaveSnapshot;

/**
 * Copies every fixed-buffer sample span (including spans referenced through a derived/script frame)
 * once into local heap memory. Returns @p frame unchanged without copying when no span belongs to
 * a fixed buffer set.
 */
[[nodiscard]] GRAPHICSENGINE_EXPORT std::shared_ptr<const GraphicsFrame> detachFixedBufferFrame(
    const std::shared_ptr<const GraphicsFrame>& frame);

/**
 * Detaches every fixed-buffer span held by @p snapshot (base frame, scene roots, active selection
 * payloads, and still-image save sources) once into local heap storage before a modal dialog or
 * background file write runs. Each still-image source keeps only its selected resource, the
 * components it uses and a registration target range, sharing elastic and local samples without
 * copying. Returns false when a copy or publication fails; the snapshot then keeps no frame or
 * resource handle and names the failure in its capture error.
 */
[[nodiscard]] GRAPHICSENGINE_EXPORT bool detachFixedBufferSaveSnapshot(GraphicsSaveSnapshot& snapshot);


#ifdef GRAPHICSENGINE_TESTING
namespace graphics_fixed_detach_testing
{
/** Scoped, calling-thread allocation context for the normal Save detachment path only. */
class GRAPHICSENGINE_EXPORT ScopedSaveCopyContext final
{
public:
    explicit ScopedSaveCopyContext(graphics_frame_detail::GraphicsFrameContext& context) noexcept;
    ~ScopedSaveCopyContext();
    ScopedSaveCopyContext(const ScopedSaveCopyContext&) = delete;
    ScopedSaveCopyContext& operator=(const ScopedSaveCopyContext&) = delete;

private:
    graphics_frame_detail::GraphicsFrameContext* m_previous;
};
} // namespace graphics_fixed_detach_testing
#endif
