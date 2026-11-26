#pragma once

#include <QObject>
#include <memory>

class GraphicsViewer;
class QWidget;

/** Connects measurement experiments to the live harness's existing engine and views. */
class LiveMeasurementScenario final : public QObject
{
public:
    LiveMeasurementScenario(GraphicsViewer* engine, QWidget* harness);
    ~LiveMeasurementScenario() override;
    /** Enables the scenario; optional seeding uses native context actions. */
    void setEnabled(bool enabled, bool seed = false);
    /** Verifies native harness interactions and captures the existing window. */
    void runSmoke(const QString& captureDirectory);

private:
    struct State;
    std::unique_ptr<State> m_state;
};
