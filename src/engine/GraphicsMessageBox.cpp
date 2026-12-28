#include "engine/GraphicsMessageBox.h"

#include <QCoreApplication>
#include <QMessageBox>

#include <utility>

namespace
{
GraphicsEngineMessageBox::Presenter presenter;
}

namespace GraphicsEngineMessageBox
{
Presenter setPresenter(Presenter newPresenter)
{
    return std::exchange(presenter, std::move(newPresenter));
}

void information(QWidget* parent, const QString& title, const QString& text)
{
    if (presenter.information)
    {
        presenter.information(parent, title, text);
        return;
    }

    QMessageBox::information(parent, title, text);
}

void critical(QWidget* parent, const QString& title, const QString& text, const QString& detail)
{
    if (presenter.critical)
    {
        presenter.critical(parent, title, text, detail);
        return;
    }

    QMessageBox message(QMessageBox::Critical, title, text, QMessageBox::Ok, parent);
    if (!detail.isEmpty()) message.setDetailedText(detail);
    message.exec();
}

bool confirmReplace(QWidget* parent, const QString& filePath)
{
    const QString title = QCoreApplication::translate("GraphicsEngine", "Replace file");
    const QString text = QCoreApplication::translate(
        "GraphicsEngine", "The file \"%1\" already exists. Do you want to replace it?")
        .arg(filePath);
    if (presenter.question) return presenter.question(parent, title, text);

    return QMessageBox::question(parent, title, text, QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
        == QMessageBox::Yes;
}

void saveFailed(QWidget* parent, const QString& filePath, const QString& error)
{
    critical(parent,
             QCoreApplication::translate("GraphicsEngine", "Save failed"),
             QCoreApplication::translate(
                 "GraphicsEngine", "The file \"%1\" could not be saved. Any existing file at that path was not changed.")
                 .arg(filePath),
             error);
}
}
