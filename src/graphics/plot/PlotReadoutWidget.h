#pragma once

#include "GraphicsEnginePresentationExport.h"

/**
 * @file PlotReadoutWidget.h
 * @brief Defines the shared in-plot readout surface for analysis values.
 */

#include <QFrame>
#include <QStringList>

class QLabel;

/**
 * @brief Displays stable plain-text point- or interval-comparison results.
 *
 * The widget is a passive child overlay. Plot interaction remains owned by the
 * parent PlotViewWidget, while DesignSystem owns the readout surface styling.
 */
class GRAPHICSENGINEPRESENTATION_EXPORT PlotReadoutWidget final : public QFrame
{
    Q_OBJECT

public:
    /**
     * @brief Creates an initially hidden readout.
     * @param parent Plot surface that owns the overlay lifetime.
     */
    explicit PlotReadoutWidget(QWidget* parent = nullptr);

    /**
     * @brief Replaces the readout lines and shows the overlay when non-empty.
     * @param lines Plain-text lines to display in order.
     */
    void setLines(const QStringList& lines);

    /**
     * @brief Hides the overlay and removes all displayed lines.
     */
    void clearReadout();

    /**
     * @brief Returns whether at least one readout line is currently displayed.
     * @return True when the overlay contains visible text.
     */
    [[nodiscard]] bool hasContent() const noexcept;

    /**
     * @brief Returns the current plain-text lines for presentation tests.
     * @return Current readout lines.
     */
    [[nodiscard]] QStringList lines() const;

private:
    QLabel* m_label = nullptr;
    QStringList m_lines;
};
