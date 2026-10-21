#pragma once

#include <QString>

/** @brief Outcome of saving an image, scene, or geometry file. */
struct GraphicsFileSaveResult
{
    bool success = false;
    /** Actual destination, including a default extension when one was added. */
    QString filePath;
    QString error;
};
