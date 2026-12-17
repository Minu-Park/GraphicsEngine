#pragma once

#include <QMainWindow>

#include <memory>

namespace ge::workbench {

class WorkbenchAdapter;

class WorkbenchWindow final : public QMainWindow
{
public:
    explicit WorkbenchWindow(QWidget* parent = nullptr);
    ~WorkbenchWindow() override;

    WorkbenchAdapter& adapter() noexcept { return *m_adapter; }

private:
    std::unique_ptr<WorkbenchAdapter> m_adapter;
};

} // namespace ge::workbench
