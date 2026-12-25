#pragma once

#include "GraphicsEnginePresentationExport.h"

#include <QColor>
#include <QWidget>

#include <cstdint>
#include <optional>

class QLabel;

/**
 * Thin segmented buffer bar (Camera / In use / Free) with a compact legend.
 * Parts whose count is absent are omitted from both bar and legend.
 * Colors come from optional consumer QSS properties with readable plain-Qt defaults.
 */
class GRAPHICSENGINEPRESENTATION_EXPORT GraphicsFrameBufferBar final : public QWidget
{
    Q_OBJECT
    Q_PROPERTY(QColor trackColor READ trackColor WRITE setTrackColor)
    Q_PROPERTY(QColor borderColor READ borderColor WRITE setBorderColor)
    Q_PROPERTY(QColor cameraColor READ cameraColor WRITE setCameraColor)
    Q_PROPERTY(QColor inUseColor READ inUseColor WRITE setInUseColor)
    Q_PROPERTY(QColor freeColor READ freeColor WRITE setFreeColor)

public:
    explicit GraphicsFrameBufferBar(QWidget* parent = nullptr);

    void setCounts(std::optional<std::uint64_t> withDevice,
                   std::optional<std::uint64_t> inUseByReaders,
                   std::optional<std::uint64_t> freeBuffers);

    [[nodiscard]] bool hasKnownParts() const noexcept;

    [[nodiscard]] QColor trackColor() const noexcept { return m_trackColor; }
    void setTrackColor(const QColor& color);

    [[nodiscard]] QColor borderColor() const noexcept { return m_borderColor; }
    void setBorderColor(const QColor& color);

    [[nodiscard]] QColor cameraColor() const noexcept { return m_cameraColor; }
    void setCameraColor(const QColor& color);

    [[nodiscard]] QColor inUseColor() const noexcept { return m_inUseColor; }
    void setInUseColor(const QColor& color);

    [[nodiscard]] QColor freeColor() const noexcept { return m_freeColor; }
    void setFreeColor(const QColor& color);

private:
    class TrackWidget;
    class SwatchWidget;

    struct LegendPart
    {
        QWidget* container = nullptr;
        SwatchWidget* swatch = nullptr;
        QLabel* label = nullptr;
    };

    LegendPart createLegendPart(const QString& labelObjectName, bool outlineSwatch, QWidget* parent);
    void updateVisuals();

    QColor m_trackColor{QStringLiteral("#ededed")};
    QColor m_borderColor{QStringLiteral("#d9d9d8")};
    QColor m_cameraColor{QStringLiteral("#1e5ea6")};
    QColor m_inUseColor{QStringLiteral("#edb078")};
    QColor m_freeColor{QStringLiteral("#ededed")};

    std::optional<std::uint64_t> m_withDevice;
    std::optional<std::uint64_t> m_inUseByReaders;
    std::optional<std::uint64_t> m_freeBuffers;

    TrackWidget* m_track = nullptr;
    LegendPart m_cameraLegend;
    LegendPart m_inUseLegend;
    LegendPart m_freeLegend;
};
