#pragma once

#include "engine/GraphicsEngineTypes.h"

#include <QWidget>

class GraphicsWidget;

class VtkViewBackend final : public QWidget
{
    Q_OBJECT

public:
    explicit VtkViewBackend(QWidget* parent = nullptr);

    void setRangeFrame(const RangeFrame& frame);
    void setPointCloud(const PointCloudData& cloud);
    void clearData();
    void resetView();

private:
    GraphicsWidget* m_widget = nullptr;
    PointCloudData m_cloud;
};
