#include "engine/analysis/AnalysisTypes.h"

#include <QHash>
#include <QTest>

class AnalysisIdentityTests final : public QObject
{
    Q_OBJECT

private slots:
    void equalRegionIdsRemainSourceQualified()
    {
        const AnalysisRegionKey first{QStringLiteral("camera-left"), 7};
        const AnalysisRegionKey second{QStringLiteral("camera-right"), 7};

        QVERIFY(first != second);
        QHash<AnalysisRegionKey, int> values;
        values.insert(first, 1);
        values.insert(second, 2);
        QCOMPARE(values.size(), 2);
        QCOMPARE(values.value(first), 1);
        QCOMPARE(values.value(second), 2);
    }
};

QTEST_APPLESS_MAIN(AnalysisIdentityTests)

#include "AnalysisIdentityTests.moc"
