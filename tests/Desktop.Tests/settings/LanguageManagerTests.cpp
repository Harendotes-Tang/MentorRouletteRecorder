#include "DesktopTestRunner.h"
#include "AppSettings.h"
#include "BundledFonts.h"
#include "LanguageManager.h"
#include "TtsService.h"

#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QDir>
#include <QGlyphRun>
#include <QGuiApplication>
#include <QLocale>
#include <QQmlEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QQuickStyle>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>
#include <QTemporaryDir>
#include <QTextLayout>

#include <memory>

// 界面语言: the choice, its persistence and what a switch does to the
// application font. The compiled catalogues live in the executable, not in the
// library these tests link; the screenshot tests MentorRecorderQmlLanguage_*
// (tests/Desktop.Tests/CMakeLists.txt) run the executable with --ui-language and
// find the translated text on screen.
namespace {
/// The file the installer leaves for the first start, naming the language picked in setup.
QSettings::Status writeInstallerSeed(const QString &path, const QString &code)
{
    QSettings seed(path, QSettings::IniFormat);
    seed.setValue(QStringLiteral("Installer/Language"), code);
    seed.sync();
    return seed.status();
}

/// The faces \a text is drawn in with \a family at the macro body's size, lower-cased, in run order.
QStringList glyphFaces(const QString &family, const QString &text)
{
    QFont font(family);
    font.setPixelSize(13);
    QTextLayout layout(text, font);
    layout.beginLayout();
    layout.createLine();
    layout.endLayout();
    QStringList faces;
    const QList<QGlyphRun> runs = layout.glyphRuns();
    for (const QGlyphRun &run : runs)
        faces.append(run.rawFont().familyName().toLower());
    return faces;
}

/// Glyph indexes and positions of a one-run \a text; empty when it needed more than one face.
QList<QPointF> latinGlyphs(const QString &family, const QString &text)
{
    QFont font(family);
    font.setPixelSize(13);
    QTextLayout layout(text, font);
    layout.beginLayout();
    layout.createLine();
    layout.endLayout();
    const QList<QGlyphRun> runs = layout.glyphRuns();
    if (runs.size() != 1)
        return {};
    QList<QPointF> glyphs = runs.constFirst().positions();
    const QList<quint32> indexes = runs.constFirst().glyphIndexes();
    for (const quint32 index : indexes)
        glyphs.append(QPointF(index, 0));
    return glyphs;
}

class LanguageManagerTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void init()
    {
        QSettings settings(mr::AppSettings::filePath(), QSettings::IniFormat);
        settings.remove(QStringLiteral("ui/language"));
        settings.sync();
    }

    void languagesInDisplayOrder()
    {
        QCOMPARE(mr::LanguageManager::supportedCodes(),
                 (QStringList{"zh-CN", "zh-TW", "en", "ja"}));
        mr::AppSettings settings;
        mr::LanguageManager manager(&settings);
        const QVariantList languages = manager.languages();
        QCOMPARE(languages.size(), 4);
        QCOMPARE(languages.at(1).toMap().value("code").toString(), QStringLiteral("zh-TW"));
        QCOMPARE(languages.at(1).toMap().value("label").toString(),
                 QString::fromUtf8("繁體中文"));
        QCOMPARE(languages.at(3).toMap().value("label").toString(),
                 QString::fromUtf8("日本語"));
        QCOMPARE(mr::LanguageManager::speechLocaleFor("en"), QStringLiteral("en-US"));
        QCOMPARE(mr::LanguageManager::speechLocaleFor("ja"), QStringLiteral("ja-JP"));
        QVERIFY(!mr::LanguageManager::isSupported("fr"));
        QVERIFY(mr::LanguageManager::nativeNameFor("fr").isEmpty());
    }

    void defaultsToSimplifiedChinese()
    {
        mr::AppSettings settings;
        mr::LanguageManager manager(&settings);
        manager.initialize();
        QCOMPARE(manager.code(), QStringLiteral("zh-CN"));
        QCOMPARE(mr::LanguageManager::currentCode(), QStringLiteral("zh-CN"));
        QCOMPARE(manager.nativeName(), QString::fromUtf8("简体中文"));
        QVERIFY(!manager.pinned());
        QCOMPARE(mr::LanguageManager::instance(), &manager);
    }

    void switchPersistsAndSignalsOnce()
    {
        {
            mr::AppSettings settings;
            mr::LanguageManager manager(&settings);
            manager.initialize();
            QSignalSpy changed(&manager, &mr::LanguageManager::languageChanged);
            const int revision = manager.revision();

            manager.setLanguage("ja");
            QCOMPARE(changed.count(), 1);
            QCOMPARE(manager.revision(), revision + 1);
            QCOMPARE(mr::LanguageManager::currentCode(), QStringLiteral("ja"));
            QCOMPARE(QLocale().name(), QStringLiteral("ja_JP"));

            manager.setLanguage("ja");   // already on screen
            manager.setLanguage("fr");   // not offered
            manager.setLanguage(QString());
            QCOMPARE(changed.count(), 1);
            QCOMPARE(manager.code(), QStringLiteral("ja"));
        }
        mr::AppSettings reloaded;
        QCOMPARE(reloaded.value(QStringLiteral("ui/language"), QString()), QStringLiteral("ja"));
        mr::LanguageManager next(&reloaded);
        next.initialize();
        QCOMPARE(next.code(), QStringLiteral("ja"));
        next.setLanguage("zh-CN");
    }

    void unknownPersistedValueFallsBack()
    {
        mr::AppSettings settings;
        settings.setValue(QStringLiteral("ui/language"), QStringLiteral("klingon"));
        mr::LanguageManager manager(&settings);
        manager.initialize();
        QCOMPARE(manager.code(), QStringLiteral("zh-CN"));
    }

    void pinnedLanguageIsNeverWritten()
    {
        mr::AppSettings settings;
        mr::LanguageManager manager(&settings);
        manager.initialize("en");
        QVERIFY(manager.pinned());
        QCOMPARE(manager.code(), QStringLiteral("en"));
        manager.setLanguage("zh-TW");
        QCOMPARE(manager.code(), QStringLiteral("zh-TW"));
        QVERIFY(settings.value(QStringLiteral("ui/language"), QString()).isEmpty());
        manager.setLanguage("zh-CN");
    }

    void installerLanguageSeedsFirstSettings_data()
    {
        QTest::addColumn<QString>("code");
        const QStringList codes = mr::LanguageManager::supportedCodes();
        for (const QString &code : codes)
            QTest::newRow(qPrintable(code)) << code;
    }

    void installerLanguageSeedsFirstSettings()
    {
        QFETCH(QString, code);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString settingsPath = temp.filePath(QStringLiteral("desktop.ini"));
        const QString seedPath = temp.filePath(QStringLiteral("installer-language.ini"));
        QCOMPARE(writeInstallerSeed(seedPath, code), QSettings::NoError);
        {
            mr::AppSettings settings(settingsPath, nullptr);
            mr::LanguageManager manager(&settings);
            manager.initialize(QString(), seedPath);
            QCOMPARE(manager.code(), code);
            QCOMPARE(settings.value(QStringLiteral("ui/language"), QString()), code);
            QVERIFY(!manager.pinned());
        }
        QSettings saved(settingsPath, QSettings::IniFormat);
        QCOMPARE(saved.value(QStringLiteral("ui/language")).toString(), code);
    }

    void installerDefaultDoesNotResetUserChanges()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString settingsPath = temp.filePath(QStringLiteral("desktop.ini"));
        const QString seedPath = temp.filePath(QStringLiteral("installer-language.ini"));
        QCOMPARE(writeInstallerSeed(seedPath, QStringLiteral("ja")), QSettings::NoError);
        {
            mr::AppSettings settings(settingsPath, nullptr);
            mr::LanguageManager manager(&settings);
            manager.initialize(QString(), seedPath);
            QCOMPARE(manager.code(), QStringLiteral("ja"));
            manager.setLanguage(QStringLiteral("en"));
        }
        {
            mr::AppSettings settings(settingsPath, nullptr);
            mr::LanguageManager manager(&settings);
            // A seed supplied again still cannot override the persisted preference.
            manager.initialize(QString(), seedPath);
            QCOMPARE(manager.code(), QStringLiteral("en"));
        }
    }

    void oldSettingsWithoutLanguageKeepDefault()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString settingsPath = temp.filePath(QStringLiteral("desktop.ini"));
        {
            QSettings saved(settingsPath, QSettings::IniFormat);
            saved.setValue(QStringLiteral("ui/scale"), 125);
        }
        mr::AppSettings settings(settingsPath, nullptr);
        mr::LanguageManager manager(&settings);
        // main() supplies no installer default when desktop.ini already existed.
        manager.initialize();
        QCOMPARE(manager.code(), QStringLiteral("zh-CN"));
        QVERIFY(settings.value(QStringLiteral("ui/language"), QString()).isEmpty());
    }

    void missingAndInvalidInstallerDefaultsKeepDefault()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString seedPath = temp.filePath(QStringLiteral("installer-language.ini"));
        {
            mr::AppSettings settings(temp.filePath(QStringLiteral("missing.ini")), nullptr);
            mr::LanguageManager manager(&settings);
            manager.initialize(QString(), seedPath);
            QCOMPARE(manager.code(), QStringLiteral("zh-CN"));
            QVERIFY(settings.value(QStringLiteral("ui/language"), QString()).isEmpty());
        }
        QCOMPARE(writeInstallerSeed(seedPath, QStringLiteral("fr")), QSettings::NoError);
        mr::AppSettings settings(temp.filePath(QStringLiteral("invalid.ini")), nullptr);
        mr::LanguageManager manager(&settings);
        manager.initialize(QString(), seedPath);
        QCOMPARE(manager.code(), QStringLiteral("zh-CN"));
        QVERIFY(settings.value(QStringLiteral("ui/language"), QString()).isEmpty());
    }

    void pinnedLanguageIgnoresInstallerDefault()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString seedPath = temp.filePath(QStringLiteral("installer-language.ini"));
        QCOMPARE(writeInstallerSeed(seedPath, QStringLiteral("ja")), QSettings::NoError);
        mr::AppSettings settings(temp.filePath(QStringLiteral("desktop.ini")), nullptr);
        mr::LanguageManager manager(&settings);
        manager.initialize(QStringLiteral("en"), seedPath);
        QCOMPARE(manager.code(), QStringLiteral("en"));
        QVERIFY(manager.pinned());
        QVERIFY(settings.value(QStringLiteral("ui/language"), QString()).isEmpty());
    }

    void fontAliasFollowsLanguage()
    {
        mr::AppSettings settings;
        mr::LanguageManager manager(&settings);
        manager.initialize();
        const QString alias = QGuiApplication::font().family();
        QVERIFY(alias.startsWith(QStringLiteral("MentorRecorder Interface zh-CN ")));
        QCOMPARE(QGuiApplication::font().families(), QStringList{alias});
        const QStringList base = QFont::substitutes(alias);
        QVERIFY(!base.isEmpty());
        const QFont liveFont = QGuiApplication::font();
        const QString liveFamily = QFontInfo(liveFont).family();
        QSignalSpy databaseChanged(qGuiApp, &QGuiApplication::fontDatabaseChanged);

        manager.setLanguage("ja");
        const QString jaAlias = QGuiApplication::font().family();
        QVERIFY(jaAlias != alias);
        const QStringList ja = QFont::substitutes(jaAlias);
        // This language's faces (those installed) in front, the base stack behind.
        QVERIFY(ja.size() >= base.size());
        QCOMPARE(ja.mid(ja.size() - base.size()), base);
        if (QFontDatabase::hasFamily(QStringLiteral("Yu Gothic UI")))
            QCOMPARE(ja.constFirst().toLower(), QStringLiteral("yu gothic ui"));

        manager.setLanguage("zh-TW");
        const QStringList tw = QFont::substitutes(QGuiApplication::font().family());
        QVERIFY(!tw.contains(QStringLiteral("Yu Gothic UI"), Qt::CaseInsensitive));

        manager.setLanguage("en");
        QCOMPARE(QFont::substitutes(QGuiApplication::font().family()), base);
        manager.setLanguage("zh-CN");
        QCOMPARE(QGuiApplication::font().family(), alias);
        QCOMPARE(QFont::substitutes(alias), base);
        QCOMPARE(QFontInfo(liveFont).family(), liveFamily);
        QCOMPARE(databaseChanged.count(), 0);
    }

    void anotherManagerDoesNotNestLanguageFontStacks()
    {
        mr::LanguageManager first(nullptr);
        first.initialize("zh-CN");
        const QStringList base = QFont::substitutes(QGuiApplication::font().family());
        for (int round = 0; round < 4; ++round) {
            first.setLanguage("ja");
            mr::LanguageManager next(nullptr);
            next.initialize("zh-CN");
            QCOMPARE(QFont::substitutes(QGuiApplication::font().family()), base);
            first.setLanguage("zh-CN");
        }
    }

    // 宏正文、路径与操作码用等宽字体；它缺的汉字和全角标点要取界面字体，不能交给平台回退。
    // 离屏渲染按字母序先回退到 Microsoft JhengHei，把「，」「。」画成居中的小点（2026-11-27）。
    void monospaceFallsBackToTheInterfaceFace()
    {
        QVERIFY(mr::registerBundledFonts());
#ifdef Q_OS_WIN
        const QString windowsDir = qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows"));
        for (const char *file : {"Fonts/msyh.ttc", "Fonts/msjh.ttc"})
            QFontDatabase::addApplicationFont(QDir(windowsDir).filePath(QString::fromLatin1(file)));
#endif
        const QString yahei = QStringLiteral("Microsoft YaHei UI");
        const QString jhenghei = QStringLiteral("Microsoft JhengHei UI");
        if (!QFontDatabase::hasFamily(yahei) || !QFontDatabase::hasFamily(jhenghei))
            QSKIP("Needs Microsoft YaHei UI and Microsoft JhengHei UI");
        const QFont savedFont = QGuiApplication::font();
        const auto restoreFont = qScopeGuard([&] { QGuiApplication::setFont(savedFont); });
        QFont baseFont;
        baseFont.setFamilies({yahei, QStringLiteral("Microsoft YaHei")});
        QGuiApplication::setFont(baseFont);
        mr::LanguageManager manager(nullptr);
        manager.initialize("zh-CN");

        const QString plex = QStringLiteral("IBM Plex Mono");
        const QString mono = manager.withInterfaceFallback(plex);
        QVERIFY(mono != plex);
        QCOMPARE(manager.withInterfaceFallback(plex), mono);
        // A family the machine does not have stays as it was (Qt's generic names included).
        QCOMPARE(manager.withInterfaceFallback(QStringLiteral("No Such Family")),
                 QStringLiteral("No Such Family"));

        // Han context, and full-width punctuation right after Latin letters.
        QCOMPARE(glyphFaces(mono, QString::fromUtf8("两侧石像先别打，大家集中打。")),
                 QStringList{yahei.toLower()});
        const QStringList mixed = glyphFaces(mono, QString::fromUtf8("/p OK，go。<se.1>"));
        QVERIFY2(!mixed.isEmpty(), "no glyph runs");
        for (const QString &face : mixed)
            QVERIFY2(face == yahei.toLower() || face == plex.toLower(), qPrintable(mixed.join(", ")));
        // Latin keeps exactly the monospace glyphs and advances.
        const QString latin = QStringLiteral("/p BOSS <se.1> 0x02F5 ijl mwm");
        const QList<QPointF> plain = latinGlyphs(plex, latin);
        QVERIFY(!plain.isEmpty());
        QCOMPARE(latinGlyphs(mono, latin), plain);

        // Theme.monoFamily follows a live switch: 繁體中文 draws them in its own face.
        const QString qml = QString::fromUtf8(MR_DESKTOP_QML_DIR);
        qmlRegisterSingletonType(QUrl::fromLocalFile(qml + "/Theme.qml"), "MentorRecorder", 1, 0, "Theme");
        QQmlEngine engine;
        engine.rootContext()->setContextProperty("Lang", &manager);
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport MentorRecorder\nQtObject { property string mono: Theme.monoFamily }",
                          QUrl());
        std::unique_ptr<QObject> probe(component.create());
        QVERIFY2(probe, qPrintable(component.errorString()));
        QCOMPARE(probe->property("mono").toString(), mono);
        manager.setLanguage("zh-TW");
        const QString traditional = probe->property("mono").toString();
        QCOMPARE(traditional, manager.withInterfaceFallback(plex));
        QVERIFY(traditional != mono);
        QCOMPARE(glyphFaces(traditional, QString::fromUtf8("先别打，大家。")), QStringList{jhenghei.toLower()});
        manager.setLanguage("zh-CN");
        QCOMPARE(probe->property("mono").toString(), mono);
    }

    // Qt's font cache tells the engines of one face apart by how many families wait behind it,
    // not by which: two stacks of equal length behind IBM Plex Mono would share whichever engine
    // was built first, so a switch between two languages could keep the first one's face.
    void monospaceStacksOfEqualLengthKeepTheirOwnFace()
    {
        QVERIFY(mr::registerBundledFonts());
#ifdef Q_OS_WIN
        const QString windowsDir = qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows"));
        for (const char *file : {"Fonts/msyh.ttc", "Fonts/msjh.ttc"})
            QFontDatabase::addApplicationFont(QDir(windowsDir).filePath(QString::fromLatin1(file)));
#endif
        const QString yahei = QStringLiteral("Microsoft YaHei UI");
        const QString jhenghei = QStringLiteral("Microsoft JhengHei UI");
        if (!QFontDatabase::hasFamily(yahei) || !QFontDatabase::hasFamily(jhenghei))
            QSKIP("Needs Microsoft YaHei UI and Microsoft JhengHei UI");
        const QFont savedFont = QGuiApplication::font();
        const auto restoreFont = qScopeGuard([&] { QGuiApplication::setFont(savedFont); });
        const QString plex = QStringLiteral("IBM Plex Mono");
        const QString text = QString::fromUtf8("先别打，大家。");
        // Two interface stacks of two faces each: the monospace stacks are both three long.
        QStringList faces;
        for (const QStringList &base : {QStringList{yahei, QStringLiteral("Microsoft YaHei")},
                                        QStringList{jhenghei, QStringLiteral("Microsoft JhengHei")}}) {
            QFont baseFont;
            baseFont.setFamilies(base);
            QGuiApplication::setFont(baseFont);
            mr::LanguageManager manager(nullptr);
            manager.initialize("zh-CN");
            faces.append(glyphFaces(manager.withInterfaceFallback(plex), text).join(QLatin1Char('+')));
        }
        QCOMPARE(faces, (QStringList{yahei.toLower(), jhenghei.toLower()}));
    }

    void navigationFontAndInkFollowLiveLanguageSwitch()
    {
        QVERIFY(mr::registerBundledFonts());
#ifdef Q_OS_WIN
        const QString windowsDir = qEnvironmentVariable("WINDIR", QStringLiteral("C:/Windows"));
        for (const char *file : {"Fonts/msyh.ttc", "Fonts/msjh.ttc", "Fonts/YuGothM.ttc"})
            QFontDatabase::addApplicationFont(QDir(windowsDir).filePath(QString::fromLatin1(file)));
#endif
        if (qEnvironmentVariableIsSet("MR_TEST_TRADITIONAL_NATIVE_DPI")
            && !QFontDatabase::hasFamily(QStringLiteral("Microsoft JhengHei UI")))
            QSKIP("The Windows DPI regression requires Microsoft JhengHei UI");
        const QFont savedFont = QGuiApplication::font();
        const QString alias = QStringLiteral("MentorRecorder Interface");
        const QStringList savedSubstitutes = QFont::substitutes(alias);
        const auto savedRenderType = QQuickWindow::textRenderType();
        const auto restoreFont = qScopeGuard([&] {
            QFont::removeSubstitutions(alias);
            QFont::insertSubstitutions(alias, savedSubstitutes);
            QGuiApplication::setFont(savedFont);
            QQuickWindow::setTextRenderType(savedRenderType);
        });
        QFont baseFont;
        QStringList baseFamilies;
        if (QFontDatabase::hasFamily(QStringLiteral("Microsoft YaHei UI")))
            baseFamilies.append(QStringLiteral("Microsoft YaHei UI"));
        baseFamilies.append(QStringLiteral("Noto Sans SC"));
        baseFont.setFamilies(baseFamilies);
        QGuiApplication::setFont(baseFont);
        mr::LanguageManager manager(nullptr);
        manager.initialize("zh-CN");
        const QString qml = QString::fromUtf8(MR_DESKTOP_QML_DIR);
        qmlRegisterSingletonType(QUrl::fromLocalFile(qml + "/Theme.qml"),
                                 "MentorRecorder", 1, 0, "Theme");
        qmlRegisterType(QUrl::fromLocalFile(qml + "/components/NavItem.qml"),
                        "MentorRecorder", 1, 0, "NavItem");
        // NavItem shows a label the rail cut short in the application's tool tip.
        qmlRegisterType(QUrl::fromLocalFile(qml + "/components/ElideTip.qml"),
                        "MentorRecorder", 1, 0, "ElideTip");
        qmlRegisterType(QUrl::fromLocalFile(qml + "/components/AppToolTip.qml"),
                        "MentorRecorder", 1, 0, "AppToolTip");
        qmlRegisterType(QUrl::fromLocalFile(qml + "/overlay/OverlayToolTip.qml"),
                        "MentorRecorder", 1, 0, "OverlayToolTip");
        QQuickWindow::setTextRenderType(QQuickWindow::NativeTextRendering);
        QQmlEngine engine;
        manager.attachEngine(&engine);
        engine.rootContext()->setContextProperty("Lang", &manager);
        engine.rootContext()->setContextProperty("ReduceMotion", true);
        engine.rootContext()->setContextProperty("App", QVariantMap{{"dark", false}});
        QQmlComponent component(&engine);
        component.setData(R"(import QtQuick
import MentorRecorder
Window {
    width: 240; height: 120; visible: true; color: "white"
    NavItem { objectName: "navigation"; x: 20; y: 20; width: 168
        label: Lang.code === "zh-TW" ? "一般" : "通用"
        sub: Lang.code === "zh-TW" ? "語言 · 啟動 · 記錄 · 外觀" : "语言 · 启动 · 记录 · 外观"
    }
})", QUrl());
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        QVERIFY(window);
        auto *navigation = root->findChild<QQuickItem *>("navigation");
        QVERIFY(navigation);
        // Keep the same Text items alive while language and selection weight change.
        for (const QString &code : {QStringLiteral("zh-TW"), QStringLiteral("ja"),
                                   QStringLiteral("zh-TW"), QStringLiteral("zh-CN")}) {
            manager.setLanguage(code);
            const QString family = manager.displayFamily(code);
            for (bool selected : {true, false}) {
                QSignalSpy frames(window, &QQuickWindow::frameSwapped);
                navigation->setProperty("current", selected);
                window->requestUpdate();
                QVERIFY(QTest::qWaitFor([&] { return !frames.isEmpty(); }));
                QQuickItem *label = nullptr;
                int checked = 0;
                const QList<QQuickItem *> items = navigation->findChildren<QQuickItem *>();
                for (auto *item : items) {
                    const QString text = item->property("text").toString();
                    if (text != navigation->property("label").toString()
                        && text != navigation->property("sub").toString())
                        continue;
                    const QFont actual = item->property("font").value<QFont>();
                    QCOMPARE(QFontInfo(actual).family(), QFontInfo(QFont(family)).family());
                    QCOMPARE(item->property("renderType").toInt(),
                             static_cast<int>(code == QLatin1String("zh-TW")
                                 ? QQuickWindow::CurveTextRendering : QQuickWindow::NativeTextRendering));
                    if (text == navigation->property("label").toString()) {
                        QCOMPARE(actual.weight(), selected ? QFont::DemiBold : QFont::Medium);
                        label = item;
                    }
                    ++checked;
                }
                QCOMPARE(checked, 2);
                QVERIFY(label);
                if (code != QLatin1String("zh-TW"))
                    continue;
                // Text-property assertions miss an invisible 一. Inspect its first
                // character cell in the rendered frame, excluding the following 般.
                QImage frame;
                QVERIFY(QTest::qWaitFor([&] {
                    frame = window->grabWindow();
                    return !frame.isNull();
                }));
                const qreal dpr = window->devicePixelRatio();
                const QRectF cell = label->mapRectToScene(QRectF(0, 0, 13, label->height()));
                const QImage glyph = frame.copy(QRect(qFloor(cell.x() * dpr),
                    qFloor(cell.y() * dpr), qCeil(cell.width() * dpr), qCeil(cell.height() * dpr)));
                bool hasInk = false;
                for (int y = 0; y < glyph.height(); ++y)
                    for (int x = 0; x < glyph.width(); ++x)
                        hasInk |= glyph.pixelColor(x, y).red() < 180;
                QVERIFY2(hasInk, "The first character of 一般 has no visible ink after switching language");
            }
        }
    }

    // 播报跟随界面语言: each language keeps its own voice and templates;
    // 简体中文 keeps the keys earlier builds wrote.
    void speechSettingsArePerLanguage()
    {
        QSettings raw(mr::AppSettings::filePath(), QSettings::IniFormat);
        const QStringList keys = raw.allKeys();
        for (const QString &key : keys) {
            if (key.startsWith(QLatin1String("tts/")))
                raw.remove(key);
        }
        raw.sync();

        mr::AppSettings settings;
        mr::LanguageManager manager(&settings);
        manager.initialize();
        QCOMPARE(settings.templateMatched(), QString::fromUtf8("指导者任务匹配成功"));
        QVERIFY(!settings.templatesCustomised());
        settings.setTemplateEntered(QString::fromUtf8("进本 {duty}"));
        settings.setTtsVoice(QStringLiteral("local:Huihui"));
        QVERIFY(settings.templatesCustomised());

        QSignalSpy changed(&settings, &mr::AppSettings::ttsChanged);
        manager.setLanguage("en");
        // The library carries no catalogue, so the English default reads as its
        // source text here; what matters is that nothing of 简体中文 leaks over.
        QCOMPARE(settings.templateEntered(), QString::fromUtf8("进入 {duty}"));
        QVERIFY(settings.ttsVoice().isEmpty());
        QVERIFY(!settings.templatesCustomised());
        settings.setTemplateEntered(QStringLiteral("Entering {duty}"));
        settings.setTtsVoice(QStringLiteral("local:Zira"));
        QVERIFY(changed.count() >= 2);

        QSettings stored(mr::AppSettings::filePath(), QSettings::IniFormat);
        QCOMPARE(stored.value(QStringLiteral("tts/tpl_entered")).toString(),
                 QString::fromUtf8("进本 {duty}"));
        QCOMPARE(stored.value(QStringLiteral("tts/en/tpl_entered")).toString(),
                 QStringLiteral("Entering {duty}"));
        QCOMPARE(stored.value(QStringLiteral("tts/voice")).toString(), QStringLiteral("local:Huihui"));
        QCOMPARE(stored.value(QStringLiteral("tts/en/voice")).toString(), QStringLiteral("local:Zira"));

        settings.resetTemplates();
        QCOMPARE(settings.templateEntered(), QString::fromUtf8("进入 {duty}"));
        QCOMPARE(settings.ttsVoice(), QStringLiteral("local:Zira")); // the voice is not a template

        manager.setLanguage("zh-CN");
        QCOMPARE(settings.templateEntered(), QString::fromUtf8("进本 {duty}"));
        QCOMPARE(settings.ttsVoice(), QStringLiteral("local:Huihui"));
        // Put back to its default, a line counts as unedited again.
        settings.setTemplateEntered(QString::fromUtf8("进入 {duty}"));
        QVERIFY(!settings.templatesCustomised());
    }

    void voicesOrderedForTheLanguage()
    {
        using Voice = mr::TtsService::VoiceEntry;
        const QList<Voice> voices{
            {.name=QStringLiteral("Zira"), .locale=QLocale(QLocale::English, QLocale::UnitedStates)},
            {.name=QStringLiteral("Haruka"), .locale=QLocale(QLocale::Japanese, QLocale::Japan)},
            {.name=QStringLiteral("Hanhan"), .locale=QLocale(QLocale::Chinese, QLocale::Taiwan)},
            {.name=QStringLiteral("Huihui"), .locale=QLocale(QLocale::Chinese, QLocale::China)},
            {.name=QStringLiteral("Hazel"), .locale=QLocale(QLocale::English, QLocale::UnitedKingdom)},
        };
        const auto names = [](const QList<Voice> &list) {
            QStringList out;
            for (const Voice &voice : list)
                out.append(voice.name);
            return out;
        };
        // Default: zh-CN first, as every earlier build did.
        QCOMPARE(names(mr::TtsService::orderVoices(voices)).constFirst(), QStringLiteral("Huihui"));
        QCOMPARE(names(mr::TtsService::orderVoices(voices, QLocale(QStringLiteral("en-US")))),
                 (QStringList{"Zira", "Hazel", "Huihui", "Haruka", "Hanhan"}));
        QCOMPARE(names(mr::TtsService::orderVoices(voices, QLocale(QStringLiteral("zh-TW")))),
                 (QStringList{"Hanhan", "Huihui", "Zira", "Haruka", "Hazel"}));
        QCOMPARE(names(mr::TtsService::orderVoices(voices, QLocale(QStringLiteral("ja-JP")))).constFirst(),
                 QStringLiteral("Haruka"));

        const QList<Voice> chineseOnly{voices.at(3)};
        QVERIFY(mr::TtsService::missesLanguage(chineseOnly, QLocale(QStringLiteral("ja-JP"))));
        // A mainland voice reads 繁體中文 too.
        QVERIFY(!mr::TtsService::missesLanguage(chineseOnly, QLocale(QStringLiteral("zh-TW"))));
        QVERIFY(!mr::TtsService::missesLanguage({}, QLocale(QStringLiteral("ja-JP"))));
    }

    void engineFollowsLanguage()
    {
        mr::AppSettings settings;
        mr::LanguageManager manager(&settings);
        manager.initialize();
        QQmlEngine engine;
        manager.attachEngine(&engine);
        QCOMPARE(engine.uiLanguage(), QStringLiteral("zh-CN"));
        manager.setLanguage("en");
        QCOMPARE(engine.uiLanguage(), QStringLiteral("en"));
        manager.setLanguage("zh-CN");
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(LanguageManager)
{
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    LanguageManagerTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "LanguageManagerTests.moc"
