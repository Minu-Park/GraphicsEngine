#pragma once

#include "GraphicsEnginePresentationExport.h"

/**
 * @file GraphicsSaveStatusCard.h
 * @brief Non-modal save status presented over the active GraphicsEngine view.
 */

#include <QFrame>
#include <QString>

class QLabel;
class QPropertyAnimation;
class QPushButton;
class QTimer;
class QWidget;

/**
 * @brief Floating save status card owned by the GraphicsEngine view.
 *
 * @details The card overlays the active viewport without blocking the viewer,
 *          the toolbar, or the status bar. It shows the accepted destination, a
 *          second-request notice, the saved result summary, and a persistent
 *          failure that leaves the previous file unchanged. Success dismisses
 *          itself; failure stays until the user dismisses it.
 */
class GRAPHICSENGINEPRESENTATION_EXPORT GraphicsSaveStatusCard final : public QFrame
{
    Q_OBJECT

public:
    /**
     * @brief Creates a hidden card anchored to the top-right of @p anchor.
     * @param anchor Parent that owns the card and keeps it anchored to the top-right.
     */
    explicit GraphicsSaveStatusCard(QWidget* anchor);

    /** @brief Shows the accepted save destination while the worker writes. */
    void showSaving(const QString& filePath);
    /** @brief Shows an inline notice for a second request without opening a modal. */
    void showRefusal();
    /** @brief Shows the completed result and schedules its automatic dismissal. */
    void showSaved(const QString& filePath, const QString& summary = {});
    /** @brief Shows a persistent failure that names the unchanged file. */
    void showFailed(const QString& filePath, const QString& error);
    /** @brief Hides the card and cancels pending automatic dismissal. */
    void dismiss();

    /** @brief Returns `saving`, `saved`, `failed`, `refused`, or empty when hidden. */
    [[nodiscard]] QString stateName() const;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    class ElidedLabel;

    void setState(const QString& state);
    void setGlyph(const QString& resourcePath);
    void setDetailRole(const QString& role);
    void setPath(const QString& filePath);
    void reposition();
    void startProgressAnimation();
    void stopProgressAnimation();

    QWidget* m_anchor = nullptr;
    QLabel* m_glyph = nullptr;
    QLabel* m_title = nullptr;
    ElidedLabel* m_directory = nullptr;
    ElidedLabel* m_fileName = nullptr;
    QLabel* m_notice = nullptr;
    QLabel* m_detail = nullptr;
    QFrame* m_progress = nullptr;
    QFrame* m_progressFill = nullptr;
    QPropertyAnimation* m_progressAnimation = nullptr;
    QPushButton* m_dismissButton = nullptr;
    QTimer* m_noticeTimer = nullptr;
    QTimer* m_dismissTimer = nullptr;
    QString m_state;
};
