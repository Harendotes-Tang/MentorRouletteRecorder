#include "DesktopTestRunner.h"
#include "MockBackend.h"
#include "QmlComponentTestSupport.h"
#include "SpeechController.h"
#include "TestCollectorGuard.h"

#include <QGuiApplication>
#include <QQmlContext>
#include <QQuickStyle>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTest>

namespace {

class PanelBackend final : public mr::MockBackend
{
public:
    QJsonObject lastSave;
    mr::BackendReply *request(const QString &type, const QJsonObject &payload = {}) override
    {
        if (type == QLatin1String("UpdateSpeechSettings"))
            lastSave = payload;
        return mr::MockBackend::request(type, payload);
    }
};

struct PanelScene
{
    PanelBackend backend;
    mr::SpeechController speech;
    mrtest::QmlComponentScene scene;

    void open(const QString &provider)
    {
        backend.setSpeechFixture(provider);
        speech.setBackend(&backend);
        QTRY_VERIFY(speech.loaded());
        auto *context = scene.engine.rootContext();
        context->setContextProperty(QStringLiteral("App"), QVariantMap{{QStringLiteral("dark"), false}});
        context->setContextProperty(QStringLiteral("ReduceMotion"), true);
        context->setContextProperty(QStringLiteral("Speech"), &speech);
        QVERIFY2(scene.create(R"(import QtQuick
import QtQuick.Controls
import MentorRecorder
ApplicationWindow {
    width: 900; height: 760; visible: true
    OnlineSpeechPanel {
        width: 860; speech: Speech
        voiceId: Speech.voiceIdFor(Speech.provider, Speech.voice)
    }
})", QStringLiteral("/components/OnlineSpeechPanelTest.qml")), qPrintable(scene.errors));
    }

    QQuickItem *item(const char *suffix) const
    {
        return scene.root->findChild<QQuickItem *>(QStringLiteral("onlineSpeech") + QString::fromLatin1(suffix));
    }
};

class OnlineSpeechPanelTests final : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerSourceQmlComponents());
    }

    void changingProviderNeverSubmitsThePreviousKey()
    {
        PanelScene form;
        form.open(QStringLiteral("azure"));
        QVERIFY(form.scene.root);
        auto *panel = form.item("Card");
        auto *key = form.item("KeyField");
        auto *region = form.item("RegionField");
        auto *test = form.item("TestButton");
        QVERIFY(panel && key && region && test);
        QVERIFY(test->isEnabled());
        key->setProperty("text", QStringLiteral("placeholder"));
        QVERIFY(!test->isEnabled());
        region->setProperty("text", QStringLiteral(" EastAsia "));
        QCOMPARE(key->property("text").toString(), QStringLiteral("placeholder"));
        region->setProperty("text", QStringLiteral("japaneast"));
        QVERIFY(key->property("text").toString().isEmpty());
        key->setProperty("text", QStringLiteral("region-only"));
        panel->setProperty("draftProvider", QStringLiteral("openai_compatible"));
        QVERIFY(key->property("text").toString().isEmpty());
        QVERIFY(!test->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(panel, "save"));
        QVERIFY(form.backend.lastSave.contains(QStringLiteral("provider")));
        QVERIFY(!form.backend.lastSave.contains(QStringLiteral("api_key")));
    }

    void equivalentAddressesKeepTheBindingButPathsAndPortsDiffer()
    {
        PanelScene form;
        form.open(QStringLiteral("openai"));
        QVERIFY(form.scene.root);
        auto *url = form.item("UrlField");
        auto *key = form.item("KeyField");
        auto *test = form.item("TestButton");
        auto *clear = form.item("ClearKeyButton");
        QVERIFY(url && key && test && clear);
        url->setProperty("text", QStringLiteral(" https://API.EXAMPLE.com:443/v1/ "));
        QVERIFY(clear->isEnabled());
        QVERIFY(test->isEnabled());
        key->setProperty("text", QStringLiteral("placeholder"));
        url->setProperty("text", QStringLiteral("https://api.example.com/v1"));
        QCOMPARE(key->property("text").toString(), QStringLiteral("placeholder"));
        url->setProperty("text", QStringLiteral("https://api.example.com/V1"));
        QVERIFY(key->property("text").toString().isEmpty());
        QVERIFY(!clear->isEnabled());
        key->setProperty("text", QStringLiteral("path-only"));
        url->setProperty("text", QStringLiteral("https://api.example.com:8443/V1"));
        QVERIFY(key->property("text").toString().isEmpty());
        QVERIFY(!test->isEnabled());
    }

    void unicodeAndAceAddressesDoNotShareKeys()
    {
        PanelScene form;
        form.open(QStringLiteral("openai"));
        QVERIFY(form.scene.root);
        auto *panel = form.item("Card");
        auto *url = form.item("UrlField");
        auto *key = form.item("KeyField");
        auto *test = form.item("TestButton");
        QVERIFY(panel && url && key && test);
        QSignalSpy saved(&form.speech, &mr::SpeechController::saveFinished);
        url->setProperty("text", QStringLiteral("https://bücher.de/v1"));
        key->setProperty("text", QStringLiteral("placeholder"));
        QVERIFY(QMetaObject::invokeMethod(panel, "save"));
        QTRY_COMPARE(saved.size(), 1);
        QVERIFY(saved.first().first().toBool());
        QCOMPARE(form.speech.openaiBaseUrl(), QStringLiteral("https://bücher.de/v1"));
        QVERIFY(test->isEnabled());
        key->setProperty("text", QStringLiteral("unicode-only"));
        url->setProperty("text", QStringLiteral("https://xn--bcher-kva.de/v1"));
        QVERIFY(key->property("text").toString().isEmpty());
        QVERIFY(!panel->property("keyStored").toBool());
        QVERIFY(!test->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(panel, "save"));
        QTRY_COMPARE(saved.size(), 2);
        QVERIFY(saved.last().first().toBool());
        QVERIFY(!form.speech.hasKey());
    }

    void rejectedReplacementDoesNotTestThePreviousKey()
    {
        PanelScene form;
        form.open(QStringLiteral("azure"));
        QVERIFY(form.scene.root);
        auto *panel = form.item("Card");
        auto *key = form.item("KeyField");
        auto *test = form.item("TestButton");
        QVERIFY(panel && key && test);
        QSignalSpy requested(&form.speech, &mr::SpeechController::testRequested);
        QSignalSpy saved(&form.speech, &mr::SpeechController::saveFinished);
        key->setProperty("text", QStringLiteral("invalid key"));
        QVERIFY(QMetaObject::invokeMethod(panel, "save"));
        QTRY_COMPARE(saved.size(), 1);
        QVERIFY(!saved.first().first().toBool());
        QVERIFY(key->property("text").toString().isEmpty());
        QVERIFY(form.speech.hasKey());
        QVERIFY(!test->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(test, "clicked"));
        QVERIFY(requested.isEmpty());
        QVERIFY(QMetaObject::invokeMethod(panel, "save"));
        QTRY_COMPARE(saved.size(), 2);
        QVERIFY(saved.last().first().toBool());
        QVERIFY(!test->isEnabled());
        key->setProperty("text", QStringLiteral("replacement"));
        QVERIFY(QMetaObject::invokeMethod(panel, "save"));
        QTRY_COMPARE(saved.size(), 3);
        QVERIFY(saved.last().first().toBool());
        QTRY_VERIFY(test->isEnabled());
    }

    void testWaitsForASuccessfulSave()
    {
        PanelScene form;
        form.open(QStringLiteral("openai"));
        QVERIFY(form.scene.root);
        auto *panel = form.item("Card");
        auto *url = form.item("UrlField");
        auto *model = form.item("ModelField");
        auto *key = form.item("KeyField");
        auto *test = form.item("TestButton");
        QVERIFY(panel && url && model && key && test);
        QSignalSpy requested(&form.speech, &mr::SpeechController::testRequested);
        QSignalSpy saved(&form.speech, &mr::SpeechController::saveFinished);
        url->setProperty("text", QStringLiteral("https://new.example.com/v1"));
        QVERIFY(!test->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(test, "clicked"));
        QVERIFY(requested.isEmpty());
        model->setProperty("text", QStringLiteral("invalid model"));
        key->setProperty("text", QStringLiteral("placeholder"));
        QVERIFY(QMetaObject::invokeMethod(panel, "save"));
        QTRY_COMPARE(saved.size(), 1);
        QVERIFY(!saved.first().first().toBool());
        QVERIFY(!test->isEnabled());
        model->setProperty("text", QStringLiteral("valid-model"));
        key->setProperty("text", QStringLiteral("placeholder"));
        QVERIFY(QMetaObject::invokeMethod(panel, "save"));
        QTRY_COMPARE(saved.size(), 2);
        QVERIFY(saved.last().first().toBool());
        QTRY_VERIFY(test->isEnabled());
        model->setProperty("text", QStringLiteral("other-model"));
        QVERIFY(!test->isEnabled());
        panel->setProperty("voiceId", QStringLiteral("local"));
        QVERIFY(!test->isEnabled());
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(OnlineSpeechPanel)
{
    mrtest::disableCollectorLaunch();
    QStandardPaths::setTestModeEnabled(true);
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    OnlineSpeechPanelTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "OnlineSpeechPanelTests.moc"
