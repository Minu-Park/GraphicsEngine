#pragma once

#include "engine/GraphicsEngineTypes.h"

#include <QImage>

#include <optional>

class RangeFrameImageConverter final
{
public:
    [[nodiscard]] QImage convert(const RangeFrame& frame, GraphicsChannel channel);

private:
    void ensureBuffer(int width, int height);
    [[nodiscard]] bool computeChannelRange(const RangeFrame& frame,
                                           GraphicsChannel channel,
                                           float& minValue,
                                           float& maxValue) const;
    [[nodiscard]] std::optional<float> channelValueAt(const RangeFrame& frame,
                                                      GraphicsChannel channel,
                                                      std::size_t index) const;

private:
    QImage m_buffer;
};
