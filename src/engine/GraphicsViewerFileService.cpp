#include "GraphicsViewerFileService.h"

#if defined(GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS)
[[nodiscard]] const GraphicsViewerFileService& graphicsViewerVtkFileService() noexcept;
#endif

const GraphicsViewerFileService* configuredGraphicsViewerFileService() noexcept
{
#if defined(GRAPHICSENGINE_HAS_VIEWER_FILE_CODECS)
    return &graphicsViewerVtkFileService();
#else
    return nullptr;
#endif
}
