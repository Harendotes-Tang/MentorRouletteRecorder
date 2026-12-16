// What AutomaticRecordingController says about a capture: silence and its reasons, the
// Collector's own hints and blockers, and capture errors in words a player can act on.
// The rest of the controller is AutomaticRecordingTests.
#include "DesktopTestRunner.h"
#include "TestCollectorGuard.h"
#include "AutomaticRecordingController.h"
#include "AutomaticRecordingTestSupport.h"
#include "CollectorText.h"
#include "CollectorTextTestSupport.h"
#include <QGuiApplication>
#include <QJsonArray>
#include <QTest>

namespace {
class AutomaticRecordingMessageTests : public QObject
{
    Q_OBJECT
private slots:
    // ---------------------------------------------------------------- silence --
    void observingCalibrationHonorsCaptureSilence_data() {
        QTest::addColumn<QString>("reason");
        QTest::addColumn<QString>("expectedState");
        QTest::newRow("ownership") << QStringLiteral("NO_STREAM_OWNERSHIP") << QStringLiteral("listening_silent");
        QTest::newRow("adapter") << QStringLiteral("NO_PACKETS_ON_ADAPTER") << QStringLiteral("listening_silent");
        QTest::newRow("midstream") << QStringLiteral("MIDSTREAM") << QStringLiteral("blocked");
        QTest::newRow("healthy") << QStringLiteral("NONE") << QStringLiteral("calibrating");
        QTest::newRow("fresh-legacy") << QString() << QStringLiteral("calibrating");
    }
    void observingCalibrationHonorsCaptureSilence() {
        QFETCH(QString, reason);
        QFETCH(QString, expectedState);
        RecordingBackend b;
        b.capture["profile_status"] = "UNSUPPORTED_BUILD";
        b.capture["messages_decoded"] = 0;
        b.capture["decode_errors"] = 0;
        b.capture["uptime_ms"] = 12000;
        if (!reason.isEmpty()) b.capture["silent_reason"] = reason;
        b.capture["calibration"] = QJsonObject{{"state", "OBSERVING"}, {"blockers", QJsonArray()}};
        mr::AutomaticRecordingController c(&b);
        c.refresh();
        QCOMPARE(c.state(), expectedState);
        QCOMPARE(c.calibrating(), expectedState == QLatin1String("calibrating"));
        QCOMPARE(c.silent(), expectedState == QLatin1String("listening_silent"));
        if (expectedState != QLatin1String("calibrating"))
            QVERIFY(!c.message().contains(QStringLiteral("请照常完成随机任务")));

        // 恢复接收后继续原校准，不要求清空进度或重建校准状态。
        b.capture["silent_reason"] = "NONE";
        b.capture["messages_decoded"] = 10;
        c.refresh();
        QCOMPARE(c.state(), QStringLiteral("calibrating"));
        QVERIFY(c.message().contains(QStringLiteral("正在校准当前游戏版本")));
        QVERIFY(!c.blocked());
        QVERIFY(!c.silent());
    }
    // RUNNING + VERIFIED describes configuration, not traffic. Only a decoded
    // message counter is evidence that packets are actually arriving.
    void runningAndVerifiedButDecodingNothingIsNotListening() {
        RecordingBackend b;
        b.capture["messages_decoded"] = 0; b.capture["decode_errors"] = 0;
        b.capture["uptime_ms"] = 600000;
        mr::AutomaticRecordingController c(&b); c.refresh();
        QVERIFY(c.state() != QStringLiteral("listening"));
        QCOMPARE(c.state(), QStringLiteral("listening_silent"));
        QVERIFY(c.message().contains(QStringLiteral("还没有收到可识别的游戏数据")));
        QVERIFY(!c.blocked());
    }
    // A capture that has only just started has measured nothing yet, so silence
    // must not be reported against it.
    void aFreshCaptureIsNotAccusedOfSilence() {
        RecordingBackend b;
        b.capture["messages_decoded"] = 0; b.capture["uptime_ms"] = 12000;
        mr::AutomaticRecordingController c(&b); c.refresh();
        QCOMPARE(c.state(), QStringLiteral("listening"));
    }
    void unmeasuredCountersNeverInventSilence() {
        RecordingBackend b; b.capture["uptime_ms"] = 600000;
        mr::AutomaticRecordingController c(&b); c.refresh();
        QCOMPARE(c.state(), QStringLiteral("listening"));
    }
    void midstreamWithoutAHintUsesOnlyKnownConnectionFacts() {
        RecordingBackend b; b.capture["silent_reason"] = "MIDSTREAM";
        b.capture["messages_decoded"] = 0; b.capture["uptime_ms"] = 4000;
        mr::AutomaticRecordingController c(&b); c.refresh();
        QVERIFY(c.state() != QStringLiteral("listening"));
        QVERIFY(c.message().contains(QStringLiteral("还没有收到可识别的游戏数据")));
        QVERIFY(!c.message().contains(QStringLiteral("重新登录")));
        QVERIFY(c.blocked());
        b.capture["preexisting_connections"] = 2;
        c.refresh();
        QCOMPARE(c.message(), mr::collector_text::chinese(mrtest::textRef("capture.warning.preexisting")));
    }
    void adapterSilenceSendsTheUserToTheAdapterChoice() {
        RecordingBackend b; b.capture["silent_reason"] = "NO_PACKETS_ON_ADAPTER";
        b.capture["messages_decoded"] = 0; b.capture["uptime_ms"] = 4000;
        mr::AutomaticRecordingController c(&b); c.refresh();
        QCOMPARE(c.state(), QStringLiteral("listening_silent"));
        QVERIFY(c.message().contains(QStringLiteral("重新检测网卡")));
        // The Collector's own sentence for this silence names the same button, by its label
        // (audit 2026-12-06, K2-4).
        const QVariantMap ref = mrtest::textRef("capture.hint.no_packets");
        b.capture["hint"] = mr::collector_text::chinese(ref);
        b.capture["hint_ref"] = QJsonObject::fromVariantMap(ref);
        c.refresh();
        QVERIFY2(c.message().contains(QString::fromUtf8("「重新检测网卡」")), qPrintable(c.message()));
    }
    void unknownSilentReasonFallsBackInsteadOfLeakingTheToken() {
        RecordingBackend b; b.capture["silent_reason"] = "SOMETHING_NEW";
        mr::AutomaticRecordingController c(&b); c.refresh();
        QCOMPARE(c.state(), QStringLiteral("listening_silent"));
        QVERIFY(!c.message().contains(QStringLiteral("SOMETHING_NEW")));
        QVERIFY(c.message().contains(QStringLiteral("还没有收到可识别的游戏数据")));
    }
    void theCollectorsOwnHintWinsOverOurWording() {
        RecordingBackend b; b.capture["silent_reason"] = "NO_STREAM_OWNERSHIP";
        b.capture["hint"] = QString::fromUtf8("换一张网卡试试。");
        mr::AutomaticRecordingController c(&b); c.refresh();
        QCOMPARE(c.state(), QStringLiteral("listening_silent"));
        QCOMPARE(c.message(), QString::fromUtf8("换一张网卡试试。"));
    }
    // contracts/collector-texts.md: hint_ref names the hint by key. The message is a
    // recipe, so the same reading shows the language now on screen; without a key,
    // or with one this build does not know, the Collector's Chinese is shown.
    void theCollectorsHintIsShownInTheInterfaceLanguage() {
        const QVariantMap ref = mrtest::textRef("capture.hint.no_packets");
        const QString chinese = mr::collector_text::chinese(ref);
        QVERIFY(!chinese.isEmpty());
        RecordingBackend b; b.capture["silent_reason"] = "NO_STREAM_OWNERSHIP";
        b.capture["hint"] = chinese;
        b.capture["hint_ref"] = QJsonObject::fromVariantMap(ref);
        mr::AutomaticRecordingController c(&b); c.refresh();
        QCOMPARE(c.state(), QStringLiteral("listening_silent"));
        QCOMPARE(c.message(), chinese);
        const int serial = c.messageSerial();
        {
            const mrtest::MarkedLanguage language;
            QCOMPARE(c.message(), mrtest::marked("capture.hint.no_packets", chinese));
            // The next poll says the same thing in the new language: nothing new
            // to say, so a dismissed notice stays dismissed.
            c.refresh();
            QCOMPARE(c.messageSerial(), serial);
            b.capture["hint_ref"] = QJsonObject{{"key", "capture.hint.brand_new"}};
            c.refresh();
            QCOMPARE(c.message(), chinese);
        }
        b.capture.remove("hint_ref");
        c.refresh();
        QCOMPARE(c.message(), chinese);
        // Something else to say moves the serial on.
        b.capture["hint"] = QString::fromUtf8("换一张网卡试试。");
        c.refresh();
        QVERIFY(c.messageSerial() != serial);
    }
    void theFirstBlockerIsShownByItsKey() {
        const QVariantMap first = mrtest::textRef("calibration.blocker.no_login");
        const QVariantMap second = mrtest::textRef("calibration.blocker.finish_duty");
        RecordingBackend b; b.capture["profile_status"] = "UNSUPPORTED_BUILD";
        QJsonObject calibration{{"state", "BLOCKED"},
                                {"blockers", QJsonArray{mr::collector_text::chinese(first),
                                                        mr::collector_text::chinese(second)}},
                                {"blocker_refs", QJsonArray{QJsonObject::fromVariantMap(first),
                                                            QJsonObject::fromVariantMap(second)}},
                                {"events", QJsonArray{}}};
        b.capture["calibration"] = calibration;
        mr::AutomaticRecordingController c(&b); c.refresh();
        QCOMPARE(c.state(), QStringLiteral("calibration_blocked"));
        QVERIFY(c.message().startsWith(mr::collector_text::chinese(first)));
        {
            const mrtest::MarkedLanguage language;
            QVERIFY2(c.message().startsWith(mrtest::marked("calibration.blocker.no_login",
                                                           mr::collector_text::chinese(first))),
                     qPrintable(c.message()));
            QVERIFY(!c.message().contains(QStringLiteral("finish_duty")));
            // A refs list that does not match the blockers is ignored as a whole.
            calibration["blocker_refs"] = QJsonArray{QJsonObject::fromVariantMap(first)};
            b.capture["calibration"] = calibration;
            c.refresh();
            QVERIFY(c.message().startsWith(mr::collector_text::chinese(first)));
        }
    }
    void anExplicitNoneWithTrafficIsGreenAgain() {
        RecordingBackend b; b.capture["silent_reason"] = "NONE";
        b.capture["messages_decoded"] = 128744; b.capture["uptime_ms"] = 600000;
        mr::AutomaticRecordingController c(&b); c.refresh();
        QCOMPARE(c.state(), QStringLiteral("listening"));
        QVERIFY(!c.blocked());
    }
    // An explicit NONE is the Collector's own measurement; the desktop must not
    // override it with the local uptime heuristic.
    void anExplicitNoneOutranksTheLocalHeuristic() {
        RecordingBackend b; b.capture["silent_reason"] = "NONE";
        b.capture["messages_decoded"] = 0; b.capture["uptime_ms"] = 600000;
        mr::AutomaticRecordingController c(&b); c.refresh();
        QCOMPARE(c.state(), QStringLiteral("listening"));
    }
    // 无 jargon: a raw ERR_ code is not something a player can act on.
    void captureErrorsAreNamedInChineseNotAsACode() {
        RecordingBackend b; b.capture["last_error_code"] = "ERR_NPCAP_MISSING";
        mr::AutomaticRecordingController c(&b); c.refresh();
        QVERIFY(c.blocked());
        QVERIFY(c.message().contains(QStringLiteral("Npcap")));
        QVERIFY(!c.message().contains(QStringLiteral("ERR_NPCAP_MISSING")));
    }
    void anUnknownCaptureErrorStillReadsAsChinese() {
        RecordingBackend b; b.capture["last_error_code"] = "ERR_SOMETHING_NEW";
        mr::AutomaticRecordingController c(&b); c.refresh();
        QVERIFY(c.blocked());
        QVERIFY(c.message().startsWith(QStringLiteral("暂时不能自动记录")));
        // The raw token may only trail the sentence, never replace the explanation.
        QVERIFY(c.message().indexOf(QStringLiteral("ERR_SOMETHING_NEW")) > 10);
    }
    // The 2026-11-03 report: a code this build has no wording for, with the
    // Collector's own sentence beside it (last_error_text / last_error_ref,
    // contracts/CHANGELOG.md 2026-11-04). The sentence is the whole explanation,
    // in the interface language; no generic line, no token.
    void anUnknownCaptureErrorReadsTheCollectorsOwnSentence() {
        const QVariantMap ref = mrtest::textRef("capture.start.adapter_undetermined");
        RecordingBackend b; b.capture["last_error_code"] = "ERR_BAD_REQUEST";
        b.capture["last_error_text"] = mr::collector_text::chinese(ref);
        b.capture["last_error_ref"] = QJsonObject::fromVariantMap(ref);
        mr::AutomaticRecordingController c(&b); c.refresh();
        QVERIFY(c.blocked());
        QCOMPARE(c.message(), QString::fromUtf8("暂时不能自动记录。%1 请查看「捕获诊断」。")
                                  .arg(mr::collector_text::render(ref, QString())));
        QVERIFY(!c.message().contains(QStringLiteral("ERR_BAD_REQUEST")));
        QVERIFY(!c.message().contains(QString::fromUtf8("无法识别")));
    }
    void elevatedOodleRefusalsReachRecordingDiagnosticsAndCalibration_data() {
        QTest::addColumn<QString>("key");
        QTest::addColumn<QString>("advice");
        QTest::newRow("executable") << QStringLiteral("capture.oodle.elevated_executable_unrecognised")
                                    << QStringLiteral("普通权限");
        // Review 2026-12-16: a game file that cannot be read just now (a patcher, a second start) says so.
        QTest::newRow("unreadable") << QStringLiteral("capture.oodle.elevated_executable_unreadable")
                                    << QStringLiteral("请稍后重试");
        QTest::newRow("library") << QStringLiteral("capture.oodle.elevated_library_refused")
                                 << QStringLiteral("普通权限");
        QTest::newRow("folder") << QStringLiteral("capture.oodle.elevated_folder_unsafe")
                                << QStringLiteral("普通权限");
    }
    void elevatedOodleRefusalsReachRecordingDiagnosticsAndCalibration() {
        QFETCH(QString, key);
        QFETCH(QString, advice);
        const auto ref = mrtest::textRef(key.toLatin1().constData());
        RecordingBackend b;
        b.capture["state"] = "FAILED";
        b.capture["last_error_code"] = "ERR_INTERNAL";
        b.capture["last_error_text"] = mr::collector_text::chinese(ref);
        b.capture["last_error_ref"] = QJsonObject::fromVariantMap(ref);
        mrtest::MarkedLanguage language;
        mr::AutomaticRecordingController c(&b);
        c.refresh();
        const auto sentence = mr::collector_text::render(ref, QString());
        QVERIFY(sentence.contains(advice));
        QVERIFY(c.blocked());
        QVERIFY(c.message().contains(sentence));
        // CaptureChainModel calls this same invokable for the diagnostic summary.
        QCOMPARE(c.collectorErrorSentence(b.capture.toVariantMap(), QStringLiteral("ERR_INTERNAL")), sentence);
        b.capture["profile_status"] = "UNSUPPORTED_BUILD";
        b.capture["calibration"] = QJsonObject{{"state", "WAITING"}};
        c.refresh();
        QVERIFY(c.calibrating());
        QVERIFY(c.message().contains(sentence));
    }
    void anUnknownInternalFaultDoesNotOverrideTheGenericSentence() {
        RecordingBackend b;
        b.capture["last_error_code"] = "ERR_INTERNAL";
        b.capture["last_error_text"] = QStringLiteral("private detail");
        b.capture["last_error_ref"] = QJsonObject{{"key", "capture.oodle.elevated_future_fault"}};
        mr::AutomaticRecordingController c(&b);
        c.refresh();
        QVERIFY(c.blocked());
        QVERIFY(!c.message().contains(QStringLiteral("private detail")));
    }
    // A code this build words itself keeps that wording, whatever the Collector sent.
    void aKnownCaptureErrorKeepsThisBuildsWording() {
        RecordingBackend b; b.capture["last_error_code"] = "ERR_NPCAP_MISSING";
        b.capture["last_error_text"] = QString::fromUtf8("采集服务的原话。");
        mr::AutomaticRecordingController c(&b); c.refresh();
        QVERIFY(c.message().contains(QStringLiteral("Npcap")));
        QVERIFY(!c.message().contains(QString::fromUtf8("采集服务的原话")));
    }
    // A sentence without a reference - worded outside the catalogue, or changed by
    // the Collector's scrubber - is shown as the Collector's own Chinese.
    void aSentenceWithoutAReferenceIsShownAsSent() {
        RecordingBackend b; b.capture["last_error_code"] = "ERR_SOMETHING_NEW";
        b.capture["last_error_text"] = QString::fromUtf8("采集源未能释放，已阻止再次采集。");
        b.capture["last_error_ref"] = QJsonValue(QJsonValue::Null);
        mr::AutomaticRecordingController c(&b); c.refresh();
        QCOMPARE(c.message(), QString::fromUtf8("暂时不能自动记录。采集源未能释放，已阻止再次采集。 请查看「捕获诊断」。"));
    }
    // While calibration waits for the game, the Collector's sentence stands as a
    // sentence of its own instead of inside the bracket the generic line used.
    void theCalibratingStateSaysTheCollectorsSentenceToo() {
        const QVariantMap ref = mrtest::textRef("capture.start.adapter_undetermined");
        RecordingBackend b; b.capture["profile_status"] = "UNSUPPORTED_BUILD"; b.capture["state"] = "STOPPED";
        b.capture["calibration"] = QJsonObject{{"state", "WAITING"}};
        b.capture["last_error_code"] = "ERR_BAD_REQUEST";
        b.capture["last_error_text"] = mr::collector_text::chinese(ref);
        b.capture["last_error_ref"] = QJsonObject::fromVariantMap(ref);
        mr::AutomaticRecordingController c(&b); c.refresh();
        QCOMPARE(c.state(), QStringLiteral("calibrating"));
        QVERIFY(c.message().startsWith(QStringLiteral("当前游戏版本需要校准。")));
        QVERIFY2(c.message().contains(mr::collector_text::render(ref, QString())), qPrintable(c.message()));
        QVERIFY(!c.message().contains(QString::fromUtf8("无法识别")));
        QVERIFY(!c.message().contains(QStringLiteral("ERR_")));
    }
};
} // namespace
MR_DESKTOP_TEST_SUITE(AutomaticRecordingMessage)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QGuiApplication app(argc, argv);
    AutomaticRecordingMessageTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "AutomaticRecordingMessageTests.moc"
