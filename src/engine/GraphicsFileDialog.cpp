#include "engine/GraphicsFileDialog.h"

namespace {
GraphicsEngineFileDialog::Presenter presenter;
}

void GraphicsEngineFileDialog::setPresenter(Presenter newPresenter) {
    presenter = std::move(newPresenter);
}

QString GraphicsEngineFileDialog::openFileName(
    QWidget* parent,
    const QString& title,
    const QString& directory,
    const QString& filter) {
    if (presenter.openFileName) {
        return presenter.openFileName(parent, title, directory, filter);
    }

    QFileDialog dialog(parent, title, directory, filter);
    dialog.setOption(QFileDialog::DontUseNativeDialog, true);
    dialog.setFileMode(QFileDialog::ExistingFile);
    dialog.setAcceptMode(QFileDialog::AcceptOpen);
    return dialog.exec() == QDialog::Accepted ? dialog.selectedFiles().value(0) : QString{};
}

QString GraphicsEngineFileDialog::saveFileName(
    QWidget* parent,
    const QString& title,
    const QString& filePath,
    const QString& filter,
    QString* selectedFilter) {
    if (presenter.saveFileName) {
        return presenter.saveFileName(parent, title, filePath, filter, selectedFilter);
    }

    QFileDialog dialog(parent, title, filePath, filter);
    dialog.setOption(QFileDialog::DontUseNativeDialog, true);
    dialog.setFileMode(QFileDialog::AnyFile);
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setOption(QFileDialog::DontConfirmOverwrite, false);
    if (dialog.exec() != QDialog::Accepted) {
        return {};
    }
    if (selectedFilter) {
        *selectedFilter = dialog.selectedNameFilter();
    }
    return dialog.selectedFiles().value(0);
}
