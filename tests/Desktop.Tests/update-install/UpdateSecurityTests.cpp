#include "DesktopTestRunner.h"
#include "LanguageManager.h"
#include "UpdateInstallTestSupport.h"

#include <QSignalSpy>

namespace {

QVariantMap securityStatus(const QString &version = QStringLiteral("9.9.9"),
                           const QString &fix = QStringLiteral("9.9.7"))
{
    auto update = updateStatus(download(QStringLiteral("IDLE"))).toVariantMap();
    update.insert(QStringLiteral("latest_version"), version);
    update.insert(QStringLiteral("security_version"), fix);
    update.insert(QStringLiteral("release_url"), QStringLiteral(
        "https://github.com/Harendotes-Tang/MentorRouletteRecorder/releases/tag/v%1").arg(version));
    return update;
}

class UpdateSecurityTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerShippingQml());
    }

    void securityOverridesOrdinaryDismissalAndDefersByFixAcrossRestart()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto ini = directory.filePath(QStringLiteral("desktop.ini"));
        const auto status = securityStatus();
        const auto fix = status.value(QStringLiteral("security_version")).toString();
        {
            mr::AppSettings settings(ini, nullptr);
            mr::UpdateController controller;
            controller.setSettings(&settings);
            auto ordinary = status;
            ordinary.remove(QStringLiteral("security_version"));
            controller.refreshFromStatus({{"update", ordinary}});
            controller.dismiss();
            QVERIFY(controller.dismissed());
            controller.refreshFromStatus({{"update", status}});
            QVERIFY(controller.securityUpdate());
            QVERIFY(!controller.dismissed());
            const auto before = QDateTime::currentDateTimeUtc();
            controller.dismiss();
            const auto deadline = settings.securityReminderAt(fix);
            QVERIFY(deadline >= before.addSecs(86400));
            QVERIFY(deadline <= QDateTime::currentDateTimeUtc().addSecs(86400));
            QVERIFY(controller.dismissed());
        }
        mr::AppSettings settings(ini, nullptr);
        mr::UpdateController restarted;
        restarted.setSettings(&settings);
        restarted.refreshFromStatus({{"update", securityStatus("9.9.10")}});
        QVERIFY(restarted.dismissed());
        restarted.refreshFromStatus({{"update", securityStatus("9.9.10", "9.9.8")}});
        QVERIFY(!restarted.dismissed());
        restarted.dismiss();
        QVERIFY(restarted.dismissed());
        QCOMPARE(settings.dismissedUpdateVersion(), QStringLiteral("9.9.9"));
        auto installed = status;
        installed.insert(QStringLiteral("update_available"), false);
        restarted.refreshFromStatus({{"update", installed}});
        QVERIFY(!restarted.securityUpdate());
        QVERIFY(restarted.headline().isEmpty());
    }

    void theReminderReturnsWithoutANewStatus()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        mr::AppSettings settings(directory.filePath(QStringLiteral("desktop.ini")), nullptr);
        mr::UpdateController controller;
        controller.setSettings(&settings);
        // Two seconds ahead: the dismissed() check below must come before it on a slow
        // machine too (review R5 L9); QTRY waits up to five for it to return.
        settings.setSecurityReminderAt("9.9.7", QDateTime::currentDateTimeUtc().addMSecs(2000));
        controller.refreshFromStatus({{"update", securityStatus()}});
        QVERIFY(controller.dismissed());
        QSignalSpy changed(&controller, &mr::UpdateController::changed);
        QTRY_VERIFY(!controller.dismissed());
        QVERIFY(!changed.isEmpty());
        QVERIFY(controller.headline().contains(QStringLiteral("安全修复")));
    }

    void disabledChecksSuppressEvenACachedSecurityOffer()
    {
        Scene scene;
        auto disabled = securityStatus();
        disabled.insert(QStringLiteral("enabled"), false);
        scene.open(QJsonObject::fromVariantMap(disabled));
        auto *update = scene.update();
        QTRY_VERIFY(update->available());
        QVERIFY(!update->updateAvailable());
        QVERIFY(!update->securityUpdate());
        QVERIFY(!update->canCheck());
        QVERIFY(!update->canReinstall());
        QVERIFY(update->downloadPhase().isEmpty());
        update->reinstallLatest();
        update->openInstallerDownload();
        update->openReleasePage();
        QVERIFY(scene.opened.isEmpty());
        QVERIFY(scene.backend->sent.isEmpty());
    }

    void disablingChecksWithdrawsTheOfferBeforeTheWriteIsSent()
    {
        Scene scene;
        const auto previous = securityStatus();
        scene.open(QJsonObject::fromVariantMap(previous));
        auto *update = scene.update();
        QTRY_VERIFY(update->securityUpdate());
        scene.app->updateCaptureSetting(QStringLiteral("update_check_enabled"), false);
        QVERIFY(!update->available());
        auto *recording = scene.app->recording();
        Q_EMIT recording->statusSectionsRead({{"update", previous}}, recording->nextStatusSequence());
        recording->observeCapture({{"ffxiv_running", false}});
        update->openInstallerDownload();
        update->startDownload();
        QVERIFY(!update->available());
        QVERIFY(scene.backend->sent.isEmpty());
        QVERIFY(scene.opened.isEmpty());
        scene.backend->update = {{"enabled", false}, {"update_available", false}};
        QTRY_VERIFY(update->available());
        QVERIFY(!update->enabled());
        QVERIFY(!update->updateAvailable());
    }

    void profileDeletionDiscardsOlderStatusCheckAndDownloadReplies()
    {
        Scene scene;
        const auto old = securityStatus();
        scene.open(QJsonObject::fromVariantMap(old));
        auto *update = scene.update();
        QTRY_VERIFY(update->securityUpdate());
        auto *recording = scene.app->recording();
        const auto oldSequence = recording->nextStatusSequence();
        const auto reads = scene.backend->statusReads;
        scene.backend->checkAnswer = scene.backend->update;
        QSignalSpy replies(update, &mr::UpdateController::updateAnswered);
        update->checkNow();
        update->startDownload();
        QVERIFY(update->checking());
        QCOMPARE(scene.backend->sent.size(), 1);
        scene.app->deleteCharacterProfile(42);
        QVERIFY(!update->available());
        QVERIFY(!update->checking());
        update->openReleasePage();
        update->openInstallerDownload();
        QVERIFY(scene.opened.isEmpty());
        scene.backend->update = QJsonObject::fromVariantMap(securityStatus("9.9.8"));
        QTRY_VERIFY(scene.backend->statusReads > reads);
        QTRY_COMPARE(update->latestVersion(), QStringLiteral("9.9.8"));
        QCOMPARE(replies.count(), 0);
        Q_EMIT recording->statusSectionsRead({{"update", old}}, oldSequence);
        recording->observeCapture({{"ffxiv_running", false}});
        QCOMPARE(update->latestVersion(), QStringLiteral("9.9.8"));
        QVERIFY(update->downloadActionEnabled());
        QCOMPARE(scene.backend->sent.size(), 1);
    }

    void aProfileChangeKeepsTheReinstallItsDroppedReplyConfirmed()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath());
        auto ready = Scene::ready(file.path, file.sha256);
        ready.insert(QStringLiteral("update_available"), false);
        scene.open(ready);
        auto *update = scene.update();
        QTRY_VERIFY(update->canReinstall());
        update->reinstallLatest();
        QCOMPARE(scene.backend->countOf(QStringLiteral("StartUpdateDownload")), 1);
        // The answer is set aside with the old eligibility; the consent it confirms is not.
        scene.app->deleteCharacterProfile(42);
        QVERIFY(update->downloadPhase().isEmpty());
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        update->install();
        QTRY_COMPARE(scene.launched.size(), 1);
    }

    void pendingSharedCalibrationChoicePreventsInstall_data()
    {
        QTest::addColumn<QString>("stage");
        QTest::newRow("before-action") << QStringLiteral("ready");
        QTest::newRow("while-verifying") << QStringLiteral("checksum");
        QTest::newRow("at-launch") << QStringLiteral("launch");
    }

    void pendingSharedCalibrationChoicePreventsInstall()
    {
        QFETCH(QString, stage);
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath(), 512LL * 1024);
        scene.open(Scene::ready(file.path, file.sha256));
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        scene.backend->holdPrivacyWrite = true;
        const auto optOut = [&scene] {
            scene.app->updateCaptureSetting("shared_calibration_enabled", false);
        };
        if (stage == "launch") {
            update->setRunProbe([optOut, count = 0]() mutable -> std::optional<bool> {
                if (++count == 2)
                    optOut();
                return false;
            });
            update->install();
            QTRY_VERIFY(scene.backend->heldPrivacyWrite);
        } else {
            if (stage == "checksum") {
                update->install();
                QVERIFY(update->verifyingInstaller());
            }
            optOut();
        }
        QVERIFY(scene.backend->heldPrivacyWrite);
        QVERIFY(!update->downloadActionEnabled());
        update->install();
        QVERIFY(!update->verifyingInstaller());
        QVERIFY(scene.launched.isEmpty());
        QVERIFY(scene.events.isEmpty());
        scene.backend->heldPrivacyWrite->succeed({{"shared_calibration_enabled", false}});
        QVERIFY(update->downloadActionEnabled());
        QVERIFY(scene.launched.isEmpty());
        update->install();
        QTRY_COMPARE(scene.launched.size(), 1);
    }

    void aProfileChangeDuringTheChecksumSaysWhyNothingStarted()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath(), 512LL * 1024);
        scene.open(Scene::ready(file.path, file.sha256));
        auto *update = scene.update();
        update->setHashSliceBytes(4096);
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        update->install();
        QVERIFY(update->verifyingInstaller());
        scene.app->deleteCharacterProfile(42);
        QVERIFY(!update->verifyingInstaller());
        QVERIFY(scene.app->toastMessage().contains(QString::fromUtf8("已停止校验")));
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        QTest::qWait(50);
        QVERIFY(scene.launched.isEmpty());
    }

    void externalProfileChangeStopsTheChecksumOnceTheFreshStatusWithdrawsIt()
    {
        Scene scene;
        const InstallerFile file = writeInstaller(scene.installerPath(), 512LL * 1024);
        scene.open(Scene::ready(file.path, file.sha256));
        auto *update = scene.update();
        update->setHashSliceBytes(4096);
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("ready"));
        auto *recording = scene.app->recording();
        const auto old = scene.backend->update.toVariantMap();
        const auto oldSequence = recording->nextStatusSequence();
        update->install();
        QVERIFY(update->verifyingInstaller());
        scene.backend->update = {{"enabled", true}, {"update_available", false}};
        // stats_invalidated also follows a binding made outside this window. The
        // offer stays until the status read after it decides.
        Q_EMIT scene.backend->liveEvent({{"kind", "stats_invalidated"}});
        QTRY_VERIFY(!update->verifyingInstaller());
        QVERIFY(scene.app->toastMessage().contains(QString::fromUtf8("已停止校验")));
        QVERIFY(update->available());
        QVERIFY(!update->updateAvailable());
        QVERIFY(update->releaseUrl().isEmpty());
        QVERIFY(update->installerUrl().isEmpty());
        // A status sent before the change cannot bring the old offer back.
        Q_EMIT recording->statusSectionsRead({{"update", old}}, oldSequence);
        recording->observeCapture({{"ffxiv_running", false}});
        QVERIFY(!update->updateAvailable());
        QVERIFY(update->installerUrl().isEmpty());
        update->install();
        update->openInstallerDownload();
        QTest::qWait(50);
        QVERIFY(scene.launched.isEmpty());
        QVERIFY(scene.opened.isEmpty());
    }

    void statsInvalidationKeepsTheRepliesInFlight()
    {
        Scene scene;
        scene.open(updateStatus(download(QStringLiteral("IDLE"))));
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("offer"));
        scene.backend->checkAnswer = scene.backend->update;
        scene.backend->startAnswer = updateStatus(download(QStringLiteral("DOWNLOADING"),
            {{QStringLiteral("received_bytes"), 1024}, {QStringLiteral("total_bytes"), 4096}}));
        QSignalSpy replies(update, &mr::UpdateController::updateAnswered);
        update->checkNow();
        update->startDownload();
        QVERIFY(update->checking());
        QCOMPARE(scene.backend->countOf(QStringLiteral("StartUpdateDownload")), 1);
        // A record, a note or an import: what the user asked for is still answered.
        Q_EMIT scene.backend->liveEvent({{"kind", "stats_invalidated"}});
        QVERIFY(update->checking());
        QVERIFY(update->updateAvailable());
        QTRY_COMPARE(replies.count(), 2);
        QVERIFY(!update->checking());
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("downloading"));
        QVERIFY(update->polling());
    }

    // Clicked after stats_invalidated and before the status it asks for: no address is
    // handed to the browser until that status says which version applies.
    void theBrowserWaitsForTheStatusAStatsInvalidationAsksFor()
    {
        Scene scene;
        scene.open(updateStatus(download(QStringLiteral("IDLE"))));
        auto *update = scene.update();
        QTRY_VERIFY(update->updateAvailable());
        scene.backend->holdStatus = true;
        Q_EMIT scene.backend->liveEvent({{"kind", "stats_invalidated"}});
        update->openInstallerDownload();
        update->openReleasePage();
        QVERIFY(scene.opened.isEmpty());
        QVERIFY2(scene.app->toastMessage().contains(QString::fromUtf8("正在确认适用的版本")),
                 qPrintable(scene.app->toastMessage()));
        scene.backend->releaseStatus();
        QTRY_VERIFY(scene.backend->heldStatus.isEmpty());
        update->openInstallerDownload();
        QCOMPARE(scene.opened.size(), 1);
    }

    void anAnswerThatMayPredateStatsInvalidationIsReadAgain()
    {
        Scene scene;
        scene.open(updateStatus(download(QStringLiteral("IDLE"))));
        auto *update = scene.update();
        QTRY_COMPARE(update->downloadPhase(), QStringLiteral("offer"));
        // The check is answered from before a binding made outside this window...
        scene.backend->checkAnswer = scene.backend->update;
        update->checkNow();
        scene.backend->update = {{"enabled", true}, {"update_available", false}};
        // ...and arrives after the event and ahead of the status read it asks for.
        Q_EMIT scene.backend->liveEvent({{"kind", "stats_invalidated"}});
        QTRY_VERIFY(!update->checking());
        QTRY_VERIFY(!update->updateAvailable());
        QVERIFY(update->installerUrl().isEmpty());
        QVERIFY(update->releaseUrl().isEmpty());
        QTest::qWait(50);
        QVERIFY(!update->updateAvailable());
    }

    void manualCheckNamesTheApplicableVersionAndWaitsForConsent()
    {
        Scene scene;
        scene.open({{"enabled", true}, {"update_available", false}});
        auto *update = scene.update();
        QTRY_VERIFY(update->canCheck());
        const auto status = securityStatus();
        scene.backend->checkAnswer = QJsonObject::fromVariantMap(status);
        update->checkNow();
        QTRY_VERIFY(update->securityUpdate());
        QCOMPARE(scene.app->toastMessage(), update->headline());
        QVERIFY(update->headline().contains(QStringLiteral("9.9.9")));
        QVERIFY(update->headline().contains(QStringLiteral("安全修复")));
        QVERIFY(scene.opened.isEmpty());
        QVERIFY(scene.backend->sent.isEmpty());
        QVERIFY(scene.launched.isEmpty());
        update->openReleasePage();
        QCOMPARE(scene.opened, QStringList{status.value(QStringLiteral("release_url")).toString()});
        auto stale = status;
        stale.insert(QStringLiteral("latest_version"), QStringLiteral("9.9.8"));
        update->refreshFromStatus({{"update", stale}});
        QVERIFY(update->installerUrl().isEmpty());
        QVERIFY(update->releaseUrl().isEmpty());
        update->openInstallerDownload();
        QCOMPARE(scene.opened.size(), 1);
    }

    void translatedBannerKeepsItsActionsAndDefersWithoutDownloading()
    {
        mr::LanguageManager language(nullptr);
        language.initialize(QStringLiteral("zh-CN"));
        UpdatePageScene scene;
        scene.backend->setLiveMode(mr::MockBackend::LiveMode::None);
        scene.startApplication();
        QVERIFY(scene.loadPage(QStringLiteral("DashboardPage")));
        language.attachEngine(scene.engine.get());
        QTRY_VERIFY(scene.app->update()->available());
        scene.app->update()->setSettings(nullptr);
        Q_EMIT scene.app->update()->updateAnswered(securityStatus());
        const QMap<QString, QString> words{{"zh-CN", "安全修复"}, {"zh-TW", "安全性修正"},
                                           {"en", "security fix"}, {"ja", "セキュリティ修正"}};
        for (auto it = words.cbegin(); it != words.cend(); ++it) {
            language.setLanguage(it.key());
            QTRY_VERIFY(scene.textOf("updateNoticeHeadline").contains(it.value()));
            QTRY_VERIFY(scene.shows("dismissUpdateButton"));
            QCOMPARE(scene.textOf("dismissUpdateButton"),
                     QCoreApplication::translate("UpdateNotice", "24 小时后提醒"));
            QVERIFY(scene.textOf("dismissUpdateButton").contains(QStringLiteral("24")));
            auto *button = scene.item("dismissUpdateButton");
            QTRY_VERIFY(button->width() > 0 && button->width() <= button->parentItem()->width());
        }
        QVERIFY(scene.press("dismissUpdateButton"));
        QTRY_VERIFY(!scene.shows("updateNotice"));
        QCOMPARE(scene.backend->startUpdateDownloadCount(), 0);
        QVERIFY(scene.opened.isEmpty());
    }

    void settingsShowTheRecommendationBesideTheDownloadControls()
    {
        for (const auto &page : {QStringLiteral("SettingsGeneralTab"), QStringLiteral("SettingsAboutTab")}) {
            UpdatePageScene scene;
            scene.startApplication();
            QVERIFY(scene.loadPage(page));
            QTRY_VERIFY(scene.app->update()->available());
            scene.app->update()->setSettings(nullptr);
            Q_EMIT scene.app->update()->updateAnswered(securityStatus());
            const auto name = page == QStringLiteral("SettingsGeneralTab")
                                  ? QStringLiteral("settingsUpdateSecurityReminder")
                                  : QStringLiteral("aboutSecurityReminder");
            QVERIFY(scene.shows(name));
            QCOMPARE(scene.textOf(name), scene.app->update()->headline());
            QCOMPARE(scene.backend->startUpdateDownloadCount(), 0);
        }
    }
};

} // namespace

MR_DESKTOP_TEST_SUITE(UpdateSecurity)
{
    return runUpdateTests<UpdateSecurityTests>(argc, argv);
}

#include "UpdateSecurityTests.moc"
