#include "engine/GraphicsMessageBox.h"

#include <QMessageBox>

#include <utility>

namespace
{
GraphicsEngineMessageBox::Presenter presenter;
}

namespace GraphicsEngineMessageBox
{
void setPresenter(Presenter newPresenter)
{
    presenter = std::move(newPresenter);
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

void critical(QWidget* parent, const QString& title, const QString& text)
{
    if (presenter.critical)
    {
        presenter.critical(parent, title, text);
        return;
    }

    QMessageBox::critical(parent, title, text);
}
}
