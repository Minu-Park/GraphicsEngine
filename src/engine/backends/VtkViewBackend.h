#pragma once

#include "engine/GraphicsEngineTypes.h"

#include <QString>
#include <QWidget>

class GraphicsWidget;

class VtkViewBackend final : public QWidget
{
    Q_OBJECT

public:
    explicit VtkViewBackend(QWidget* parent = nullptr);

    void setRangeFrame(const RangeFrame& frame);
    void setPointCloud(const PointCloudData& cloud);
    bool loadGeometryFile(const QString& filePath);
    [[nodiscard]] static bool canLoadGeometryFile(const QString& filePath);
    void clearData();
    void resetView();

private:
    GraphicsWidget* m_widget = nullptr;
    PointCloudData m_cloud;
};
