#pragma once

/**
 * @file GraphicsSaveScratchAccounting.h
 * @brief Counts the justified Local scratch used by one save or geometry preview.
 *
 * The counters are process-wide and exist so a test can report copy count and
 * backing bytes. Product save behavior does not read them.
 */

#include "GraphicsEngineExport.h"

#include <cstdint>

struct GraphicsFrame;
struct PointCloudData;
struct SurfaceMeshData;
struct RangeFrame;

/** One Local scratch site. `copies` is new allocations; `bytes` is their backing capacity. */
struct GraphicsSaveScratchSite
{
    std::uint64_t calls = 0;
    std::uint64_t copies = 0;
    std::uint64_t bytes = 0;
};

/** Totals since the last reset, summed across every caller of the scratch sites. */
struct GraphicsSaveScratchTotals
{
    GraphicsSaveScratchSite materializeFrame;
    GraphicsSaveScratchSite materializeSelection;
    GraphicsSaveScratchSite pointCloudExport;
    GraphicsSaveScratchSite surfaceExport;
    GraphicsSaveScratchSite geometryPreview;
};

GRAPHICSENGINE_EXPORT void resetGraphicsSaveScratchTotals();
GRAPHICSENGINE_EXPORT GraphicsSaveScratchTotals graphicsSaveScratchTotals();

void noteGraphicsSaveScratchMaterializeFrame(const GraphicsFrame& source, const GraphicsFrame& published);
void noteGraphicsSaveScratchMaterializeSelection(const GraphicsFrame& source, const GraphicsFrame& published);
void noteGraphicsSaveScratchPointCloud(const PointCloudData& cloud);
void noteGraphicsSaveScratchSurface(const SurfaceMeshData& mesh);
void noteGraphicsSaveScratchPreview(const GraphicsFrame& projected);
