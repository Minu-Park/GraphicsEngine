#include "engine/GraphicsViewer.h"
#include "engine/GraphicsImageQtAdapter.h"
#include "engine/settings/GraphicsSettingsDialog.h"
#include "engine/settings/GraphicsSettingsPanel.h"

#ifdef GRAPHICSENGINE_SETTINGS_HAS_DESIGNSYSTEM
#include "DesignSystem.h"
#endif
#include <QDir>
#include <QScrollArea>
#include <QScrollBar>
#include <QPainter>
#include <QPointer>
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QSpinBox>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSizePolicy>
#include <QSplitter>
#include <QToolBar>
#include <QVBoxLayout>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QtTest/QtTest>

#include <limits>
#include <memory>

namespace {
/** Saves a review capture when GE_SETTINGS_CAPTURE_DIR is set. */
void captureForReview(QWidget& widget, const QString& name)
{
    const QString dir = qEnvironmentVariable("GE_SETTINGS_CAPTURE_DIR");
    if (dir.isEmpty()) return;
    QVERIFY(QDir().mkpath(dir));
    QCoreApplication::processEvents();
    QVERIFY(widget.grab().save(dir + "/" + name + ".png"));
}

GraphicsFrame makeSingleImageFrame(const std::string& id, const int gray)
{
    GraphicsFrameAssembler builder;
    QImage image(4, 4, QImage::Format_Grayscale8);
    image.fill(static_cast<uchar>(gray));
    builder.addImage(id, graphicsImageFromQImage(builder, image).value(), "Image", "");
    return std::move(builder).publish().value();
}

GraphicsFrame makeRangeImageFrame()
{
    GraphicsFrameAssembler builder;
    QImage image(4, 4, QImage::Format_Grayscale8);
    image.fill(20);
    builder.addImage("image.b", graphicsImageFromQImage(builder, image).value(), "Image", "");
    RangeFrame range;
    range.width = 4;
    range.height = 4;
    range.xyCoordinateMode = RangeFrameXYCoordinateMode::UniformPhysical;
    range.xScale = 0.1;
    range.yScale = 0.1;
    auto z = builder.reserve<float>(16).value();
    for (std::size_t i = 0; i < 16; ++i)
    {
        z.data()[i] = 10.0F + static_cast<float>(i);
    }
    range.zValues = builder.seal(std::move(z));
    auto intensity = builder.reserve<float>(16).value();
    for (std::size_t i = 0; i < 16; ++i)
    {
        intensity.data()[i] = 20.0F + static_cast<float>(i);
    }
    range.intensity = builder.seal(std::move(intensity));
    builder.addRange("range.a", std::move(range), "Range", "");
    return std::move(builder).publish().value();
}

QAction* settingsActionOf(GraphicsViewer& viewer)
{
    for (QAction* action : viewer.findChildren<QAction*>())
    {
        if (action != nullptr && action->text() == QStringLiteral("Settings"))
        {
            return action;
        }
    }
    return nullptr;
}

void triggerSettings(GraphicsViewer& viewer)
{
    QAction* action = settingsActionOf(viewer);
    Q_ASSERT(action != nullptr);
    action->trigger();
}

GraphicsSettingsPanel* panelInDialog(QDialog* dialog)
{
    return dialog != nullptr ? dialog->findChild<GraphicsSettingsPanel*>() : nullptr;
}
} // namespace

class GraphicsSettingsPanelTests final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
#ifdef GRAPHICSENGINE_SETTINGS_HAS_DESIGNSYSTEM
        if (!qEnvironmentVariableIsSet("GE_SETTINGS_PLAIN_QT")) Playground::UI::installDesignSystem(*qApp);
#endif
    }

    void frameResourceApplyAndObservationOrdering()
    {
        auto context = GraphicsFrameContext::local();
        GraphicsViewer viewer(context);
        viewer.openSettingsDialog();
        QVERIFY(viewer.settingsDialog() != nullptr);
        auto* panelWidget = viewer.settingsDialog()->findChild<GraphicsSettingsPanel*>();
        QVERIFY(panelWidget);
        auto& panel = *panelWidget;
        auto* requested = panel.findChild<QLineEdit*>("GraphicsSettingsRequestedFrameCapacity");
        auto* apply = panel.findChild<QPushButton*>("GraphicsSettingsApplyFrameResources");
        auto* effective = panel.findChild<QLabel*>("GraphicsSettingsEffectiveFrameCapacity");
        auto* available = panel.findChild<QLabel*>("GraphicsSettingsAvailableFrameBuffers");
        auto* budget = panel.findChild<QLabel*>("GraphicsSettingsGlobalFrameBudget");
        auto* invalid = panel.findChild<QLabel*>("GraphicsSettingsFrameResourceValidation");
        auto* notApplicable = panel.findChild<QLabel*>("GraphicsSettingsFrameResourceNotApplicable");
        auto* unavailable = panel.findChild<QLabel*>("GraphicsSettingsFrameResourceUnavailable");
        auto* monitor = panel.findChild<QCheckBox*>("GraphicsSettingsLimitToMonitorRefresh");
        QVERIFY(requested && apply && effective && available && budget && invalid && notApplicable && unavailable && monitor);

        std::vector<GraphicsFrameResourceRequest> requests;
        connect(&viewer, &GraphicsViewer::frameResourceRequestApplied, &panel,
                [&](const auto& value) { requests.push_back(value); });
        QCOMPARE(requested->text(), QStringLiteral("16"));
        QVERIFY(!requested->isEnabled() && !apply->isEnabled());
        QVERIFY(!notApplicable->isHidden());
        QVERIFY(unavailable->isHidden() && effective->isHidden());
        apply->click();
        QVERIFY(requests.empty());

        viewer.setFrameResourceBinding(true, 7U, 3U);
        panel.showGeneralPage();
        QVERIFY(requested->isEnabled() && apply->isEnabled());
        // Applicable with no snapshot: one caption replaces every readback row.
        QVERIFY(!unavailable->isHidden());
        QVERIFY(notApplicable->isHidden() && effective->isHidden());
        for (const auto* value : {"0", "4294967296", "12.5", "-8", " 2", "not a number"})
        {
            requested->setText(QString::fromLatin1(value));
            apply->click();
            QVERIFY(!invalid->isHidden());
            QVERIFY(requests.empty());
        }
        requested->setText(QStringLiteral("24"));
        monitor->toggle();
        QVERIFY(requests.empty());
        apply->click();
        QCOMPARE(requests.size(), std::size_t{1});
        QCOMPARE(requests.back().requestedFrameCapacity, std::uint32_t{24});
        QCOMPARE(requests.back().requestRevision, std::uint64_t{1});
        QCOMPARE(requests.back().bindingGeneration, std::uint64_t{7});
        QCOMPARE(requests.back().peerEpoch, std::optional<std::uint64_t>{3U});
        apply->click();
        QCOMPARE(requests.size(), std::size_t{1});

        GraphicsFrameResourceSnapshot snapshot{1U, 7U, 3U, 2U};
        snapshot.scopeLabel = "Capture";
        snapshot.effectiveFrameCapacity = 20U;
        snapshot.allocatedBuffers = 12U;
        QVERIFY(viewer.setFrameResourceSnapshot(snapshot));
        QCOMPARE(requested->text(), QStringLiteral("24"));
        QCOMPARE(effective->text(), QStringLiteral("20"));
        // Partial snapshot: rows stay aligned; missing values show a muted dash.
        QVERIFY(!effective->isHidden() && unavailable->isHidden());
        QCOMPARE(available->text(), QStringLiteral("—"));
        QCOMPARE(budget->text(), QStringLiteral("—"));

        auto older = snapshot;
        older.observationRevision = 1U;
        older.effectiveFrameCapacity = 99U;
        QVERIFY(!viewer.setFrameResourceSnapshot(older));
        QCOMPARE(effective->text(), QStringLiteral("20"));
        requested->setText(QStringLiteral("8"));
        apply->click();
        QCOMPARE(requests.size(), std::size_t{2});
        QCOMPARE(requests.back().requestRevision, std::uint64_t{2});
        QCOMPARE(requests.back().requestedFrameCapacity, std::uint32_t{8});
        // Applying resets the snapshot, so the single caption returns.
        QVERIFY(!unavailable->isHidden() && effective->isHidden());
        QVERIFY(!viewer.setFrameResourceSnapshot(snapshot));
        snapshot.requestRevision = 2U;
        snapshot.observationRevision = 3U;
        snapshot.effectiveFrameCapacity = 4U;
        QVERIFY(viewer.setFrameResourceSnapshot(snapshot));
        QCOMPARE(effective->text(), QStringLiteral("4"));
        snapshot.observationRevision++;
        snapshot.bindingGeneration++;
        QVERIFY(!viewer.setFrameResourceSnapshot(snapshot));
        --snapshot.bindingGeneration;
        snapshot.peerEpoch = 4U;
        QVERIFY(!viewer.setFrameResourceSnapshot(snapshot));
        QCOMPARE(requested->text(), QStringLiteral("8"));

        requested->setText(QStringLiteral("4294967295"));
        apply->click();
        QCOMPARE(requests.size(), std::size_t{3});
        QCOMPARE(requests.back().requestedFrameCapacity, (std::numeric_limits<std::uint32_t>::max)());
        viewer.setFrameResourceBinding(false, 8U, std::nullopt);
        apply->click();
        QCOMPARE(requests.size(), std::size_t{3});
        QVERIFY(!requested->isEnabled() && !apply->isEnabled());
        QVERIFY(!notApplicable->isHidden() && unavailable->isHidden() && effective->isHidden());
        QVERIFY(!viewer.setFrameResourceSnapshot(snapshot));
    }

    void frameResourceReadbackCollapsePartialAndMemory()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        auto* requested = panel.findChild<QLineEdit*>("GraphicsSettingsRequestedFrameCapacity");
        auto* apply = panel.findChild<QPushButton*>("GraphicsSettingsApplyFrameResources");
        auto* notApplicable = panel.findChild<QLabel*>("GraphicsSettingsFrameResourceNotApplicable");
        auto* unavailable = panel.findChild<QLabel*>("GraphicsSettingsFrameResourceUnavailable");
        auto* scope = panel.findChild<QLabel*>("GraphicsSettingsFrameResourceScope");
        auto* effective = panel.findChild<QLabel*>("GraphicsSettingsEffectiveFrameCapacity");
        auto* allocated = panel.findChild<QLabel*>("GraphicsSettingsAllocatedFrameBuffers");
        auto* budget = panel.findChild<QLabel*>("GraphicsSettingsGlobalFrameBudget");
        auto* charge = panel.findChild<QLabel*>("GraphicsSettingsGlobalFrameCharge");
        QVERIFY(requested && apply && notApplicable && unavailable && scope && effective && allocated && budget && charge);

        // Not applicable: input/Apply disabled, caption shown, rows hidden.
        QVERIFY(!requested->isEnabled() && !apply->isEnabled());
        QVERIFY(!notApplicable->isHidden() && unavailable->isHidden() && effective->isHidden());

        panel.setFrameResourceBinding(true, 1U, std::nullopt);
        QVERIFY(requested->isEnabled() && apply->isEnabled());
        // No snapshot at all: every value missing, so the single caption shows.
        QVERIFY(!unavailable->isHidden() && effective->isHidden());
        QCOMPARE(unavailable->text(), QStringLiteral("Values unavailable until the class binding is ready."));

        // A scope-only snapshot is still all-values-missing: caption carries the scope.
        GraphicsFrameResourceSnapshot scoped;
        scoped.bindingGeneration = 1U;
        scoped.observationRevision = 1U;
        scoped.scopeLabel = "Class binding deferred";
        QVERIFY(panel.setFrameResourceSnapshot(scoped));
        QVERIFY(!unavailable->isHidden() && effective->isHidden());
        QVERIFY(unavailable->text().contains(QStringLiteral("Class binding deferred")));

        // Partial snapshot: rows return, missing values are a muted dash with a tooltip.
        auto partial = scoped;
        partial.observationRevision = 2U;
        partial.effectiveFrameCapacity = 20U;
        QVERIFY(panel.setFrameResourceSnapshot(partial));
        QVERIFY(unavailable->isHidden() && !effective->isHidden());
        QCOMPARE(effective->text(), QStringLiteral("20"));
        QVERIFY(effective->toolTip().contains(QStringLiteral("may actually hold")));
        QCOMPARE(allocated->text(), QStringLiteral("—"));
        QCOMPARE(allocated->toolTip(), QStringLiteral("Not yet reported by the bound class."));
        QCOMPARE(budget->text(), QStringLiteral("—"));

        // Full snapshot: memory abbreviates in place, exact bytes stay in the tooltip.
        auto full = partial;
        full.observationRevision = 3U;
        full.allocatedBuffers = 12U;
        full.globalMemoryBudgetBytes = 4294967296ULL;
        full.allocatedMemoryBytes = 111U;
        QVERIFY(panel.setFrameResourceSnapshot(full));
        QCOMPARE(scope->text(), QStringLiteral("Class binding deferred"));
        QCOMPARE(allocated->text(), QStringLiteral("12"));
        QCOMPARE(budget->text(), QStringLiteral("4.0 GiB"));
        QVERIFY(budget->toolTip().contains(QStringLiteral("bytes")));
        QCOMPARE(charge->text(), QStringLiteral("111 bytes"));

        panel.setFrameResourceBinding(false, 2U, std::nullopt);
        QVERIFY(!requested->isEnabled() && !apply->isEnabled());
        QVERIFY(!notApplicable->isHidden() && unavailable->isHidden() && effective->isHidden());
    }

    void frameResourceScopeTooltipAndCapacityBounds()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        panel.resize(420, 640);
        panel.show();
        QApplication::processEvents();
        auto* requested = panel.findChild<QLineEdit*>("GraphicsSettingsRequestedFrameCapacity");
        auto* validation = panel.findChild<QLabel*>("GraphicsSettingsFrameResourceValidation");
        auto* scope = panel.findChild<QLabel*>("GraphicsSettingsFrameResourceScope");
        QVERIFY(requested && validation && scope);

        // Tooltip and validation derive from the same maximum constant.
        const auto maximum = (std::numeric_limits<std::uint32_t>::max)();
        const QString groupedMaximum = QStringLiteral("%L1").arg(static_cast<qulonglong>(maximum));
        QVERIFY2(requested->toolTip().contains(groupedMaximum), qPrintable(requested->toolTip()));
        QCOMPARE(validation->text(),
                 QStringLiteral("Enter a whole number from 1 to %1.").arg(maximum));

        // A long partial-application scope stays single-line at 420px; the full
        // text is carried verbatim by value and label tooltips.
        const QString longScope = QStringLiteral(
            "2 backing classes (alignment 8388608): applied 4096 of 5000 requested (metadata limit)");
        panel.setFrameResourceBinding(true, 1U, std::nullopt);
        GraphicsFrameResourceSnapshot snapshot;
        snapshot.bindingGeneration = 1U;
        snapshot.observationRevision = 1U;
        snapshot.scopeLabel = longScope.toStdString();
        snapshot.effectiveFrameCapacity = 4100U;
        QVERIFY(panel.setFrameResourceSnapshot(snapshot));
        QApplication::processEvents();
        QCOMPARE(scope->text(), longScope);
        QVERIFY(!scope->wordWrap());
        // Single-line oracle independent of style/font metrics: the long
        // scope value must be exactly as tall as the short sibling value.
        auto* effective = panel.findChild<QLabel*>("GraphicsSettingsEffectiveFrameCapacity");
        QVERIFY(effective != nullptr);
        QCOMPARE(scope->height(), effective->height());
        QCOMPARE(scope->sizeHint().height(), effective->sizeHint().height());
        QVERIFY2(scope->toolTip().contains(longScope), qPrintable(scope->toolTip()));
        QVERIFY(scope->toolTip().startsWith(QStringLiteral("Which binding the readback belongs to.")));
        QLabel* scopeFieldLabel = nullptr;
        for (QLabel* label : panel.findChildren<QLabel*>())
        {
            if (label->text() == QStringLiteral("Scope"))
                scopeFieldLabel = label;
        }
        QVERIFY(scopeFieldLabel != nullptr);
        QVERIFY2(scopeFieldLabel->toolTip().contains(longScope), qPrintable(scopeFieldLabel->toolTip()));
    }

    void settingsEditorsExposeSupportedContractBounds()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        const auto verify = [&](const char* name, double minimum, double maximum) {
            const auto* spin = panel.findChild<QDoubleSpinBox*>(name);
            QVERIFY(spin);
            QCOMPARE(spin->minimum(), minimum); QCOMPARE(spin->maximum(), maximum);
        };
        verify("GraphicsSettingsRainbowRangeMinimum", -1e12, 1e12);
        verify("GraphicsSettingsRainbowRangeMaximum", -1e12, 1e12);
        verify("GraphicsSettingsSurfaceOpacity", 0, 1);
        verify("GraphicsSettingsPointCloudOpacity", 0, 1);
        verify("GraphicsSettingsPointCloudPointSize", 1, 100);
        verify("GraphicsSettingsImageScalarMinimum", -1e38, 1e38);
        verify("GraphicsSettingsImageScalarMaximum", -1e38, 1e38);

        // Independent expected values: GraphicsPresentationConfig accepts 1..10
        // frames and a 64 MiB..16 GiB pending cap.
        const auto verifyCount = [&](const char* name, int minimum, int maximum) {
            const auto* spin = panel.findChild<QSpinBox*>(name);
            QVERIFY(spin);
            QCOMPARE(spin->minimum(), minimum); QCOMPARE(spin->maximum(), maximum);
        };
        verifyCount("GraphicsSettingsMaxPendingFrames", 1, 10);
        verifyCount("GraphicsSettingsMaxPendingMiB", 64, 16 * 1024);
    }

    void allSectionsShareLayoutRoles()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        const auto forms = panel.findChildren<QFormLayout*>();
        QVERIFY(!forms.isEmpty());
        for (auto* form : forms) {
            QCOMPARE(form->property("layoutRole").toString(), QStringLiteral("label-form"));
            QCOMPARE(form->labelAlignment(), Qt::AlignLeft | Qt::AlignVCenter);
            QCOMPARE(form->parentWidget()->layout()->property("layoutRole").toString(),
                     QStringLiteral("section"));
        }
    }

    void presentationRowsDeclareActionsRoleAndCeilingStaysCpp()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        auto* pendingSpin = panel.findChild<QSpinBox*>("GraphicsSettingsMaxPendingMiB");
        QVERIFY(pendingSpin);
        auto* pendingRow = pendingSpin->parentWidget();
        QVERIFY(pendingRow && pendingRow->layout());
        QCOMPARE(pendingRow->layout()->property("layoutRole").toString(), QStringLiteral("actions"));

        auto* perSource = panel.findChild<QWidget*>("GraphicsSettingsPresentationPerSource");
        QVERIFY(perSource && perSource->layout());
        QCOMPARE(perSource->layout()->property("layoutRole").toString(), QStringLiteral("actions"));

    }

    void settingsLayoutAndScreenshots()
    {
        const QString captureDir = qEnvironmentVariable("GE_SETTINGS_CAPTURE_DIR");
        if (!captureDir.isEmpty()) QVERIFY(QDir().mkpath(captureDir));
        GraphicsSettingsPanel panel({}, {}, {}, {});
        panel.resize(420, 1100);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        auto* tabs = panel.findChild<QTabWidget*>("GraphicsSettingsPanelTabs");
        QVERIFY(tabs);
        QImage overview(2100, 1100, QImage::Format_ARGB32_Premultiplied);
        overview.fill(Qt::white);
        const QStringList names = {"general", "color", "surface", "point-cloud", "diagnostics"};
        for (int index = 0; index < tabs->count(); ++index) {
            tabs->setCurrentIndex(index);
            QCoreApplication::processEvents();
            for (auto* scroll : panel.findChildren<QScrollArea*>()) {
                if (scroll->isVisible()) QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
            }
#ifdef GRAPHICSENGINE_SETTINGS_HAS_DESIGNSYSTEM
            if (!qEnvironmentVariableIsSet("GE_SETTINGS_PLAIN_QT")) {
                int labelWidth = -1;
                for (auto* form : panel.findChildren<QFormLayout*>()) {
                    QCOMPARE(form->spacing(), 8);
                    QCOMPARE(form->contentsMargins(), QMargins(0, 0, 0, 0));
                    for (int row = 0; row < form->rowCount(); ++row) {
                        auto* item = form->itemAt(row, QFormLayout::LabelRole);
                        if (!item || !item->widget()) continue;
                        if (labelWidth < 0) labelWidth = item->widget()->minimumWidth();
                        QCOMPARE(item->widget()->minimumWidth(), labelWidth);
                    }
                }
            }
#endif
            if (!captureDir.isEmpty()) {
                const auto capture = panel.grab();
                QVERIFY(capture.save(captureDir + "/" + names[index] + ".png"));
                QPainter painter(&overview);
                painter.drawPixmap(QRect(index * 420, 0, 420, 1100), capture);
            }
        }
        if (!captureDir.isEmpty()) QVERIFY(overview.save(captureDir + "/overview.png"));
        // Revealed manual fields must preserve the same column and narrow-panel bounds.
        panel.findChild<QComboBox*>("GraphicsSettingsColorMappingColorBy")->setCurrentIndex(2);
        panel.findChild<QComboBox*>("GraphicsSettingsRainbowRangeMode")->setCurrentIndex(1);
        panel.findChild<QCheckBox*>("GraphicsSettingsImageScalarAuto")->setChecked(false);
        tabs->setCurrentIndex(1);
        QCoreApplication::processEvents();
        if (!captureDir.isEmpty()) QVERIFY(panel.grab().save(captureDir + "/color-manual.png"));
        panel.setFrameResourceBinding(true, 1U, std::nullopt);
        QVERIFY(panel.setFrameResourceSnapshot({0U, 1U, std::nullopt, 1U, "Acquisition", 20U, 12U}));
        for (int width : {420, 480}) {
            panel.resize(width, 640);
            QTRY_COMPARE(panel.width(), width);
            for (int index = 0; index < tabs->count(); ++index) {
                tabs->setCurrentIndex(index);
                QCoreApplication::processEvents();
                for (auto* scroll : panel.findChildren<QScrollArea*>())
                    if (scroll->isVisible()) QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
                if (!captureDir.isEmpty())
                    QVERIFY(panel.grab().save(captureDir + "/" + names[index] + "-" + QString::number(width) + ".png"));
            }
        }
    }

    void presentationSettingsAndCountersUseSeparatePaths()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        auto* limiter = panel.findChild<QCheckBox*>("GraphicsSettingsLimitToMonitorRefresh");
        QVERIFY(limiter != nullptr);
        QVERIFY(limiter->isChecked());
        QSignalSpy applied(&panel, &GraphicsSettingsPanel::settingsApplied);
        limiter->setChecked(false);
        QCOMPARE(applied.size(), 1);
        QVERIFY(!qvariant_cast<GraphicsDisplayOptions>(applied.last().at(0)).limitToMonitorRefresh);
        GraphicsDisplayOptions options;
        options.presentation.policy = GraphicsDisplayQueuePolicy::Ordered;
        options.presentation.maxPendingFrames = 3;
        options.presentation.maxPendingBytes = 128ull << 20;
        panel.setOptions(options, {}, {}, {});
        QVERIFY(limiter->isChecked());
        QCOMPARE(applied.size(), 1);

        // Another setting's apply must round-trip the presentation config unchanged.
        limiter->setChecked(false);
        QCOMPARE(applied.size(), 2);
        QVERIFY(qvariant_cast<GraphicsDisplayOptions>(applied.last().at(0)).presentation
                == options.presentation);

        GraphicsPresentationStats stats;
        stats.input = 100;
        stats.coalesced = 20;
        stats.presented = 60;
        stats.staleDiscarded = 3;
        stats.cancelled = 4;
        stats.skipped = 5;
        stats.queueDepth = 8;
        stats.maxQueueDepth = 9;
        panel.setPresentationStats(stats);
        auto* table = panel.findChild<QTableWidget*>("GraphicsSettingsPresentationStatsTable");
        QVERIFY(table);
        QCOMPARE(table->rowCount(), 17);
        QCOMPARE(table->columnCount(), 2);
        QCOMPARE(table->editTriggers(), QAbstractItemView::NoEditTriggers);
        const QStringList values = {"100", "20", "60", "3", "4", "5", "8", "9"};
        for (int row = 0; row < values.size(); ++row) {
            QCOMPARE(table->item(row, 1)->text(), values[row]);
            QCOMPARE(table->item(row, 1)->textAlignment(), int(Qt::AlignRight | Qt::AlignVCenter));
        }
        QCOMPARE(applied.size(), 2);
    }

    void presentationControlsRoundTrip()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        auto* policy = panel.findChild<QComboBox*>("GraphicsSettingsPresentationPolicy");
        auto* frames = panel.findChild<QSpinBox*>("GraphicsSettingsMaxPendingFrames");
        auto* pending = panel.findChild<QSpinBox*>("GraphicsSettingsMaxPendingMiB");
        QVERIFY(policy && frames && pending);
        // Defaults follow GraphicsPresentationConfig; Strict is not offered.
        QCOMPARE(policy->count(), 2);
        QCOMPARE(policy->currentText(), QStringLiteral("Latest only (live)"));
        QCOMPARE(frames->value(), 4);
        QCOMPARE(pending->value(), 4096);
        QCOMPARE(pending->minimum(), 64);
        QCOMPARE(pending->maximum(), 16384);
        QCOMPARE(pending->singleStep(), 64);

        GraphicsDisplayOptions options;
        options.presentation.policy = GraphicsDisplayQueuePolicy::Ordered;
        options.presentation.maxPendingFrames = 3;
        // Not a whole MiB, and a ceiling above the spin box range.
        options.presentation.maxPendingBytes = (100ull << 20) + 5U;
        panel.setOptions(options, {}, {}, {});
        QCOMPARE(policy->currentText(), QStringLiteral("Ordered"));
        QCOMPARE(frames->value(), 3);
        QCOMPARE(pending->value(), 100);

        QSignalSpy applied(&panel, &GraphicsSettingsPanel::settingsApplied);
        panel.findChild<QCheckBox*>("GraphicsSettingsLimitToMonitorRefresh")->toggle();
        QCOMPARE(applied.size(), 1);
        QVERIFY(qvariant_cast<GraphicsDisplayOptions>(applied.last().at(0)).presentation
                == options.presentation);

        frames->setValue(5);
        QCOMPARE(applied.size(), 2);
        auto presentation = qvariant_cast<GraphicsDisplayOptions>(applied.last().at(0)).presentation;
        QCOMPARE(presentation.maxPendingFrames, 5U);
        QCOMPARE(presentation.maxPendingBytes, options.presentation.maxPendingBytes);
        QVERIFY(presentation.isValid());

        policy->setCurrentIndex(0);
        pending->setValue(512);
        presentation = qvariant_cast<GraphicsDisplayOptions>(applied.last().at(0)).presentation;
        QCOMPARE(presentation.policy, GraphicsDisplayQueuePolicy::LatestOnly);
        QCOMPARE(presentation.maxPendingBytes, 512ull << 20);
        QVERIFY(presentation.isValid());
    }

    void pendingCapChangesKeepConfigValid()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        auto* pending = panel.findChild<QSpinBox*>("GraphicsSettingsMaxPendingMiB");
        QVERIFY(pending);
        QSignalSpy applied(&panel, &GraphicsSettingsPanel::settingsApplied);
        pending->setValue(512);
        pending->setValue(4096);
        const auto presentation = qvariant_cast<GraphicsDisplayOptions>(applied.last().at(0)).presentation;
        QCOMPARE(presentation.maxPendingBytes, 4096ull << 20);
        QVERIFY(presentation.isValid());
    }

    void maxPendingFramesDisabledForLatestOnly()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        auto* policy = panel.findChild<QComboBox*>("GraphicsSettingsPresentationPolicy");
        auto* frames = panel.findChild<QSpinBox*>("GraphicsSettingsMaxPendingFrames");
        QVERIFY(policy && frames);
        QVERIFY(!frames->isEnabled());
        policy->setCurrentIndex(policy->findText(QStringLiteral("Ordered")));
        QVERIFY(frames->isEnabled());
        policy->setCurrentIndex(policy->findText(QStringLiteral("Latest only (live)")));
        QVERIFY(!frames->isEnabled());
    }

    void byteCapBelowLastFrameWarns()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        panel.resize(380, 1000);
        panel.show();
        auto* pending = panel.findChild<QSpinBox*>("GraphicsSettingsMaxPendingMiB");
        auto* warning = panel.findChild<QLabel*>("GraphicsSettingsPresentationByteCapWarning");
        auto* status = panel.findChild<QLabel*>("GraphicsSettingsPresentationStatus");
        auto* effective = panel.findChild<QLabel*>("GraphicsSettingsPresentationEffective");
        QVERIFY(pending && warning && status && effective);

        GraphicsPresentationConfigState state;
        state.lastFrameBytes = 381ull << 20;
        panel.setPresentationConfigState(state);
        QVERIFY(warning->isHidden());
        QCOMPARE(status->text(), QStringLiteral("Effective"));
        // 1024 MiB + 2 x 381 MiB = 1786 MiB.
        QCOMPARE(effective->text(),
                 QStringLiteral("Effective depth 1 for the last frame (381 MiB) · worst-case retained 4.7 GiB"));

        // Typing a cap below the last frame previews exclusive admission before apply:
        // the frame is still accepted alone up to the 2048 MiB ceiling.
        QSignalSpy applied(&panel, &GraphicsSettingsPanel::settingsApplied);
        pending->setFocus();
        pending->selectAll();
        QTest::keyClicks(pending, QStringLiteral("256"));
        QCOMPARE(applied.size(), 0);
        QVERIFY(warning->isVisibleTo(&panel));
        QCOMPARE(warning->text(),
                 QStringLiteral("Frames of 381 MiB exceed the pending cap: each replaces its source's pending "
                                "frame and is rejected while another source has a frame pending."));
        // The 381 MiB frame may itself be pending: 3 x 381 MiB = 1143 MiB.
        QCOMPARE(effective->text(),
                 QStringLiteral("Effective depth 1 (exclusive) for the last frame (381 MiB) \u00b7 worst-case retained 1.1 GiB"));
        QCOMPARE(status->text(), QStringLiteral("Effective"));
        QCOMPARE(status->property("textRole").toString(), QStringLiteral("caption"));
        captureForReview(panel, "frame-queue-exclusive");

        QTest::keyClick(pending, Qt::Key_Return);
        QCOMPARE(applied.size(), 1);
        QCOMPARE(qvariant_cast<GraphicsDisplayOptions>(applied.last().at(0)).presentation.maxPendingBytes,
                 256ull << 20);
        auto* policy = panel.findChild<QComboBox*>("GraphicsSettingsPresentationPolicy");
        QVERIFY(policy);
        const auto appliedPresentation = [&applied] {
            return qvariant_cast<GraphicsDisplayOptions>(applied.last().at(0)).presentation;
        };
        // A policy change applies immediately and keeps the committed byte cap.
        policy->setCurrentIndex(policy->findText(QStringLiteral("Ordered")));
        QCOMPARE(applied.size(), 2);
        QCOMPARE(appliedPresentation().policy, GraphicsDisplayQueuePolicy::Ordered);
        QCOMPARE(appliedPresentation().maxPendingBytes, 256ull << 20);
        QCOMPARE(warning->text(),
                 QStringLiteral("Frames of 381 MiB exceed the pending cap: each is admitted alone and is "
                                "rejected while another frame is pending."));
        policy->setCurrentIndex(policy->findText(QStringLiteral("Latest only (live)")));
        QCOMPARE(applied.size(), 3);
        QCOMPARE(appliedPresentation().policy, GraphicsDisplayQueuePolicy::LatestOnly);
        pending->setValue(512);
        QCOMPARE(applied.size(), 4);
        QCOMPARE(appliedPresentation().maxPendingBytes, 512ull << 20);
        QVERIFY(!warning->isVisibleTo(&panel));
        QCOMPARE(effective->text(),
                 QStringLiteral("Effective depth 1 for the last frame (381 MiB) \u00b7 worst-case retained 1.2 GiB"));
    }

    void statusShowsPendingDuringDrain()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        auto* status = panel.findChild<QLabel*>("GraphicsSettingsPresentationStatus");
        QVERIFY(status);
        QCOMPARE(status->text(), QStringLiteral("Effective"));
        GraphicsPresentationConfigState state;
        state.pending = true;
        state.pendingReason = "ordered-drain";
        panel.setPresentationConfigState(state);
        QCOMPARE(status->text(), QStringLiteral("Pending: ordered-drain"));
        state.pendingReason.clear();
        panel.setPresentationConfigState(state);
        QCOMPARE(status->text(), QStringLiteral("Pending"));
        state.pending = false;
        panel.setPresentationConfigState(state);
        QCOMPARE(status->text(), QStringLiteral("Effective"));
    }

    void diagnosticsShowsNewCounters()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        auto* table = panel.findChild<QTableWidget*>("GraphicsSettingsPresentationStatsTable");
        auto* perSource = panel.findChild<QTableWidget*>("GraphicsSettingsPresentationPerSourceTable");
        auto* perSourceSection = panel.findChild<QWidget*>("GraphicsSettingsPresentationPerSource");
        QVERIFY(table && perSource && perSourceSection);
        QCOMPARE(table->property("tableRole").toString(), QStringLiteral("diagnostics"));
        QCOMPARE(perSource->property("tableRole").toString(), QStringLiteral("diagnostics"));
        QVERIFY(perSourceSection->isHidden());

        GraphicsPresentationStats stats;
        stats.rejectedCapacity = 3;
        stats.oversize = 1;
        stats.pendingBytes = 182ull << 20;
        stats.peakPendingBytes = 512ull << 20;
        stats.peakTransientPendingBytes = 768ull << 20;
        stats.retainedBytes = 381ull << 20;
        stats.oldestPendingAgeNs = 42000000U;
        stats.admissionWaitCount = 17;
        stats.admissionWaitMaxNs = 6800000U;
        stats.perSource = {{"a", 7800, 1960, 2, 5840}, {"", 4680, 1244, 2, 3435}};
        panel.setPresentationStats(stats);

        const QStringList names = {"Rejected: capacity", "Rejected: oversize", "Pending MiB", "Peak MiB",
            "Peak transient MiB", "Retained MiB", "Oldest pending age (ms)", "Admission wait (count)",
            "Admission wait (max ms)"};
        const QStringList values = {"3", "1", "182.0", "512.0", "768.0", "381.0", "42", "17", "6.8"};
        for (int index = 0; index < names.size(); ++index) {
            QCOMPARE(table->item(8 + index, 0)->text(), names[index]);
            QCOMPARE(table->item(8 + index, 1)->text(), values[index]);
        }

        QVERIFY(!perSourceSection->isHidden());
        QCOMPARE(perSource->rowCount(), 2);
        if (qEnvironmentVariableIsSet("GE_SETTINGS_CAPTURE_DIR")) {
            panel.resize(380, 900);
            panel.show();
            auto* tabs = panel.findChild<QTabWidget*>("GraphicsSettingsPanelTabs");
            QVERIFY(tabs);
            tabs->setCurrentIndex(tabs->count() - 1);
            captureForReview(panel, "diagnostics-per-source");
        }
        QCOMPARE(perSource->columnCount(), 5);
        const QStringList headers = {"Source", "Input", "Coalesced", "Rejected", "Presented"};
        for (int column = 0; column < headers.size(); ++column)
            QCOMPARE(perSource->horizontalHeaderItem(column)->text(), headers[column]);
        const QStringList first = {"a", "7800", "1960", "2", "5840"};
        for (int column = 0; column < first.size(); ++column)
            QCOMPARE(perSource->item(0, column)->text(), first[column]);
        QCOMPARE(perSource->item(1, 0)->text(), QStringLiteral("Default"));
        QCOMPARE(perSource->item(1, 4)->textAlignment(), int(Qt::AlignRight | Qt::AlignVCenter));

        stats.perSource.clear();
        panel.setPresentationStats(stats);
        QVERIFY(perSourceSection->isHidden());
        QCOMPARE(perSource->rowCount(), 0);
    }

    void resetCountersUsesSeparateCommand()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        auto* reset = panel.findChild<QPushButton*>("GraphicsSettingsResetPresentationStats");
        QVERIFY(reset);
        QSignalSpy requested(&panel, &GraphicsSettingsPanel::presentationStatsResetRequested);
        QSignalSpy applied(&panel, &GraphicsSettingsPanel::settingsApplied);
        reset->click();
        QCOMPARE(requested.size(), 1);
        QCOMPARE(applied.size(), 0);
    }

    void invalidScalarDraftDoesNotBlockOtherSettings()
    {
        GraphicsDisplayOptions initial;
        initial.imageScalarAutoRange = false;
        initial.imageScalarMinimum = 0; initial.imageScalarMaximum = 100;
        GraphicsSettingsPanel panel(initial, {}, {}, {});
        auto* low = panel.findChild<QDoubleSpinBox*>("GraphicsSettingsImageScalarMinimum");
        auto* high = panel.findChild<QDoubleSpinBox*>("GraphicsSettingsImageScalarMaximum");
        auto* automatic = panel.findChild<QCheckBox*>("GraphicsSettingsImageScalarAuto");
        QSignalSpy spy(&panel, &GraphicsSettingsPanel::settingsApplied);
        // Simulate the engine's synchronous accepted-settings echo.
        connect(&panel, &GraphicsSettingsPanel::settingsApplied, &panel,
            [&](const auto& display, const auto& range, const auto& surface, const auto& points) {
                QVERIFY(graphicsDisplayOptionsAreValid(display));
                panel.setOptions(display, range, surface, points);
            });
        low->setValue(200);
        QVERIFY(low->property("invalid").toBool());
        const auto check = [&] {
            const auto applied = qvariant_cast<GraphicsDisplayOptions>(spy.last().at(0));
            QCOMPARE(applied.imageScalarMinimum, 0.0);
            QCOMPARE(applied.imageScalarMaximum, 100.0);
            QCOMPARE(low->value(), 200.0);
        };
        panel.findChild<QCheckBox*>("GraphicsSettingsLimitToMonitorRefresh")->toggle(); check();
        QVERIFY(!qvariant_cast<GraphicsDisplayOptions>(spy.last().at(0)).limitToMonitorRefresh);
        for (const char* name : {"GraphicsSettingsMaxPendingFrames", "GraphicsSettingsMaxPendingMiB"}) {
            auto* spin = panel.findChild<QSpinBox*>(name); const int count = spy.size();
            spin->setValue(spin->value() + 1); QCOMPARE(spy.size(), count + 1); check();
        }
        for (const char* name : {"GraphicsSettingsLengthDisplayUnit", "GraphicsSettingsColorMappingColorBy"}) {
            auto* combo = panel.findChild<QComboBox*>(name); const int count = spy.size();
            combo->setCurrentIndex((combo->currentIndex() + 1) % combo->count());
            QCOMPARE(spy.size(), count + 1); check();
        }
        for (const char* name : {"GraphicsSettingsSurfaceOpacity", "GraphicsSettingsPointCloudPointSize"}) {
            auto* spin = panel.findChild<QDoubleSpinBox*>(name); const int count = spy.size();
            spin->setValue(QString(name).contains("Opacity") ? 0.5 : 2); QCOMPARE(spy.size(), count + 1); check();
        }
        const int count = spy.size();
        high->setValue(300);
        QCOMPARE(spy.size(), count + 1);
        QVERIFY(!low->property("invalid").toBool());
        QCOMPARE(qvariant_cast<GraphicsDisplayOptions>(spy.last().at(0)).imageScalarMinimum, 200.0);
        automatic->setChecked(true);
        QVERIFY(qvariant_cast<GraphicsDisplayOptions>(spy.last().at(0)).imageScalarAutoRange);
        automatic->setChecked(false);
        QVERIFY(!qvariant_cast<GraphicsDisplayOptions>(spy.last().at(0)).imageScalarAutoRange);
    }

    void scalarWindowControlsUseNativeBounds()
    {
        GraphicsDisplayOptions options; options.imageScalarAutoRange=false;
        options.imageScalarMinimum=-200; options.imageScalarMaximum=2.5;
        GraphicsSettingsPanel panel(options,{}, {},{});
        auto* automatic=panel.findChild<QCheckBox*>("GraphicsSettingsImageScalarAuto");
        auto* low=panel.findChild<QDoubleSpinBox*>("GraphicsSettingsImageScalarMinimum");
        auto* high=panel.findChild<QDoubleSpinBox*>("GraphicsSettingsImageScalarMaximum");
        QVERIFY(automatic && low && high); QVERIFY(!automatic->isChecked());
        QCOMPARE(low->value(),-200.0); QCOMPARE(high->value(),2.5); QVERIFY(low->isEnabled());
        QSignalSpy spy(&panel,&GraphicsSettingsPanel::settingsApplied);
        low->setValue(-150); QVERIFY(!spy.isEmpty());
        const auto changed=qvariant_cast<GraphicsDisplayOptions>(spy.last().at(0));
        QCOMPARE(changed.imageScalarMinimum,-150.0); QVERIFY(!changed.imageScalarAutoRange);
        automatic->setChecked(true); QVERIFY(!low->isEnabled()); QVERIFY(!high->isEnabled());
    }

    void usesPanelShellContract()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});

        QCOMPARE(panel.objectName(), QStringLiteral("GraphicsSettingsPanel"));
        QVERIFY(panel.findChild<QWidget*>(QStringLiteral("GraphicsSettingsPanelHeader")) == nullptr);
        QVERIFY(panel.findChild<QLayout*>(QStringLiteral("GraphicsSettingsPanelHeaderLayout")) == nullptr);
        QVERIFY(panel.findChild<QLabel*>(QStringLiteral("GraphicsSettingsPanelTitle")) == nullptr);
        QVERIFY(panel.findChild<QWidget*>(QStringLiteral("GraphicsSettingsPanelCloseButton")) == nullptr);
        QVERIFY(!panel.findChildren<QGroupBox*>().isEmpty());
        QVERIFY(panel.findChildren<QDialogButtonBox*>().isEmpty());
        QVERIFY(panel.findChild<QWidget*>(QStringLiteral("GraphicsSettingsFitOnUpdate")) == nullptr);

        auto* measurementSection = panel.findChild<QWidget*>(
            QStringLiteral("GraphicsSettingsMeasurementUnit"));
        QVERIFY(measurementSection != nullptr);
        auto* measurementGroup = qobject_cast<QGroupBox*>(measurementSection);
        QVERIFY(measurementGroup != nullptr);
        QCOMPARE(measurementGroup->title(), QStringLiteral("Measurement unit"));

        auto* tabs = panel.findChild<QTabWidget*>(QStringLiteral("GraphicsSettingsPanelTabs"));
        QVERIFY(tabs != nullptr);
        QCOMPARE(tabs->accessibleName(), QStringLiteral("Settings categories"));
        QCOMPARE(tabs->count(), 5);
        const QStringList categories = {"General", "Color", "Surface", "Point Cloud", "Diagnostics"};
        const QStringList pages = {"General", "Color", "Surface", "PointCloud", "Diagnostics"};
        const QList<QStringList> sections = {
            {"Presentation", "FrameResources", "MeasurementUnit"},
            {"ColorMapping", "ImageScalarRange", "RainbowRange"},
            {"SurfaceRendering"}, {"PointCloudRendering"}, {"PresentationDiagnostics"}
        };
        for (int index = 0; index < tabs->count(); ++index) {
            QCOMPARE(tabs->tabText(index), categories[index]);
            auto* scroll = qobject_cast<QScrollArea*>(tabs->widget(index));
            QVERIFY(scroll);
            QCOMPARE(scroll->widget()->objectName(), "GraphicsSettings" + pages[index] + "Page");
            for (const auto& section : sections[index])
                QVERIFY(scroll->widget()->findChild<QGroupBox*>("GraphicsSettings" + section));
            QCOMPARE(scroll->widget()->findChildren<QGroupBox*>().size(), sections[index].size());
        }
        QVERIFY(panel.findChild<QWidget*>(QStringLiteral("GraphicsSettingsRangeMappingScalarFieldName")) == nullptr);
        QVERIFY(panel.findChild<QWidget*>(QStringLiteral("GraphicsSettingsSurfaceMappingScalarFieldName")) == nullptr);
        QVERIFY(panel.findChild<QWidget*>(QStringLiteral("GraphicsSettingsPointCloudMappingScalarFieldName")) == nullptr);

        auto* colorBy = panel.findChild<QComboBox*>(
            QStringLiteral("GraphicsSettingsColorMappingColorBy"));
        QVERIFY(colorBy != nullptr);
        QCOMPARE(colorBy->count(), 3);
        QVERIFY(colorBy->findText(QStringLiteral("Automatic")) >= 0);
        QVERIFY(colorBy->findText(QStringLiteral("Original RGB")) >= 0);
        QVERIFY(colorBy->findText(QStringLiteral("Rainbow")) >= 0);
        QVERIFY(colorBy->toolTip().contains(QStringLiteral("otherwise")));
        auto* rainbowField = panel.findChild<QComboBox*>(
            QStringLiteral("GraphicsSettingsColorMappingRainbowField"));
        QVERIFY(rainbowField != nullptr);
        QCOMPARE(rainbowField->count(), 3);
        QVERIFY(rainbowField->findText(QStringLiteral("Height / Z")) >= 0);
        QVERIFY(rainbowField->findText(QStringLiteral("Intensity")) >= 0);
        QVERIFY(rainbowField->findText(QStringLiteral("Confidence")) >= 0);
        QVERIFY(rainbowField->findText(QStringLiteral("Current channel")) < 0);
        QVERIFY(rainbowField->findText(QStringLiteral("Scalar field")) < 0);
        QVERIFY(rainbowField->isHidden());
        QVERIFY(panel.findChild<QWidget*>(QStringLiteral("GraphicsSettingsColorMappingMissingDataFallback")) == nullptr);
        QVERIFY(panel.findChild<QToolButton*>(QStringLiteral("GraphicsSettingsColorMappingAdvancedToggle")) == nullptr);
        QVERIFY(panel.findChild<QWidget*>(QStringLiteral("GraphicsSettingsColorMappingInvalidColor")) == nullptr);
        auto* firstFrame = panel.findChild<QCheckBox*>(
            QStringLiteral("GraphicsSettingsRainbowRangeFirstFrame"));
        QVERIFY(firstFrame != nullptr);
        QVERIFY(!firstFrame->isHidden());
        QVERIFY(panel.findChild<QComboBox*>(
                     QStringLiteral("GraphicsSettingsRainbowRangeField")) != nullptr);
        QVERIFY(panel.findChild<QComboBox*>(
                     QStringLiteral("GraphicsSettingsRainbowRangeField"))
                    ->findText(QStringLiteral("Range (mm)")) < 0);
        QVERIFY(panel.findChild<QComboBox*>(
                     QStringLiteral("GraphicsSettingsRainbowRangeField"))
                    ->findText(QStringLiteral("Scalar field (native)")) < 0);
        QVERIFY(panel.findChild<QToolButton*>(
                     QStringLiteral("GraphicsSettingsRainbowRangeAdvancedToggle")) == nullptr);
        QVERIFY(panel.findChild<QCheckBox*>(QStringLiteral("GraphicsSettingsSurfaceBackfaceCulling")) != nullptr);
        QVERIFY(panel.findChild<QCheckBox*>(QStringLiteral("GraphicsSettingsPointCloudSpheres")) != nullptr);
        QVERIFY(panel.findChild<QCheckBox*>(QStringLiteral("GraphicsSettingsPointCloudLighting")) != nullptr);
        auto* lengthUnit = panel.findChild<QComboBox*>(QStringLiteral("GraphicsSettingsLengthDisplayUnit"));
        QVERIFY(lengthUnit != nullptr);
        QCOMPARE(lengthUnit->parentWidget(), measurementSection);
        QVERIFY(lengthUnit->findText(QStringLiteral("Millimeter (mm)")) >= 0);
        QVERIFY(lengthUnit->findText(QStringLiteral("Micrometer (µm)")) >= 0);
        QVERIFY(lengthUnit->findText(QStringLiteral("Nanometer (nm)")) >= 0);
        QVERIFY(panel.minimumWidth() >= 380);
        QCOMPARE(panel.sizeHint(), QSize(480, 660));

        const auto formLayoutNames = {
            QStringLiteral("GraphicsSettingsMeasurementUnitFormLayout"),
            QStringLiteral("GraphicsSettingsColorMappingFormLayout"),
            QStringLiteral("GraphicsSettingsRainbowRangeFormLayout"),
            QStringLiteral("GraphicsSettingsSurfaceRenderingFormLayout"),
            QStringLiteral("GraphicsSettingsPointCloudRenderingFormLayout")
        };
        for (const QString& name : formLayoutNames)
        {
            const auto* form = panel.findChild<QFormLayout*>(name);
            QVERIFY2(form != nullptr, qPrintable(name));
            QCOMPARE(form->fieldGrowthPolicy(), QFormLayout::AllNonFixedFieldsGrow);
        }

        const auto formComboNames = {
            QStringLiteral("GraphicsSettingsLengthDisplayUnit"),
            QStringLiteral("GraphicsSettingsColorMappingColorBy"),
            QStringLiteral("GraphicsSettingsColorMappingRainbowField"),
            QStringLiteral("GraphicsSettingsRainbowRangeMode"),
            QStringLiteral("GraphicsSettingsRainbowRangeField")
        };
        for (const QString& name : formComboNames)
        {
            const auto* combo = panel.findChild<QComboBox*>(name);
            QVERIFY2(combo != nullptr, qPrintable(name));
            QCOMPARE(combo->sizePolicy().horizontalPolicy(), QSizePolicy::Expanding);
        }

        const auto scalarSpinBoxes = panel.findChildren<QDoubleSpinBox*>();
        QVERIFY(!scalarSpinBoxes.isEmpty());
        for (const auto* spinBox : scalarSpinBoxes)
        {
            QCOMPARE(spinBox->decimals(), 3);
        }

    }

    void generalPageIsTheEntryTab()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        auto* tabs = panel.findChild<QTabWidget*>(QStringLiteral("GraphicsSettingsPanelTabs"));
        QVERIFY(tabs != nullptr);
        QCOMPARE(tabs->currentIndex(), 0);
        QCOMPARE(tabs->tabText(0), QStringLiteral("General"));

        tabs->setCurrentIndex(2);
        panel.showGeneralPage();
        QCOMPARE(tabs->currentIndex(), 0);
    }

    void manualRainbowRangeRowsDoNotInflatePanelWidth()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        const int beforeWidth = panel.sizeHint().width();

        auto* rangeMode = panel.findChild<QComboBox*>(
            QStringLiteral("GraphicsSettingsRainbowRangeMode"));
        QVERIFY(rangeMode != nullptr);
        const int fixedIndex = rangeMode->findData(
            static_cast<int>(GraphicsDisplayOptions::RainbowRangeMode::Manual));
        QVERIFY(fixedIndex >= 0);
        rangeMode->setCurrentIndex(fixedIndex);
        QCoreApplication::processEvents();

        QVERIFY(!panel.findChild<QDoubleSpinBox*>(
                      QStringLiteral("GraphicsSettingsRainbowRangeMinimum"))->isHidden());
        QVERIFY(!panel.findChild<QDoubleSpinBox*>(
                      QStringLiteral("GraphicsSettingsRainbowRangeMaximum"))->isHidden());
        QCOMPARE(panel.sizeHint().width(), beforeWidth);
    }

    void changesApplyImmediately()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        int applyCount = 0;
        SurfaceRenderOptions latestSurface;
        PointCloudRenderOptions latestPointCloud;
        connect(&panel,
                &GraphicsSettingsPanel::settingsApplied,
                &panel,
                [&applyCount, &latestSurface, &latestPointCloud](const GraphicsDisplayOptions&,
                              const RangeImageDisplayOptions&,
                              const SurfaceRenderOptions& surface,
                              const PointCloudRenderOptions& pointCloud)
                {
                    ++applyCount;
                    latestSurface = surface;
                    latestPointCloud = pointCloud;
                });

        auto* colorBy = panel.findChild<QComboBox*>(
            QStringLiteral("GraphicsSettingsColorMappingColorBy"));
        QVERIFY(colorBy != nullptr);
        const int rainbowIndex = colorBy->findText(QStringLiteral("Rainbow"));
        QVERIFY(rainbowIndex >= 0);
        colorBy->setCurrentIndex(rainbowIndex);
        auto* rainbowField = panel.findChild<QComboBox*>(
            QStringLiteral("GraphicsSettingsColorMappingRainbowField"));
        QVERIFY(rainbowField != nullptr);
        QVERIFY(!rainbowField->isHidden());

        auto* opacity = panel.findChild<QDoubleSpinBox*>(
            QStringLiteral("GraphicsSettingsSurfaceOpacity"));
        QVERIFY(opacity != nullptr);
        opacity->setValue(0.5);

        auto* backfaceCulling = panel.findChild<QCheckBox*>(
            QStringLiteral("GraphicsSettingsSurfaceBackfaceCulling"));
        auto* spheres = panel.findChild<QCheckBox*>(
            QStringLiteral("GraphicsSettingsPointCloudSpheres"));
        auto* lighting = panel.findChild<QCheckBox*>(
            QStringLiteral("GraphicsSettingsPointCloudLighting"));
        QVERIFY(backfaceCulling != nullptr);
        QVERIFY(spheres != nullptr);
        QVERIFY(lighting != nullptr);
        backfaceCulling->setChecked(true);
        spheres->setChecked(true);
        lighting->setChecked(true);

        QVERIFY(applyCount >= 2);
        QVERIFY(latestSurface.backfaceCulling);
        QVERIFY(latestPointCloud.renderPointsAsSpheres);
        QVERIFY(latestPointCloud.lighting);
    }

    void sharedRainbowFieldAppliesToAllDisplayOptions()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        GraphicsDisplayOptions latestDisplay;
        RangeImageDisplayOptions latestRange;
        SurfaceRenderOptions latestSurface;
        PointCloudRenderOptions latestPointCloud;
        connect(&panel,
                &GraphicsSettingsPanel::settingsApplied,
                &panel,
                [&latestDisplay, &latestRange, &latestSurface, &latestPointCloud](
                    const GraphicsDisplayOptions& display,
                    const RangeImageDisplayOptions& range,
                    const SurfaceRenderOptions& surface,
                    const PointCloudRenderOptions& pointCloud)
                {
                    latestDisplay = display;
                    latestRange = range;
                    latestSurface = surface;
                    latestPointCloud = pointCloud;
                });

        auto* colorBy = panel.findChild<QComboBox*>(
            QStringLiteral("GraphicsSettingsColorMappingColorBy"));
        QVERIFY(colorBy != nullptr);
        colorBy->setCurrentIndex(colorBy->findText(QStringLiteral("Rainbow")));

        auto* rainbowField = panel.findChild<QComboBox*>(
            QStringLiteral("GraphicsSettingsColorMappingRainbowField"));
        QVERIFY(rainbowField != nullptr);
        const int intensityIndex = rainbowField->findData(
            static_cast<int>(ScalarFieldSource::Intensity));
        QVERIFY(intensityIndex >= 0);
        rainbowField->setCurrentIndex(intensityIndex);
        QCOMPARE(latestDisplay.colorOptions.scalarSource, ScalarFieldSource::Intensity);
        QCOMPARE(latestRange.scalarSource, ScalarFieldSource::Intensity);
        QCOMPARE(latestSurface.scalarSource, ScalarFieldSource::Intensity);
        QCOMPARE(latestPointCloud.scalarSource, ScalarFieldSource::Intensity);

        const int confidenceIndex = rainbowField->findData(
            static_cast<int>(ScalarFieldSource::Confidence));
        QVERIFY(confidenceIndex >= 0);
        rainbowField->setCurrentIndex(confidenceIndex);
        QCOMPARE(latestDisplay.colorOptions.scalarSource, ScalarFieldSource::Confidence);
        QCOMPARE(latestRange.scalarSource, ScalarFieldSource::Confidence);
        QCOMPARE(latestSurface.scalarSource, ScalarFieldSource::Confidence);
        QCOMPARE(latestPointCloud.scalarSource, ScalarFieldSource::Confidence);
    }

    void rainbowRangeIsPerField()
    {
        GraphicsSettingsPanel panel({}, {}, {}, {});
        GraphicsDisplayOptions latest;
        connect(&panel,
                &GraphicsSettingsPanel::settingsApplied,
                &panel,
                [&latest](const GraphicsDisplayOptions& displayOptions,
                          const RangeImageDisplayOptions&,
                          const SurfaceRenderOptions&,
                          const PointCloudRenderOptions&)
                {
                    latest = displayOptions;
                });

        auto* rangeMode = panel.findChild<QComboBox*>(
            QStringLiteral("GraphicsSettingsRainbowRangeMode"));
        QVERIFY(rangeMode != nullptr);
        rangeMode->setCurrentIndex(rangeMode->findData(
            static_cast<int>(GraphicsDisplayOptions::RainbowRangeMode::Manual)));
        auto* rangeField = panel.findChild<QComboBox*>(
            QStringLiteral("GraphicsSettingsRainbowRangeField"));
        QVERIFY(rangeField != nullptr);
        rangeField->setCurrentIndex(rangeField->findData(
            static_cast<int>(RainbowRangeKey::Intensity)));
        panel.findChild<QDoubleSpinBox*>(QStringLiteral("GraphicsSettingsRainbowRangeMinimum"))
            ->setValue(-5.0);
        panel.findChild<QDoubleSpinBox*>(QStringLiteral("GraphicsSettingsRainbowRangeMaximum"))
            ->setValue(25.0);

        QCOMPARE(latest.rainbowRangeMode, GraphicsDisplayOptions::RainbowRangeMode::Manual);
        QCOMPARE(latest.rainbowManualRanges.at(RainbowRangeKey::Intensity).minimum, -5.0);
        QCOMPARE(latest.rainbowManualRanges.at(RainbowRangeKey::Intensity).maximum, 25.0);
    }

    void settingsDialogOpensModelessAndViewerContinues()
    {
        GraphicsViewer viewer(GraphicsFrameContext::local());
        GraphicsDisplayOptions options;
        options.limitToMonitorRefresh = false;
        viewer.setDisplayOptions(options);
        viewer.resize(800, 600);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer));

        triggerSettings(viewer);
        QDialog* dialog = viewer.settingsDialog();
        QVERIFY(dialog != nullptr);
        QTRY_VERIFY(dialog->isVisible());
        QVERIFY(QTest::qWaitForWindowExposed(dialog));
        QVERIFY(!dialog->isModal());
        QCOMPARE(dialog->windowModality(), Qt::NonModal);
        QCOMPARE(dialog->parentWidget(), static_cast<QWidget*>(&viewer));
        QCOMPARE(dialog->objectName(), QStringLiteral("GraphicsSettingsDialog"));
        auto* panel = panelInDialog(dialog);
        QVERIFY(panel != nullptr);
        auto* table = dialog->findChild<QTableWidget*>("GraphicsSettingsPresentationStatsTable");
        QVERIFY(table != nullptr);
        QVERIFY(table->item(0, 1) != nullptr && table->item(2, 1) != nullptr);

        QVERIFY(viewer.setFrame(makeSingleImageFrame("image", 17)).admitted());
        QTRY_COMPARE(table->item(0, 1)->text(), QStringLiteral("1"));
        QTRY_COMPARE(table->item(2, 1)->text(), QStringLiteral("1"));

        viewer.setDisplayMode(GraphicsDisplayMode::Image2D);
        QCOMPARE(viewer.displayMode(), GraphicsDisplayMode::Image2D);
        QAction* action = settingsActionOf(viewer);
        QVERIFY(action != nullptr && action->isEnabled());
        QVERIFY(dialog->isVisible());
    }

    void singleDialogPerViewerReraisesAndNamesViewer()
    {
        GraphicsViewer left(GraphicsFrameContext::local());
        left.setWindowTitle(QStringLiteral("Camera Left"));
        left.resize(640, 480);
        left.show();
        QVERIFY(QTest::qWaitForWindowExposed(&left));
        triggerSettings(left);
        QDialog* first = left.settingsDialog();
        QVERIFY(first != nullptr);
        QTRY_VERIFY(first->isVisible());
        QVERIFY(first->windowTitle().contains(QStringLiteral("Camera Left")));
        int dialogCount = 0;
        for (QWidget* top : QApplication::topLevelWidgets())
        {
            if (top->objectName() == QStringLiteral("GraphicsSettingsDialog"))
            {
                ++dialogCount;
            }
        }
        QCOMPARE(dialogCount, 1);
        auto* panel = panelInDialog(first);
        QVERIFY(panel != nullptr);
        auto* tabs = panel->findChild<QTabWidget*>(QStringLiteral("GraphicsSettingsPanelTabs"));
        QVERIFY(tabs != nullptr);
        tabs->setCurrentIndex(1);
        QCOMPARE(tabs->currentIndex(), 1);

        left.raise();
        left.activateWindow();
        if (QGuiApplication::platformName() != QLatin1String("offscreen"))
        {
            QVERIFY(QTest::qWaitForWindowActive(&left));
        }

        triggerSettings(left);
        QCOMPARE(left.settingsDialog(), first);
        QCOMPARE(tabs->currentIndex(), 1);
        if (QGuiApplication::platformName() != QLatin1String("offscreen"))
        {
            QVERIFY(QTest::qWaitForWindowActive(first));
        }
        dialogCount = 0;
        for (QWidget* top : QApplication::topLevelWidgets())
        {
            if (top->objectName() == QStringLiteral("GraphicsSettingsDialog"))
            {
                ++dialogCount;
            }
        }
        QCOMPARE(dialogCount, 1);

        first->close();
        QTRY_VERIFY(!first->isVisible());
        triggerSettings(left);
        QCOMPARE(left.settingsDialog(), first);
        QTRY_VERIFY(first->isVisible());
        QCOMPARE(tabs->currentIndex(), 0);

        GraphicsViewer right(GraphicsFrameContext::local());
        right.setWindowTitle(QStringLiteral("Camera Right"));
        right.resize(640, 480);
        right.show();
        QVERIFY(QTest::qWaitForWindowExposed(&right));
        triggerSettings(right);
        QDialog* second = right.settingsDialog();
        QVERIFY(second != nullptr && second != first);
        QTRY_VERIFY(second->isVisible());
        QVERIFY(second->windowTitle().contains(QStringLiteral("Camera Right")));
        QVERIFY(first->windowTitle().contains(QStringLiteral("Camera Left")));

        left.setWindowTitle(QStringLiteral("Camera A"));
        QTRY_VERIFY(first->windowTitle().contains(QStringLiteral("Camera A")));
        QVERIFY(second->windowTitle().contains(QStringLiteral("Camera Right")));
    }

    void detachedViewerHasOwnSettingsDialogWithItsTitle()
    {
        GraphicsViewer origin(GraphicsFrameContext::local());
        origin.setWindowTitle(QStringLiteral("Origin Camera"));
        GraphicsDisplayOptions options;
        options.limitToMonitorRefresh = false;
        origin.setDisplayOptions(options);
        origin.resize(800, 600);
        origin.show();
        QVERIFY(QTest::qWaitForWindowExposed(&origin));
        QVERIFY(origin.setFrame(makeRangeImageFrame()).admitted());
        const auto visibleDetachButtons = [&origin]() {
            QList<QToolButton*> buttons;
            for (QToolButton* button : origin.findChildren<QToolButton*>(QStringLiteral("GraphicsSourceTabDetachButton")))
            {
                if (button->isVisible())
                {
                    buttons.push_back(button);
                }
            }
            return buttons;
        };

        std::unique_ptr<GraphicsViewer> detachedView;
        QString placementTitle;
        int placements = 0;
        origin.setDetachedViewPlacement(
            [&detachedView, &placementTitle, &placements](GraphicsViewer* view, const QString& title) {
                ++placements;
                placementTitle = title;
                detachedView.reset(view);
                return true;
            });
        QTRY_COMPARE(visibleDetachButtons().size(), 2);
        QToolButton* detachButton = visibleDetachButtons().front();
        QVERIFY(detachButton != nullptr);
        QTest::mouseClick(detachButton, Qt::LeftButton, Qt::NoModifier, detachButton->rect().center());
        QTRY_VERIFY(detachedView != nullptr);
        QCOMPARE(placements, 1);
        QVERIFY(!placementTitle.isEmpty());
        detachedView->resize(640, 480);
        detachedView->show();
        QVERIFY(QTest::qWaitForWindowExposed(detachedView.get()));

        origin.openSettingsDialog();
        detachedView->openSettingsDialog();
        QDialog* originDialog = origin.settingsDialog();
        QDialog* detachedDialog = detachedView->settingsDialog();
        QVERIFY(originDialog != nullptr && detachedDialog != nullptr);
        QVERIFY(originDialog != detachedDialog);
        QTRY_VERIFY(originDialog->isVisible());
        QTRY_VERIFY(detachedDialog->isVisible());
        QVERIFY(originDialog->windowTitle().contains(QStringLiteral("Origin Camera")));
        QVERIFY2(detachedDialog->windowTitle().contains(placementTitle), qPrintable(detachedDialog->windowTitle()));

        QPointer<QDialog> detachedGuard(detachedDialog);
        QPointer<QDialog> originGuard(originDialog);
        detachedView.reset();
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
        QVERIFY(detachedGuard.isNull());
        QVERIFY(originGuard != nullptr && originGuard->isVisible());
    }

    void dialogDoesNotFollowViewerOrResizeViewerArea()
    {
        GraphicsViewer viewer(GraphicsFrameContext::local());
        viewer.resize(800, 600);
        viewer.show();
        QVERIFY(QTest::qWaitForWindowExposed(&viewer));
        QVERIFY(viewer.findChild<QSplitter*>(QStringLiteral("GraphicsEngineContentSplitter")) == nullptr);
        auto* backendHost = viewer.findChild<QWidget*>(QStringLiteral("GraphicsEngineBackendHost"));
        QVERIFY(backendHost != nullptr);
        const QSize viewerSize = viewer.size();
        const QSize backendSize = backendHost->size();

        viewer.openSettingsDialog();
        QDialog* dialog = viewer.settingsDialog();
        QVERIFY(dialog != nullptr);
        QVERIFY(QTest::qWaitForWindowExposed(dialog));
        QCoreApplication::processEvents();
        QCOMPARE(viewer.size(), viewerSize);
        QCOMPARE(backendHost->size(), backendSize);

        const QPoint dialogPos = dialog->pos();
        const QPoint targetViewerPos = viewer.pos() + QPoint(120, 80);
        viewer.move(targetViewerPos);
        QTRY_COMPARE(viewer.pos(), targetViewerPos);
        QCoreApplication::processEvents();
        QCOMPARE(dialog->pos(), dialogPos);

        dialog->close();
        QTRY_VERIFY(!dialog->isVisible());
        QCoreApplication::processEvents();
        QCOMPARE(viewer.size(), viewerSize);
        QCOMPARE(backendHost->size(), backendSize);
    }

    void dialogClosesAndDiesWithViewer()
    {
        auto viewer = std::make_unique<GraphicsViewer>(GraphicsFrameContext::local());
        viewer->resize(640, 480);
        viewer->show();
        QVERIFY(QTest::qWaitForWindowExposed(viewer.get()));
        viewer->openSettingsDialog();
        QDialog* dialog = viewer->settingsDialog();
        QVERIFY(dialog != nullptr);
        QPointer<QDialog> guard(dialog);
        QTRY_VERIFY(guard != nullptr && guard->isVisible());
        viewer.reset();
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(guard.isNull());
    }

    void closingLastMainWindowAllowsQuitWhileSettingsDialogIsOpen()
    {
        const bool previousQuit = qApp->quitOnLastWindowClosed();
        qApp->setQuitOnLastWindowClosed(true);
        const auto restoreQuit = qScopeGuard([previousQuit] {
            qApp->setQuitOnLastWindowClosed(previousQuit);
        });

        QMainWindow mainWindow;
        auto* viewer = new GraphicsViewer(GraphicsFrameContext::local(), &mainWindow);
        mainWindow.setCentralWidget(viewer);
        mainWindow.setWindowTitle(QStringLiteral("Main Viewer Window"));
        mainWindow.resize(640, 480);
        mainWindow.show();
        QVERIFY(QTest::qWaitForWindowExposed(&mainWindow));

        viewer->openSettingsDialog();
        QDialog* dialog = viewer->settingsDialog();
        QVERIFY(dialog != nullptr);
        QTRY_VERIFY(dialog->isVisible());
        QVERIFY(QTest::qWaitForWindowExposed(dialog));

        QSignalSpy lastWindowClosed(qApp, &QGuiApplication::lastWindowClosed);
        bool timedOut = false;
        QTimer failSafe;
        failSafe.setSingleShot(true);
        connect(&failSafe, &QTimer::timeout, qApp, [&timedOut] {
            timedOut = true;
            qApp->quit();
        });
        failSafe.start(3000);
        QTimer::singleShot(0, &mainWindow, &QWidget::close);
        QApplication::exec();
        failSafe.stop();
        QVERIFY2(!timedOut, "Closing the last main window while settings dialog is open did not allow app quit.");
        QCOMPARE(lastWindowClosed.count(), 1);
        QCOMPARE(dialog->parentWidget(), static_cast<QWidget*>(viewer));
        QVERIFY(!dialog->testAttribute(Qt::WA_QuitOnClose));
    }

    void viewerReparentAndPaletteDoNotBreakOrLeakIntoDialog()
    {
        const QPalette previousAppPalette = QApplication::palette();
        const auto restoreAppPalette = qScopeGuard([previousAppPalette] {
            QApplication::setPalette(previousAppPalette);
        });
        QPalette appPalette = previousAppPalette;
        const QColor appWindowColor(0x28, 0x2c, 0x34);
        const QColor appTextColor(0xe5, 0xe9, 0xf0);
        appPalette.setColor(QPalette::Window, appWindowColor);
        appPalette.setColor(QPalette::WindowText, appTextColor);
        QApplication::setPalette(appPalette);

        QMainWindow hostA;
        hostA.setWindowTitle(QStringLiteral("Host A"));
        hostA.resize(640, 480);
        auto* viewer = new GraphicsViewer(GraphicsFrameContext::local(), &hostA);
        hostA.setCentralWidget(viewer);
        // GraphicsViewer applies a forced light-surface palette (white/black) to itself.
        QCOMPARE(viewer->palette().color(QPalette::Window), QColor(Qt::white));
        hostA.show();
        QVERIFY(QTest::qWaitForWindowExposed(&hostA));

        viewer->openSettingsDialog();
        QDialog* dialog = viewer->settingsDialog();
        QVERIFY(dialog != nullptr);
        QVERIFY(QTest::qWaitForWindowExposed(dialog));
        QVERIFY(dialog->windowTitle().contains(QStringLiteral("Host A")));
        // The dialog must use the application palette rather than the viewer's forced white/black palette.
        QCOMPARE(dialog->palette().color(QPalette::Window), appWindowColor);
        QCOMPARE(dialog->palette().color(QPalette::WindowText), appTextColor);

        // Detach the viewer into a second host and re-attach while its dialog stays open.
        QMainWindow hostB;
        hostB.setWindowTitle(QStringLiteral("Host B"));
        hostB.resize(640, 480);
        hostA.takeCentralWidget();
        hostB.setCentralWidget(viewer);
        hostB.show();
        QVERIFY(QTest::qWaitForWindowExposed(&hostB));
        QVERIFY(dialog->isVisible());
        QCOMPARE(viewer->settingsDialog(), dialog);
        // The open dialog follows the new host at once, without being opened again.
        QVERIFY(dialog->windowTitle().contains(QStringLiteral("Host B")));

        hostB.takeCentralWidget();
        hostA.setCentralWidget(viewer);
        QVERIFY(dialog->isVisible());
        QCOMPARE(viewer->settingsDialog(), dialog);
        QVERIFY(dialog->windowTitle().contains(QStringLiteral("Host A")));
    }

    void openDialogFollowsRenamedAndReplacedAncestors()
    {
        QWidget hostA;
        hostA.setWindowTitle(QStringLiteral("Host A"));
        QWidget hostB;
        hostB.setWindowTitle(QStringLiteral("Host B"));
        auto* pane = new QWidget(&hostA);
        auto* viewer = new GraphicsViewer(GraphicsFrameContext::local(), pane);
        viewer->openSettingsDialog();
        QDialog* dialog = viewer->settingsDialog();
        QVERIFY(dialog != nullptr);
        QVERIFY(dialog->windowTitle().contains(QStringLiteral("Host A")));

        hostA.setWindowTitle(QStringLiteral("Renamed A"));
        QVERIFY(dialog->windowTitle().contains(QStringLiteral("Renamed A")));

        // The pane moves, not the viewer.
        pane->setParent(&hostB);
        QVERIFY(dialog->windowTitle().contains(QStringLiteral("Host B")));
        hostA.setWindowTitle(QStringLiteral("No longer a host"));
        QVERIFY(dialog->windowTitle().contains(QStringLiteral("Host B")));
        hostB.setWindowTitle(QStringLiteral("Renamed B"));
        QVERIFY(dialog->windowTitle().contains(QStringLiteral("Renamed B")));
    }

    void hostShellBelongsToTheViewerAndSurvivesClosing()
    {
        auto previous = GraphicsEngineSettingsDialog::setShellFactory(
            [](QWidget*, const QString&) {
                // A host shell that ignores its parent and deletes itself on close.
                auto* dialog = new QDialog;
                dialog->setAttribute(Qt::WA_DeleteOnClose);
                return GraphicsEngineSettingsDialog::Shell{dialog, nullptr, new QVBoxLayout(dialog)};
            });
        auto restore = qScopeGuard([previous]() mutable {
            GraphicsEngineSettingsDialog::setShellFactory(previous);
        });
        QPointer<QDialog> dialog;
        {
            GraphicsViewer viewer(GraphicsFrameContext::local());
            viewer.openSettingsDialog();
            dialog = viewer.settingsDialog();
            QVERIFY(dialog != nullptr);
            QCOMPARE(dialog->parentWidget(), static_cast<QWidget*>(&viewer));
            QVERIFY(dialog->isWindow());

            dialog->close();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QVERIFY(dialog != nullptr);
            QVERIFY(!dialog->isVisible());
            viewer.openSettingsDialog();
            QCOMPARE(viewer.settingsDialog(), dialog.data());
            QVERIFY(dialog->isVisible());
        }
        QVERIFY(dialog == nullptr);
    }

    void escapeAndCloseButtonCloseAndKeyboardFocusOrderIsSensible()
    {
        {
            bool factoryCalled = false;
            QString factoryTitle;
            auto previous = GraphicsEngineSettingsDialog::setShellFactory(
                [&factoryCalled, &factoryTitle](QWidget* parent, const QString& title) {
                    factoryCalled = true;
                    factoryTitle = title;
                    auto* dialog = new QDialog(parent);
                    auto* layout = new QVBoxLayout(dialog);
                    layout->setObjectName(QStringLiteral("CustomShellLayout"));
                    return GraphicsEngineSettingsDialog::Shell{dialog, nullptr, layout};
                });
            auto restore = qScopeGuard([previous]() mutable {
                GraphicsEngineSettingsDialog::setShellFactory(previous);
            });
            GraphicsViewer viewer(GraphicsFrameContext::local());
            viewer.setWindowTitle(QStringLiteral("Factory Camera"));
            viewer.resize(800, 600);
            viewer.show();
            QVERIFY(QTest::qWaitForWindowExposed(&viewer));
            viewer.openSettingsDialog();
            QDialog* dialog = viewer.settingsDialog();
            QVERIFY(dialog != nullptr);
            QVERIFY(factoryCalled);
            QVERIFY(factoryTitle.contains(QStringLiteral("Factory Camera")));
            QVERIFY(QTest::qWaitForWindowExposed(dialog));
            QCOMPARE(dialog->objectName(), QStringLiteral("GraphicsSettingsDialog"));
            QVERIFY(dialog->layout() != nullptr);
            QCOMPARE(dialog->layout()->objectName(), QStringLiteral("CustomShellLayout"));
            auto* panel = panelInDialog(dialog);
            QVERIFY(panel != nullptr);
            QCOMPARE(panel->parentWidget(), dialog);

            auto* tabs = panel->findChild<QTabWidget*>(QStringLiteral("GraphicsSettingsPanelTabs"));
            QVERIFY(tabs != nullptr);
            QCOMPARE(tabs->accessibleName(), QStringLiteral("Settings categories"));
            for (QScrollArea* scroll : panel->findChildren<QScrollArea*>())
            {
                QCOMPARE(scroll->focusPolicy(), Qt::NoFocus);
            }
            auto* apply = panel->findChild<QPushButton*>("GraphicsSettingsApplyFrameResources");
            auto* reset = panel->findChild<QPushButton*>("GraphicsSettingsResetPresentationStats");
            QVERIFY(apply != nullptr && reset != nullptr);
            QVERIFY(!apply->autoDefault() && !apply->isDefault());
            QVERIFY(!reset->autoDefault() && !reset->isDefault());
            auto* requested = panel->findChild<QLineEdit*>("GraphicsSettingsRequestedFrameCapacity");
            QVERIFY(requested != nullptr);
            bool buddyFound = false;
            for (QLabel* label : panel->findChildren<QLabel*>())
            {
                if (label->buddy() == requested)
                {
                    buddyFound = true;
                    QCOMPARE(label->text(), QStringLiteral("Frame capacity"));
                }
            }
            QVERIFY(buddyFound);

            viewer.setFrameResourceBinding(true, 7U, 3U);
            QSignalSpy frameSpy(&viewer, &GraphicsViewer::frameResourceRequestApplied);
            QSignalSpy resetSpy(panel, &GraphicsSettingsPanel::presentationStatsResetRequested);
            requested->setFocus();
            QTRY_VERIFY(requested->hasFocus());
            requested->setText(QStringLiteral("24"));
            QTest::keyClick(requested, Qt::Key_Return);
            QTest::keyClick(requested, Qt::Key_Enter);
            QCoreApplication::processEvents();
            QVERIFY(dialog->isVisible());
            QCOMPARE(frameSpy.count(), 0);
            QCOMPARE(resetSpy.count(), 0);

            auto* spin = panel->findChild<QSpinBox*>("GraphicsSettingsMaxPendingMiB");
            QVERIFY(spin != nullptr);
            spin->setFocus();
            QTRY_VERIFY(spin->hasFocus());
            QTest::keyClick(spin, Qt::Key_Return);
            QTest::keyClick(spin, Qt::Key_Enter);
            QCoreApplication::processEvents();
            QVERIFY(dialog->isVisible());
            QCOMPARE(frameSpy.count(), 0);
            QCOMPARE(resetSpy.count(), 0);

            requested->setFocus();
            QTRY_VERIFY(requested->hasFocus());
            QTest::keyClick(requested, Qt::Key_Tab);
            QCoreApplication::processEvents();
            QWidget* focused = dialog->focusWidget();
            QVERIFY(focused != nullptr && focused != requested);
            QVERIFY(panel->isAncestorOf(focused) || focused == panel);
            for (QScrollArea* scroll : panel->findChildren<QScrollArea*>())
            {
                QVERIFY(focused != scroll);
            }

            QTest::keyClick(dialog, Qt::Key_Escape);
            QTRY_VERIFY(!dialog->isVisible());
        }

        {
            GraphicsViewer viewer(GraphicsFrameContext::local());
            viewer.resize(640, 480);
            viewer.show();
            QVERIFY(QTest::qWaitForWindowExposed(&viewer));
            viewer.openSettingsDialog();
            QDialog* dialog = viewer.settingsDialog();
            QVERIFY(dialog != nullptr);
            QVERIFY(QTest::qWaitForWindowExposed(dialog));
            QCOMPARE(dialog->objectName(), QStringLiteral("GraphicsSettingsDialog"));
            QVERIFY(dialog->layout() != nullptr);
            QCOMPARE(dialog->layout()->objectName(), QStringLiteral("GraphicsSettingsDialogLayout"));
            QCOMPARE(dialog->layout()->property("layoutRole").toString(), QStringLiteral("flush"));
            QCOMPARE(dialog->layout()->contentsMargins(), QMargins(0, 0, 0, 0));
            QCOMPARE(dialog->layout()->spacing(), 0);
            QTest::keyClick(dialog, Qt::Key_Escape);
            QTRY_VERIFY(!dialog->isVisible());
            viewer.openSettingsDialog();
            QCOMPARE(viewer.settingsDialog(), dialog);
            QTRY_VERIFY(dialog->isVisible());
            dialog->close();
            QTRY_VERIFY(!dialog->isVisible());
        }
    }

};

QTEST_MAIN(GraphicsSettingsPanelTests)

#include "GraphicsSettingsPanelTests.moc"
