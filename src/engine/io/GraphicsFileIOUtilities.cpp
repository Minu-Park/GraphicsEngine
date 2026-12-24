#include "GraphicsFileIOUtilities.h"

#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

namespace GraphicsFileIO
{
void setFileMetadata(GraphicsFrameAssembler& builder, const QString& path, const GraphicsFrameComponent component)
{
    const QFileInfo info(path);
    GraphicsFrameMetadata& metadata = builder.metadata();
    metadata.sourceName = info.absoluteFilePath().toUtf8().toStdString();
    metadata.cohortId = metadata.sourceName;
    metadata.frameId = info.baseName().toUtf8().toStdString();
    builder.content().fileOrigin = {true, component};
}

QString withDefaultExtension(const QString& path, const QString& extension)
{
    return QFileInfo(path).suffix().isEmpty() ? path + QLatin1Char('.') + extension : path;
}

bool publishStagedFile(const QString& stagingPath,
                       const QString& destinationPath,
                       QString& error)
{
    QFile staged(stagingPath);
    if (!staged.open(QIODevice::ReadOnly))
    {
        error = staged.errorString();
        return false;
    }
    QSaveFile destination(destinationPath);
    if (!destination.open(QIODevice::WriteOnly))
    {
        error = destination.errorString();
        return false;
    }
    while (!staged.atEnd())
    {
        const QByteArray chunk = staged.read(1 << 20);
        if (staged.error() != QFileDevice::NoError)
        {
            error = staged.errorString();
            return false;
        }
        if (destination.write(chunk) != chunk.size())
        {
            error = destination.errorString();
            return false;
        }
    }
    if (!destination.commit())
    {
        error = destination.errorString();
        return false;
    }
    error.clear();
    return true;
}
}
