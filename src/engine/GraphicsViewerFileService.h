#pragma once

#include "engine/io/GraphicsSaveFormatPlan.h"
#include "engine/io/GraphicsSceneFileLoader.h"

/** Immutable built-in capability selected at Viewer composition, not a second file policy. */
struct GraphicsViewerFileService
{
    struct OpenPatterns
    {
        QStringList supported;
        QStringList images;
        QStringList scenes;
    };

    bool (*supportsInput)(const QString&);
    OpenPatterns (*openPatterns)();
    GraphicsSceneFileLoadResult (*load)(const QString&, GraphicsFrameContext&);
    GraphicsSaveFormatPlan::Prepared (*prepareSave)(
        GraphicsDisplayMode, GraphicsSaveFormatPlan::Action, const GraphicsSaveSnapshot&);
    GraphicsFileSaveResult (*executeSave)(const GraphicsSaveFormatPlan::Request&);
};

/** Standard I/O is always available; the build controls which additional formats it offers. */
[[nodiscard]] const GraphicsViewerFileService* configuredGraphicsViewerFileService() noexcept;
