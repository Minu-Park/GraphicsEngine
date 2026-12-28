#pragma once

/**
 * @file GraphicsMessageBox.h
 * @brief Host-overridable message presentation for GraphicsViewer.
 */

#include <QString>
#include <QWidget>

#include <functional>

namespace GraphicsEngineMessageBox
{
/**
 * @brief Supplies host-owned message box implementations.
 * @note When a callback is not installed, the module uses Qt's standard
 *       message box as a standalone fallback.
 */
struct Presenter
{
    std::function<void(QWidget*, const QString&, const QString&)> information;
    std::function<void(QWidget*, const QString&, const QString&, const QString&)> critical;
    /** Asks a yes-or-no question; returns true for yes. */
    std::function<bool(QWidget*, const QString&, const QString&)> question{};
};

/**
 * @brief Installs host callbacks for GraphicsViewer message presentation.
 * @param presenter Host-owned information, critical and question message callbacks.
 * @return The previous presenter, for callers that temporarily override it.
 */
Presenter setPresenter(Presenter presenter);

/**
 * @brief Shows an information message through the installed presenter.
 * @param parent Parent widget for the message.
 * @param title Message title.
 * @param text Message body.
 */
void information(QWidget* parent, const QString& title, const QString& text);

/**
 * @brief Shows a critical message through the installed presenter.
 * @param parent Parent widget for the message.
 * @param title Message title.
 * @param text Message body.
 * @param detail Optional diagnostic detail shown separately from the body.
 */
void critical(QWidget* parent, const QString& title, const QString& text, const QString& detail = {});

/**
 * @brief Asks through the installed presenter whether an existing file may be replaced.
 * @param parent Parent widget for the message.
 * @param filePath Existing file that the save would replace.
 * @return True when the user agrees; closing the message is a refusal.
 */
[[nodiscard]] bool confirmReplace(QWidget* parent, const QString& filePath);

/**
 * @brief Reports a failed save through the installed critical-message presenter.
 * @param parent Parent widget for the message.
 * @param filePath Destination that was not saved.
 * @param error Writer diagnostic shown as message detail.
 */
void saveFailed(QWidget* parent, const QString& filePath, const QString& error);
}
