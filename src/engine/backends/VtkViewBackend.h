#pragma once

#include "engine/GraphicsEngineTypes.h"

#include <QString>
#include <QWidget>

class QAction;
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
    void setPointInspectionEnabled(bool enabled);
    [[nodiscard]] bool isPointInspectionEnabled() const noexcept;

    [[nodiscard]] QString statusSummary() const;
    [[nodiscard]] QAction* actionInspectPoints() const noexcept;

signals:
    /**
     * @brief 현재 3D hover/pick 정보를 상위 엔진으로 전달한다.
     *
     * @param text
     * point id, 좌표, scalar 요약 문자열이다.
     */
    void hoverInfoChanged(const QString& text);

private:
    GraphicsWidget* m_widget = nullptr;
    PointCloudData m_cloud;
    QString m_statusSummary;
    QAction* m_actionInspectPoints = nullptr;
};
