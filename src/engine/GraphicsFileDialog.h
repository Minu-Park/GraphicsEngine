#pragma once

#include <QFileDialog>
#include <QString>
#include <QWidget>

#include <functional>

namespace GraphicsEngineFileDialog {

struct Presenter {
    std::function<QString(QWidget*, const QString&, const QString&, const QString&)> openFileName;
    std::function<QString(QWidget*, const QString&, const QString&, const QString&, QString*)> saveFileName;
};

void setPresenter(Presenter presenter);

QString openFileName(
    QWidget* parent,
    const QString& title,
    const QString& directory,
    const QString& filter);

QString saveFileName(
    QWidget* parent,
    const QString& title,
    const QString& filePath,
    const QString& filter,
    QString* selectedFilter = nullptr);

} // namespace GraphicsEngineFileDialog
