#pragma once

#include "GraphicsEnginePresentationExport.h"

/**
 * @file GraphicsViewportOverlay.h
 * @brief Transient status bubble drawn over the GraphicsViewer viewport.
 *
 * Shows the pointer readout of the active backend and short-lived engine
 * messages such as save progress, info or errors. One overlay serves every
 * display mode, so it is parented to the viewport host rather than a backend.
 */

#include <QPointer>
#include <QString>
#include <QWidget>

class QLabel;

/**
 * @brief Bottom-right translucent bubble with an optional busy spinner.
 *
 * @details A message takes precedence over the pointer readout. The bubble
 *          anchors itself to its parent's bottom-right corner with one fixed
 *          inset on both axes, so its offset never depends on window size.
 */
class GRAPHICSENGINEPRESENTATION_EXPORT GraphicsViewportOverlay final : public QWidget
{
    Q_OBJECT

public:
    /** @brief Message emphasis; presentation only. */
    enum class Kind
    {
        Info,
        Warning,
        Error
    };

    explicit GraphicsViewportOverlay(QWidget* parent = nullptr);

    /** @brief Updates the hover readout shown when no message is active. */
    void setPointerText(const QString& text);

    /**
     * @brief Shows a message until cleared.
     * @param text Message text; empty clears the message.
     * @param kind Information, warning or error emphasis.
     * @param busy True to run the inline wait spinner.
     */
    void setMessage(const QString& text, Kind kind = Kind::Info, bool busy = false);

    /** @brief Clears the message and falls back to the pointer readout. */
    void clearMessage();

    /**
     * @brief Fixed inset from the viewport's right and bottom edges.
     * @details The same offset on both axes: the image overlay scrollbar's
     *          4px inset plus its 12px thickness leaves the visible bar, then
     *          a 12px gap keeps the bubble clear of it.
     */
    static constexpr int kInsetPx = 28;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void refresh();
    void reanchor();

    QLabel* m_text = nullptr;
    QWidget* m_spinner = nullptr;
    QString m_message;
    QString m_pointerText;
    Kind m_kind = Kind::Info;
    bool m_busy = false;
};
