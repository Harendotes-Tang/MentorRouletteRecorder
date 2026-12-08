// The history table's columns (docs/ui-design.md §4.2): HistoryColumnsController on its own -
// order, visibility, widths and their bounds, what reaches desktop.ini and what survives a
// damaged one. The page that shows them is HistoryColumnsTests.
#include "DesktopTestRunner.h"
#include "AppSettings.h"
#include "HistoryColumnsController.h"

#include <QFile>
#include <QGuiApplication>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {
QStringList defaults()
{
    return mr::HistoryColumnsController::defaultOrder();
}

class HistoryColumnsControllerTests final : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void defaultsAndBounds()
    {
        mr::HistoryColumnsController columns(nullptr);
        QSignalSpy changed(&columns, &mr::HistoryColumnsController::layoutChanged);
        QCOMPARE(columns.order(), defaults());
        QCOMPARE(columns.visible(), defaults());
        QVERIFY(columns.widths().isEmpty());
        QVERIFY(!columns.customised());
        QCOMPARE(columns.width(QStringLiteral("date")), 0);
        QVERIFY(columns.canHide(QStringLiteral("date")));
        QVERIFY(!columns.canHide(QStringLiteral("bogus")));

        columns.setVisible(QStringLiteral("date"), false);
        QVERIFY(!columns.isVisible(QStringLiteral("date")));
        QCOMPARE(columns.visible().size(), defaults().size() - 1);
        QCOMPARE(columns.order(), defaults()); // 隐藏不改变顺序。
        QVERIFY(columns.customised());
        QCOMPARE(changed.size(), 1);
        columns.setVisible(QStringLiteral("date"), false); // 已隐藏：无变化。
        QCOMPARE(changed.size(), 1);
        columns.setVisible(QStringLiteral("bogus"), false);
        QCOMPARE(changed.size(), 1);

        // The last shown column cannot go.
        const QStringList keys = defaults();
        for (const QString &key : keys)
            columns.setVisible(key, false);
        QCOMPARE(columns.visible(), QStringList{QStringLiteral("marks")});
        QVERIFY(!columns.canHide(QStringLiteral("marks")));
        columns.setVisible(QStringLiteral("marks"), false);
        QCOMPARE(columns.visible(), QStringList{QStringLiteral("marks")});
        columns.setVisible(QStringLiteral("date"), true);
        QCOMPARE(columns.visible(), QStringList({QStringLiteral("date"), QStringLiteral("marks")}));

        // Widths are clamped; 0 returns the column to the page's default.
        columns.setWidth(QStringLiteral("date"), 10);
        QCOMPARE(columns.width(QStringLiteral("date")), mr::HistoryColumnsController::kMinimumWidth);
        columns.setWidth(QStringLiteral("date"), 5000);
        QCOMPARE(columns.width(QStringLiteral("date")), mr::HistoryColumnsController::kMaximumWidth);
        columns.setWidth(QStringLiteral("date"), 140);
        QCOMPARE(columns.widths().value(QStringLiteral("date")).toInt(), 140);
        const qsizetype before = changed.size();
        columns.setWidth(QStringLiteral("date"), 140);
        columns.setWidth(QStringLiteral("bogus"), 140);
        QCOMPARE(changed.size(), before);
        columns.setWidth(QStringLiteral("date"), 0);
        QVERIFY(columns.widths().isEmpty());

        columns.reset();
        QCOMPARE(columns.order(), defaults());
        QCOMPARE(columns.visible(), defaults());
        QVERIFY(!columns.customised());
        const qsizetype afterReset = changed.size();
        columns.reset(); // 已是默认：无变化。
        QCOMPARE(changed.size(), afterReset);
    }

    void moveKeepsHiddenColumnsInPlace()
    {
        mr::HistoryColumnsController columns(nullptr);
        columns.setVisible(QStringLiteral("entered"), false);
        columns.moveTo(QStringLiteral("duty"), 0);
        QCOMPARE(columns.visible().constFirst(), QStringLiteral("duty"));
        // 进本 keeps its slot between 日期 and 结束; the shown columns take the new order.
        QStringList expected{QStringLiteral("duty"), QStringLiteral("entered"), QStringLiteral("date"),
                             QStringLiteral("ended"), QStringLiteral("category"), QStringLiteral("job"),
                             QStringLiteral("result"), QStringLiteral("duration"), QStringLiteral("source"),
                             QStringLiteral("marks")};
        QCOMPARE(columns.order(), expected);
        columns.moveTo(QStringLiteral("duty"), 999); // 越界：落到最后。
        QCOMPARE(columns.visible().constLast(), QStringLiteral("duty"));
        QCOMPARE(columns.order().indexOf(QStringLiteral("entered")), 1);
        columns.moveTo(QStringLiteral("entered"), 0); // 隐藏的列不能拖。
        QCOMPARE(columns.order().indexOf(QStringLiteral("entered")), 1);
        columns.moveTo(QStringLiteral("bogus"), 0);
        const QStringList unchanged = columns.order();
        const int lastVisibleIndex = static_cast<int>(columns.visible().size() - 1);
        columns.moveTo(QStringLiteral("duty"), lastVisibleIndex); // 原位：无变化。
        QCOMPARE(columns.order(), unchanged);
    }

    void persistsByKeyAcrossRestart()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("columns.ini"));
        {
            mr::AppSettings settings(path, nullptr);
            mr::HistoryColumnsController columns(&settings);
            columns.setVisible(QStringLiteral("source"), false);
            columns.moveTo(QStringLiteral("marks"), 0);
            columns.setWidth(QStringLiteral("date"), 150);
            columns.setWidth(QStringLiteral("job"), 90);
            QCOMPARE(settings.historyHiddenColumns(), QStringList{QStringLiteral("source")});
            QCOMPARE(settings.historyColumnOrder().constFirst(), QStringLiteral("marks"));
            QCOMPARE(settings.historyColumnWidths().value(QStringLiteral("date")).toInt(), 150);
        }
        {
            mr::AppSettings settings(path, nullptr);
            mr::HistoryColumnsController columns(&settings);
            QVERIFY(columns.customised());
            QVERIFY(!columns.isVisible(QStringLiteral("source")));
            QCOMPARE(columns.visible().constFirst(), QStringLiteral("marks"));
            QCOMPARE(columns.order().size(), defaults().size());
            QCOMPARE(columns.width(QStringLiteral("date")), 150);
            QCOMPARE(columns.width(QStringLiteral("job")), 90);
            QCOMPARE(columns.width(QStringLiteral("duty")), 0);
        }
        // Keys, never titles: the interface language has no say in the file.
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QString text = QString::fromUtf8(file.readAll());
        QVERIFY(text.contains(QStringLiteral("column_order=")));
        QVERIFY(text.contains(QStringLiteral("hidden_columns=")));
        QVERIFY(text.contains(QStringLiteral("column_width")));
        QVERIFY(!text.contains(QString::fromUtf8("日期")));
        QVERIFY(!text.contains(QString::fromUtf8("标记")));
        {
            mr::AppSettings settings(path, nullptr);
            mr::HistoryColumnsController columns(&settings);
            columns.reset();
            QVERIFY(settings.historyColumnOrder().isEmpty());
            QVERIFY(settings.historyHiddenColumns().isEmpty());
            QVERIFY(settings.historyColumnWidths().isEmpty());
        }
        mr::AppSettings settings(path, nullptr);
        mr::HistoryColumnsController columns(&settings);
        QVERIFY(!columns.customised());
    }

    /// 角色 exists only while the page offers it (a region that tells its characters apart).
    /// Withheld, it is in neither list and takes part in nothing; offered, it sits before 标记,
    /// also in an arrangement stored before the column existed.
    void theCharacterColumnIsWithheldUntilThePageOffersIt()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("columns.ini"));
        const QString character = QStringLiteral("character");
        {
            mr::AppSettings settings(path, nullptr);
            mr::HistoryColumnsController columns(&settings);
            QVERIFY(!columns.characterOffered());
            QCOMPARE(columns.order(), defaults());
            QVERIFY(!columns.isVisible(character));
            columns.setVisible(character, false); // 不存在的列：无事可做。
            columns.moveTo(character, 0);
            QVERIFY(!columns.customised());
            // An arrangement made without it, as an older build stored it.
            columns.moveTo(QStringLiteral("marks"), 0);
            columns.setVisible(QStringLiteral("source"), false);
            QCOMPARE(columns.visible().size(), defaults().size() - 1);

            QSignalSpy changed(&columns, &mr::HistoryColumnsController::layoutChanged);
            columns.setCharacterOffered(true);
            QCOMPARE(changed.size(), 1);
            QVERIFY(columns.isVisible(character));
            QCOMPARE(columns.order().size(), defaults().size() + 1);
            columns.setWidth(character, 120);
            columns.setCharacterOffered(false);
            QVERIFY(!columns.visible().contains(character));
            QCOMPARE(columns.visible().constFirst(), QStringLiteral("marks"));
        }
        // What was stored for it waits for the next time it is offered.
        mr::AppSettings settings(path, nullptr);
        mr::HistoryColumnsController columns(&settings);
        QVERIFY(!columns.order().contains(character));
        columns.setCharacterOffered(true);
        QCOMPARE(columns.width(character), 120);
        columns.reset();
        const QStringList order = columns.order();
        QCOMPARE(order.indexOf(character), order.indexOf(QStringLiteral("marks")) - 1);
        QCOMPARE(order.indexOf(character), order.indexOf(QStringLiteral("source")) + 1);
    }

    void withholdingTheOnlyVisibleColumnKeepsADateColumn()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        mr::AppSettings settings(directory.filePath(QStringLiteral("columns.ini")), nullptr);
        mr::HistoryColumnsController columns(&settings);
        columns.setCharacterOffered(true);
        const QStringList keys = defaults();
        for (const QString &key : keys)
            columns.setVisible(key, false);
        QCOMPARE(columns.visible(), QStringList{QStringLiteral("character")});
        QSignalSpy changed(&columns, &mr::HistoryColumnsController::layoutChanged);
        columns.setCharacterOffered(false);
        QCOMPARE(changed.size(), 1);
        QCOMPARE(columns.visible(), QStringList{QStringLiteral("date")});
        QVERIFY(!columns.canHide(QStringLiteral("date")));
        QVERIFY(!settings.historyHiddenColumns().contains(QStringLiteral("date")));
        mr::HistoryColumnsController restored(&settings);
        QCOMPARE(restored.visible(), columns.visible());
        columns.setCharacterOffered(true);
        QCOMPARE(columns.visible(), (QStringList{QStringLiteral("date"), QStringLiteral("character")}));
    }

    void toleratesACorruptFile()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("columns.ini"));
        {
            QSettings raw(path, QSettings::IniFormat);
            raw.setValue(QStringLiteral("history/column_order"),
                         QStringList({QStringLiteral("bogus"), QStringLiteral("marks"), QStringLiteral("marks"), QStringLiteral("date")}));
            raw.setValue(QStringLiteral("history/hidden_columns"), defaults() << QStringLiteral("bogus"));
            raw.setValue(QStringLiteral("history/column_width/job"), 12);
            raw.setValue(QStringLiteral("history/column_width/bogus"), 200);
            raw.setValue(QStringLiteral("history/column_width/date"), QStringLiteral("wide"));
            raw.setValue(QStringLiteral("history/column_width/duty"), -5);
        }
        mr::AppSettings settings(path, nullptr);
        mr::HistoryColumnsController columns(&settings);
        // Unknown keys go, repeats collapse, the rest follow in the design order.
        QStringList expected{QStringLiteral("marks"), QStringLiteral("date")};
        const QStringList keys = defaults();
        for (const QString &key : keys)
            if (!expected.contains(key))
                expected.append(key);
        QCOMPARE(columns.order(), expected);
        // Everything hidden shows everything.
        QCOMPARE(columns.visible(), expected);
        QCOMPARE(columns.width(QStringLiteral("job")), mr::HistoryColumnsController::kMinimumWidth);
        QCOMPARE(columns.width(QStringLiteral("bogus")), 0);
        QCOMPARE(columns.width(QStringLiteral("date")), 0);
        QCOMPARE(columns.width(QStringLiteral("duty")), 0);
        QCOMPARE(columns.widths().size(), 1);
    }
};
} // namespace

MR_DESKTOP_QTEST_SUITE(HistoryColumnsController, HistoryColumnsControllerTests, QGuiApplication)
#include "HistoryColumnsControllerTests.moc"
