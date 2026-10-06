#include "engine/analysis/AnalysisTypes.h"
#include "engine/analysis/RoiRepository.h"

#include <QHash>
#include <QTest>

class AnalysisIdentityTests final : public QObject
{
    Q_OBJECT

private slots:
    void geometryCopiesRevisionsAndFreshLifetimes()
    {
        RoiRepository repository;
        auto line = repository.create(AnalysisRegionShape::Line);
        line->start = QPoint(1, 2); line->end = QPoint(3, 4);
        const auto first = repository.read(line->id); QVERIFY(first.has_value());
        QCOMPARE(first->region.line, QLine(QPoint(1, 2), QPoint(3, 4)));
        QCOMPARE(repository.read(line->id)->revision, first->revision);
        line->end = QPoint(7, 8);
        const auto edited = repository.read(line->id); QVERIFY(edited->revision > first->revision);
        QCOMPARE(first->region.line.p2(), QPoint(3, 4));
        line->name = "inspection";
        QVERIFY(repository.read(line->id)->revision > edited->revision);
        auto rectangle = repository.create(AnalysisRegionShape::Rectangle);
        rectangle->center = QPointF(4.5, 8.5); rectangle->width = 4; rectangle->height = 6; rectangle->angle = 30;
        QCOMPARE(repository.records().size(), 2);
        QCOMPARE(repository.read(rectangle->id)->region.center, QPointF(4.5, 8.5));
        QVERIFY(repository.remove(line->id)); QVERIFY(!repository.read(line->id));
        line->end = QPoint(0, 0); QVERIFY(!repository.read(line->id));
        repository.clear(); QVERIFY(repository.records().isEmpty());
        auto next = repository.create(AnalysisRegionShape::Line); QVERIFY(next->id > rectangle->id);
        RoiRepository other; auto reusedNumber = other.create(AnalysisRegionShape::Line);
        QCOMPARE(reusedNumber->id, quint64(1));
        QVERIFY(other.read(reusedNumber->id)->id != first->id);
    }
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
