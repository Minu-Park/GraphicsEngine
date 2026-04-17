#pragma once

#include "engine/GraphicsSceneTypes.h"

#include <QImage>

#include <optional>

class RangeFrameImageConverter final
{
public:
    [[nodiscard]] QImage convert(const RangeFrame& frame, RangeFrameChannel channel);

private:
    void ensureBuffer(int width, int height);
    [[nodiscard]] bool computeChannelRange(const RangeFrame& frame,
                                           RangeFrameChannel channel,
                                           float& minValue,
                                           float& maxValue) const;
    [[nodiscard]] std::optional<float> channelValueAt(const RangeFrame& frame,
                                                      RangeFrameChannel channel,
                                                      std::size_t index) const;

private:
    QImage m_buffer;
};
