#include "AppSettings.h"
#include "DesktopTestRunner.h"
#include "ReplayGraphics.h"

#include <QGuiApplication>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {

class ReplayGraphicsTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void persistentIndependentPreferences()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("desktop.ini"));
        {
            mr::AppSettings settings(path, nullptr);
            QSignalSpy general(&settings, &mr::AppSettings::generalChanged);
            QSignalSpy overlay(&settings, &mr::AppSettings::overlayCaptureChanged);
            QVERIFY(settings.preferIntegratedGraphics());
            QVERIFY(!settings.excludeStatisticsFromCapture());
            settings.setPreferIntegratedGraphics(false);
            settings.setPreferIntegratedGraphics(false);
            QCOMPARE(general.size(), 1);
            QCOMPARE(overlay.size(), 0);
            settings.setExcludeStatisticsFromCapture(true);
            settings.setExcludeStatisticsFromCapture(true);
            QCOMPARE(general.size(), 1);
            QCOMPARE(overlay.size(), 1);
        }
        mr::AppSettings reopened(path, nullptr);
        QVERIFY(!reopened.preferIntegratedGraphics());
        QVERIFY(reopened.excludeStatisticsFromCapture());
    }

    void noProbeWithoutDiscreteNvidia()
    {
        int probes = 0;
        const auto probe = [&](int) { ++probes; return true; };
        const mr::ReplayAdapter intel{.index = 0, .vendor = 0x8086, .hardware = true, .dedicatedMemory = true};
        QCOMPARE(mr::replayAdapterIndex({intel}, probe), -1);
        QCOMPARE(mr::replayAdapterIndex({intel, {1, 0x10de, false, true}}, probe), -1);
        QCOMPARE(mr::replayAdapterIndex({intel, {1, 0x10de, true, false}}, probe), -1);
        QCOMPARE(probes, 0);
    }

    void selectionUsesOriginalOrdinalAndVerifiesSupport()
    {
        const QList<mr::ReplayAdapter> adapters{
            {.index = 0, .vendor = 0x10de, .hardware = true, .dedicatedMemory = true},
            {.index = 1, .vendor = 0x8086, .hardware = false, .dedicatedMemory = true},
            {.index = 2, .vendor = 0x1002, .hardware = true, .dedicatedMemory = true},
            {.index = 3, .vendor = 0x8086, .hardware = true, .dedicatedMemory = true}
        };
        QList<int> probes;
        QCOMPARE(mr::replayAdapterIndex(adapters, [&](int index) {
            probes.append(index);
            return index == 3;
        }), 3);
        QCOMPARE(probes, QList<int>({2, 3}));
        QCOMPARE(mr::replayAdapterIndex(adapters, [](int) { return false; }), -1);
        QCOMPARE(mr::replayAdapterIndex({{0, 0x1002, true, false}, adapters.first()},
                                        [](int) { return true; }), 0);
    }

    void preservesCallerOverride()
    {
        const auto before = qgetenv("QT_D3D_ADAPTER_INDEX");
        const auto restore = qScopeGuard([&] {
            if (before.isNull())
                qunsetenv("QT_D3D_ADAPTER_INDEX");
            else
                qputenv("QT_D3D_ADAPTER_INDEX", before);
        });
        qputenv("QT_D3D_ADAPTER_INDEX", "7");
        QVERIFY(!mr::preferIntegratedGraphicsForReplay());
        QCOMPARE(qgetenv("QT_D3D_ADAPTER_INDEX"), QByteArray("7"));
    }

    void nativeAdapterProbe()
    {
        const auto before = qgetenv("QT_D3D_ADAPTER_INDEX");
        if (mr::preferIntegratedGraphicsForReplay()) {
            const auto after = qgetenv("QT_D3D_ADAPTER_INDEX");
            qunsetenv("QT_D3D_ADAPTER_INDEX");
            QVERIFY(before.isNull());
            QCOMPARE(QGuiApplication::platformName(), QStringLiteral("windows"));
            bool ok = false;
            const int index = after.toInt(&ok);
            QVERIFY(ok && index >= 0);
            qInfo() << "Integrated DXGI adapter selected:" << index;
        } else {
            QCOMPARE(qgetenv("QT_D3D_ADAPTER_INDEX"), before);
            qInfo() << "Preserved system or caller graphics selection";
        }
    }
};

} // namespace

MR_DESKTOP_QTEST_SUITE(ReplayGraphics, ReplayGraphicsTests, QGuiApplication)

#include "ReplayGraphicsTests.moc"
