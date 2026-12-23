#pragma once

#include "GraphicsSceneFileLoader.h"

#include <QString>

#include <vtkSmartPointer.h>

class vtkPolyData;

/** @brief Native PLY parser for ASCII and binary little/big-endian geometry files. */
namespace GraphicsPlyGeometryReader
{
bool readPlyGeometry(const QString& filePath, GraphicsSceneFileError& error,
                     QString& diagnostic, vtkSmartPointer<vtkPolyData>& output);
} // namespace GraphicsPlyGeometryReader
