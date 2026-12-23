#pragma once

#include <QString>

/** @brief Shared preflight checks for VTK XML files before the VTK readers see them. */
namespace GraphicsVtkXmlValidation
{
struct Result
{
    bool ok = true;
    QString diagnostic;

    bool fail(const QString& message);
};

[[nodiscard]] Result validate(const QString& filePath, const QString& expectedType);
} // namespace GraphicsVtkXmlValidation
