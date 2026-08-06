#include "engine/settings/GraphicsSettingsPanel.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QGroupBox>
#include <QLabel>
#include <QPushButton>
#include <QSignalSpy>
#include <QTabWidget>
#include <QToolButton>
#include <QtTest/QtTest>

class GraphicsSettingsPanelTests final : public QObject
{
    Q_OBJECT

private slots:
    void usesPanelShellContract()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});

        QCOMPARE(panel.objectName(), QStringLiteral("GraphicsSettingsPanel"));
        QVERIFY(panel.findChild<QWidget*>(QStringLiteral("GraphicsSettingsPanelHeader")) != nullptr);
        QVERIFY(panel.findChild<QLabel*>(QStringLiteral("GraphicsSettingsPanelTitle")) != nullptr);
        QVERIFY(panel.findChild<QToolButton*>(QStringLiteral("GraphicsSettingsPanelCloseButton")) != nullptr);
        QVERIFY(panel.findChildren<QGroupBox*>().isEmpty());
        QVERIFY(panel.findChildren<QDialogButtonBox*>().isEmpty());

        auto* tabs = panel.findChild<QTabWidget*>(QStringLiteral("GraphicsSettingsPanelTabs"));
        QVERIFY(tabs != nullptr);
        QCOMPARE(tabs->tabText(0), QStringLiteral("Display"));
        QCOMPARE(tabs->tabText(1), QStringLiteral("Range 2D"));
        QCOMPARE(tabs->tabText(2), QStringLiteral("Surface"));
        QCOMPARE(tabs->tabText(3), QStringLiteral("Point Cloud"));
        QVERIFY(panel.findChild<QWidget*>(QStringLiteral("GraphicsSettingsRangeMappingScalarFieldName")) == nullptr);
        QVERIFY(panel.findChild<QWidget*>(QStringLiteral("GraphicsSettingsSurfaceMappingScalarFieldName")) == nullptr);
        QVERIFY(panel.findChild<QWidget*>(QStringLiteral("GraphicsSettingsPointCloudMappingScalarFieldName")) == nullptr);

        const QStringList mappingNames{
            QStringLiteral("GraphicsSettingsRangeMappingScalarSource"),
            QStringLiteral("GraphicsSettingsSurfaceMappingScalarSource"),
            QStringLiteral("GraphicsSettingsPointCloudMappingScalarSource")};
        for (const QString& name : mappingNames)
        {
            auto* scalarSource = panel.findChild<QComboBox*>(name);
            QVERIFY(scalarSource != nullptr);
            QVERIFY(scalarSource->findData(static_cast<int>(ScalarFieldSource::Height)) < 0);
        }
        QVERIFY(panel.findChild<QWidget*>(QStringLiteral("GraphicsSettingsSurfaceBackfaceCulling")) == nullptr);
        QVERIFY(panel.findChild<QWidget*>(QStringLiteral("GraphicsSettingsPointCloudSpheres")) == nullptr);
        QVERIFY(panel.findChild<QWidget*>(QStringLiteral("GraphicsSettingsPointCloudLighting")) == nullptr);
        QCOMPARE(panel.minimumWidth(), 288);

        const auto scalarSpinBoxes = panel.findChildren<QDoubleSpinBox*>();
        QVERIFY(!scalarSpinBoxes.isEmpty());
        for (const auto* spinBox : scalarSpinBoxes)
        {
            QCOMPARE(spinBox->decimals(), 3);
            QCOMPARE(spinBox->minimumWidth(), 112);
        }

        QSignalSpy closeSpy(&panel, &GraphicsSettingsPanel::closeRequested);
        panel.findChild<QToolButton*>(QStringLiteral("GraphicsSettingsPanelCloseButton"))->click();
        QCOMPARE(closeSpy.count(), 1);
    }

    void fixedRangeRowsDoNotInflatePanelWidth()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        const int beforeWidth = panel.sizeHint().width();

        auto* rangeMode = panel.findChild<QComboBox*>(
            QStringLiteral("GraphicsSettingsRangeMappingScalarRangeMode"));
        QVERIFY(rangeMode != nullptr);
        const int fixedIndex = rangeMode->findData(static_cast<int>(ScalarRangeMode::Fixed));
        QVERIFY(fixedIndex >= 0);
        rangeMode->setCurrentIndex(fixedIndex);
        QCoreApplication::processEvents();

        QVERIFY(!panel.findChild<QDoubleSpinBox*>(
                      QStringLiteral("GraphicsSettingsRangeMappingFixedMin"))->isHidden());
        QVERIFY(!panel.findChild<QDoubleSpinBox*>(
                      QStringLiteral("GraphicsSettingsRangeMappingFixedMax"))->isHidden());
        QCOMPARE(panel.sizeHint().width(), beforeWidth);
    }

    void changesApplyImmediately()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        int applyCount = 0;
        connect(&panel,
                &GraphicsSettingsPanel::settingsApplied,
                &panel,
                [&applyCount](const GraphicsDisplayOptions&,
                              const RangeImageDisplayOptions&,
                              const SurfaceRenderOptions&,
                              const PointCloudRenderOptions&)
                {
                    ++applyCount;
                });

        auto* colorMap = panel.findChild<QComboBox*>(
            QStringLiteral("GraphicsSettingsSurfaceMappingColorMap"));
        QVERIFY(colorMap != nullptr);
        const int turboIndex = colorMap->findData(static_cast<int>(ColorMap::Turbo));
        QVERIFY(turboIndex >= 0);
        colorMap->setCurrentIndex(turboIndex);

        auto* opacity = panel.findChild<QDoubleSpinBox*>(
            QStringLiteral("GraphicsSettingsSurfaceOpacity"));
        QVERIFY(opacity != nullptr);
        opacity->setValue(0.5);

        QVERIFY(applyCount >= 2);
    }

};

QTEST_MAIN(GraphicsSettingsPanelTests)

#include "GraphicsSettingsPanelTests.moc"
