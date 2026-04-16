#pragma once

#include "engine/GraphicsEngineTypes.h"

#include <QImage>
#include <QWidget>

#include <optional>

namespace MQIT
{
class GraphicsWidget;
}

class ImageViewBackend final : public QWidget
{
    Q_OBJECT

public:
    explicit ImageViewBackend(QWidget* parent = nullptr);

    void setImage(const QImage& image);
    void setRangeFrame(const RangeFrame& frame, GraphicsChannel channel);
    void clearData();
    void resetView(const GraphicsDisplayOptions& options);
    void setDisplayOptions(const GraphicsDisplayOptions& options);

    [[nodiscard]] MQIT::GraphicsWidget* widget() const noexcept;

private:
    void ensureRangeImageBuffer(int width, int height);

    [[nodiscard]] bool computeChannelRange(const RangeFrame& frame,
                                           GraphicsChannel channel,
                                           float& minValue,
                                           float& maxValue) const;

    [[nodiscard]] std::optional<float> channelValueAt(const RangeFrame& frame,
                                                      GraphicsChannel channel,
                                                      std::size_t index) const;

private:
    MQIT::GraphicsWidget* m_widget = nullptr;
    QImage m_rangeImageBuffer;
};
