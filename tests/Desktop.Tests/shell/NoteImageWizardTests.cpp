// ---------------------------------------------------------------------------
// 备注图片 in the wizard, on top of the store (NoteImageStoreTests.cpp):
// images are staged in the dialog, applied only on 保存, and an image-only
// save neither asks the Collector for anything nor writes a revision.
// ---------------------------------------------------------------------------

#include "DesktopTestRunner.h"
#include "EditRunDialogFixture.h"
#include "FileTestSupport.h"
#include "NoteImageStoreFixture.h"
#include "QmlComponentTestSupport.h"
#include "TestCollectorGuard.h"
#include "NoteImageStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QQuickItem>
#include <QQuickStyle>
#include <QSignalSpy>
#include <QTest>
#include <QVariantList>
#include <QVariantMap>
#ifdef Q_OS_WIN
#include <QScopeGuard>
#include <qt_windows.h>
#endif

namespace {

using mrtest::qmlList;

/// The store comes first, so it outlives the dialog that shows its images.
struct ImageFiles {
    StoreFixture files;
};

/// The wizard, with NoteImages pointed at a temp root.
// NOLINTNEXTLINE(misc-multiple-inheritance): base-from-member, so the store is built before and destroyed after the dialog.
struct DialogFixture : ImageFiles, EditRunDialogFixture {
    DialogFixture() { imageStore = &files.store; }

    static QVariantMap run()
    {
        return {
            {QStringLiteral("run_id"), kRunId()},
            {QStringLiteral("revision"), 1},
            {QStringLiteral("matched_at_utc"), QStringLiteral("2026-09-04T12:39:05.125Z")},
            {QStringLiteral("entered_at_utc"), QStringLiteral("2026-09-04T12:41:00.000Z")},
            {QStringLiteral("ended_at_utc"), QStringLiteral("2026-09-04T12:59:40.422Z")},
            // Every key collectFields() emits, so an untouched form is no correction.
            {QStringLiteral("content_id"), 70},
            {QStringLiteral("territory_id"), QVariant::fromValue(nullptr)},
            {QStringLiteral("duty_name"), QString::fromUtf8("伊库拉尔堡垒")},
            {QStringLiteral("job_id"), 19},
            {QStringLiteral("job_name"), QString::fromUtf8("骑士")},
            {QStringLiteral("role"), QStringLiteral("UNKNOWN")},
            {QStringLiteral("result"), QStringLiteral("COMPLETED")},
            {QStringLiteral("contributes_to_goal"), true},
            {QStringLiteral("note"), QString()},
        };
    }

    bool openForRun() const { return EditRunDialogFixture::openForRun(run()); }

    bool stage(const QString &path) const
    {
        QVariant staged;
        if (!QMetaObject::invokeMethod(dialog(), "stageNoteImage", Q_RETURN_ARG(QVariant, staged),
                                       Q_ARG(QVariant, QVariant(path))))
            return false;
        return staged.toBool();
    }

    bool submit() const { return QMetaObject::invokeMethod(dialog(), "submit"); }

    QVariantList rows() const { return qmlList(dialog()->property("noteImageRows")); }

    int readyThumbnails() const
    {
        const auto *flow = item(QStringLiteral("noteImageFlow"));
        if (!flow)
            return 0;
        int ready = 0;
        const auto children = flow->childItems();
        for (const auto *thumb : children) {
            if (thumb->objectName() != QLatin1String("noteImageThumb"))
                continue;
            const auto parts = thumb->childItems();
            for (const auto *part : parts) {
                if (part->property("status").toInt() == 1 /* Image.Ready */)
                    ++ready;
            }
        }
        return ready;
    }
};

} // namespace

namespace {
class NoteImageWizardTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(mrtest::registerSourceQml({"components", "dialogs"}));
    }

    // ------------------------------------------------------------ 向导 --

    void theWizardFollowsChangesMadeElsewhereWhileOpen()
    {
        DialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        const QString first = fixture.files.picture(QStringLiteral("one.png"));
        const QString second = fixture.files.picture(QStringLiteral("two.png"), Qt::blue);
        QVERIFY(fixture.files.store.commit(kRunId(), {first, second}, {}).value(QStringLiteral("ok")).toBool());
        QVERIFY(fixture.openForRun());
        auto *dialog = fixture.dialog();
        QCOMPARE(fixture.rows().size(), 2);

        // The 心得 dialog, popping up over the wizard, removes one: the wizard
        // stops showing it.
        const QString goneOne = fixture.rows().at(0).toMap().value(QStringLiteral("path")).toString();
        const QString goneTwo = fixture.rows().at(1).toMap().value(QStringLiteral("path")).toString();
        // QML reads uncached thumbnails asynchronously. On Windows the reader
        // may still hold the file when the model already contains both rows.
        QTRY_COMPARE(fixture.readyThumbnails(), 2);
        const auto removal = fixture.files.store.removeOne(kRunId(), goneOne);
        QVERIFY2(removal.value(QStringLiteral("ok")).toBool(),
                 qPrintable(removal.value(QStringLiteral("error")).toString()));
        QCOMPARE(fixture.rows().size(), 1);
        QVERIFY(!dialog->property("imagesDirty").toBool());

        // A removal queued in the wizard whose file is then deleted elsewhere is
        // no longer a change to save.
        QTRY_COMPARE(fixture.readyThumbnails(), 1);
        QVERIFY(QMetaObject::invokeMethod(dialog, "unstageNoteImage",
                                          Q_ARG(QVariant, QVariant(fixture.rows().constFirst().toMap()))));
        QVERIFY(dialog->property("imagesDirty").toBool());
        QVERIFY(fixture.files.store.removeOne(kRunId(), goneTwo).value(QStringLiteral("ok")).toBool());
        QVERIFY(fixture.rows().isEmpty());
        QVERIFY(!dialog->property("imagesDirty").toBool());

        // Added elsewhere: shown here too, as an existing image, not a pending one.
        QVERIFY(fixture.files.store.addFile(kRunId(), first).value(QStringLiteral("ok")).toBool());
        QCOMPARE(fixture.rows().size(), 1);
        QVERIFY(!fixture.rows().constFirst().toMap().value(QStringLiteral("pending")).toBool());

        // A closed dialog does not follow; reopening reads the folder afresh anyway.
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QVERIFY(fixture.files.store.addFile(kRunId(), second).value(QStringLiteral("ok")).toBool());
        QCOMPARE(fixture.rows().size(), 1);
        QVERIFY(fixture.openForRun());
        QCOMPARE(fixture.rows().size(), 2);
    }

    void aCopyThatFailsMidSaveKeepsEveryStagedImageInTheWizard()
    {
        DialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(fixture.openForRun());
        auto *dialog = fixture.dialog();
        const QString first = fixture.files.picture(QStringLiteral("one.png"));
        const QString second = fixture.files.picture(QStringLiteral("two.png"), Qt::blue);
        QVERIFY(fixture.stage(first));
        QVERIFY(fixture.stage(second));

        int copies = 0;
        fixture.files.store.setCopyFunctionForTesting([&copies](const QString &source, const QString &target) {
            return ++copies == 1 && QFile::copy(source, target);
        });
        QVERIFY(fixture.submit());
        QVERIFY(dialog->property("visible").toBool());
        QCOMPARE(dialog->property("errorCode").toString(), QStringLiteral("ERR_NOTE_IMAGE"));
        // Both are still staged: the first was rolled back, not saved.
        QCOMPARE(fixture.rows().size(), 2);
        QVERIFY(fixture.rows().at(0).toMap().value(QStringLiteral("pending")).toBool());
        QVERIFY(fixture.rows().at(1).toMap().value(QStringLiteral("pending")).toBool());
        QVERIFY(fixture.files.store.imagesFor(kRunId()).isEmpty());

        // Once the disk cooperates, 保存 again writes both.
        fixture.files.store.setCopyFunctionForTesting({});
        QVERIFY(fixture.submit());
        QVERIFY(!dialog->property("visible").toBool());
        QCOMPARE(fixture.files.store.imagesFor(kRunId()).size(), 2);
    }

    void wizardStagesImagesAndAppliesThemOnlyOnSave()
    {
        DialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(fixture.openForRun());
        auto *dialog = fixture.dialog();
        QSignalSpy corrections(dialog, SIGNAL(correctRequested(QVariant,QString)));
        QSignalSpy creations(dialog, SIGNAL(createRequested(QVariant,QString)));

        // Nothing yet: the save button is off as for any unchanged correction.
        QVERIFY(!dialog->property("imagesDirty").toBool());
        QVERIFY(fixture.rows().isEmpty());
        QVERIFY(QMetaObject::invokeMethod(dialog, "goToStep", Q_ARG(QVariant, QVariant(3))));
        QTRY_VERIFY(fixture.item(QStringLiteral("saveRunButton")));
        QVERIFY(!fixture.item(QStringLiteral("saveRunButton"))->isEnabled());
        QVERIFY(fixture.item(QStringLiteral("noteImageStrip")));

        // A refusal shows in the banner and stages nothing.
        const QString fake = QDir(fixture.files.pictures.path()).absoluteFilePath(QStringLiteral("bad.png"));
        QVERIFY(mrtest::writeFile(fake, "nope"));
        QVERIFY(!fixture.stage(fake));
        QCOMPARE(dialog->property("errorCode").toString(), QStringLiteral("ERR_NOTE_IMAGE"));
        QVERIFY(!dialog->property("errorText").toString().isEmpty());
        QVERIFY(!dialog->property("imagesDirty").toBool());

        // Two real ones, one staged twice: staged once, shown as 待保存, nothing copied.
        const QString first = fixture.files.picture(QStringLiteral("one.png"));
        const QString second = fixture.files.picture(QStringLiteral("two.png"), Qt::blue);
        QVERIFY(fixture.stage(first));
        QVERIFY(fixture.stage(first));
        QVERIFY(fixture.stage(second));
        QVERIFY(dialog->property("errorText").toString().isEmpty());
        QVERIFY(dialog->property("imagesDirty").toBool());
        QCOMPARE(fixture.rows().size(), 2);
        QVERIFY(fixture.rows().constFirst().toMap().value(QStringLiteral("pending")).toBool());
        QVERIFY(!QDir(fixture.files.runDir()).exists());
        QTRY_VERIFY(fixture.item(QStringLiteral("saveRunButton"))->isEnabled());

        // 取消 throws the staging away.
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QVERIFY(fixture.openForRun());
        QVERIFY(!dialog->property("imagesDirty").toBool());
        QVERIFY(!QDir(fixture.files.runDir()).exists());

        // 保存 with images only: no correction, no creation, the files land, the dialog closes.
        QVERIFY(fixture.stage(first));
        QVERIFY(fixture.stage(second));
        QVERIFY2(dialog->property("imagesDirty").toBool(),
                 qPrintable(QStringLiteral("pending=%1 existing=%2 rows=%3 savedRunId=%4 editMode=%5")
                                .arg(qmlList(dialog->property("pendingImageAdds")).size())
                                .arg(qmlList(dialog->property("existingImages")).size())
                                .arg(fixture.rows().size())
                                .arg(dialog->property("savedRunId").toString(),
                                     dialog->property("editMode").toString())));
        QVERIFY(fixture.submit());
        QCOMPARE(corrections.count(), 0);
        QCOMPARE(creations.count(), 0);
        QVERIFY2(!dialog->property("visible").toBool(),
                 qPrintable(QStringLiteral("errorCode=%1 submitting=%2 pending=%3 stored=%4 dirty=%5")
                                .arg(dialog->property("errorCode").toString(),
                                     dialog->property("submitting").toString())
                                .arg(qmlList(dialog->property("pendingImageAdds")).size())
                                .arg(fixture.files.store.imagesFor(kRunId()).size())
                                .arg(dialog->property("imagesDirty").toString())));
        QCOMPARE(fixture.files.store.imagesFor(kRunId()).size(), 2);
        QVERIFY(!dialog->property("imagesDirty").toBool());
        QCOMPARE(fixture.controller.toastMessage(), QString::fromUtf8("已添加 2 张图片"));

        // Reopened: the two are existing images now; removing one and saving deletes it.
        QVERIFY(fixture.openForRun());
        QCOMPARE(fixture.rows().size(), 2);
        QVERIFY(!fixture.rows().constFirst().toMap().value(QStringLiteral("pending")).toBool());
        const QVariantMap doomed = fixture.rows().constFirst().toMap();
        QVERIFY(QMetaObject::invokeMethod(dialog, "unstageNoteImage", Q_ARG(QVariant, QVariant(doomed))));
        QCOMPARE(fixture.rows().size(), 1);
        QVERIFY(dialog->property("imagesDirty").toBool());
        QVERIFY(fixture.submit());
        QCOMPARE(corrections.count(), 0);
        QVERIFY(!dialog->property("visible").toBool());
        QVERIFY(!QFileInfo::exists(doomed.value(QStringLiteral("path")).toString()));
        QCOMPARE(fixture.files.store.imagesFor(kRunId()).size(), 1);
    }

    // 审查 OL-3：记录照采集服务存的样子（职能 TANK、整分钟的时间），玩家只加了一张图，
    // 中途点过一下进本时间框又离开。此前离开时间框把 HH:mm:00 写成 HH:mm，再加上表单里
    // 总与记录不同的 role，保存发出一条空修正，被拒为 ERR_NO_CHANGES，图片始终没存上。
    void anImageOnlySaveSurvivesLeavingATimeField()
    {
        DialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVariantMap value = DialogFixture::run();
        value.insert(QStringLiteral("role"), QStringLiteral("TANK"));
        value.insert(QStringLiteral("ended_at_utc"), QStringLiteral("2026-09-04T12:59:00.000Z"));
        value.insert(QStringLiteral("duration_ms"), 1080000);
        auto *dialog = fixture.dialog();
        QVERIFY(QMetaObject::invokeMethod(dialog, "openForRun", Q_ARG(QVariant, QVariant(value))));
        QVERIFY(QMetaObject::invokeMethod(dialog, "goToStep", Q_ARG(QVariant, QVariant(3))));
        QSignalSpy corrections(dialog, SIGNAL(correctRequested(QVariant,QString)));

        QVERIFY(fixture.stage(fixture.files.picture(QStringLiteral("shot.png"))));
        // What leaving the field does (TimeField.onEditingFinished).
        for (const char *name : {"enteredTimeField", "endedTimeField"}) {
            QQuickItem *field = fixture.item(QString::fromLatin1(name));
            QVERIFY2(field, name);
            QVERIFY(QMetaObject::invokeMethod(field, "canonicalize"));
        }
        QVERIFY(fixture.submit());
        QCOMPARE(corrections.count(), 0);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(fixture.files.store.imagesFor(kRunId()).size(), 1);
    }

    void imagesFollowARecordCorrectionAndAreNeverPartOfIt()
    {
        DialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        QVERIFY(fixture.openForRun());
        auto *dialog = fixture.dialog();

        const QString shot = fixture.files.picture(QStringLiteral("shot.png"));
        QVERIFY(fixture.stage(shot));
        dialog->setProperty("noteText", QString::fromUtf8("第一次带新人"));
        const QVariantMap changes = fixture.submitCorrection();

        // The correction carries the note and nothing about the image; the file
        // waits for the Collector's answer.
        QVERIFY(!changes.isEmpty());
        QCOMPARE(changes.value(QStringLiteral("note")).toString(), QString::fromUtf8("第一次带新人"));
        QVERIFY(!changes.contains(QStringLiteral("note_images")));
        QVERIFY(!changes.contains(QStringLiteral("images")));
        QVERIFY(dialog->property("submitting").toBool());
        QVERIFY(!QDir(fixture.files.runDir()).exists());

        // Someone else's reply is not ours: still waiting, still nothing copied.
        QVariant accepted;
        QVERIFY(QMetaObject::invokeMethod(dialog, "acceptSubmission", Q_RETURN_ARG(QVariant, accepted),
                                          Q_ARG(QVariant, QVariant(QStringLiteral("run-other")))));
        QVERIFY(!accepted.toBool());
        QVERIFY(!QDir(fixture.files.runDir()).exists());

        // Ours: the image is applied to that run and the dialog closes.
        QVERIFY(QMetaObject::invokeMethod(dialog, "acceptSubmission", Q_RETURN_ARG(QVariant, accepted),
                                          Q_ARG(QVariant, QVariant(kRunId()))));
        QVERIFY(accepted.toBool());
        QVERIFY(!dialog->property("visible").toBool());
        QCOMPARE(fixture.files.store.imagesFor(kRunId()).size(), 1);
        QVERIFY(!dialog->property("imagesDirty").toBool());
    }

    void aNewRecordGetsItsImagesUnderTheIdTheCollectorIssued()
    {
        DialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto *dialog = fixture.dialog();
        QVERIFY(QMetaObject::invokeMethod(dialog, "openForCreate"));
        QSignalSpy creations(dialog, SIGNAL(createRequested(QVariant,QString)));

        const QString shot = fixture.files.picture(QStringLiteral("shot.png"));
        QVERIFY(fixture.stage(shot));
        dialog->setProperty("matchedTime", QStringLiteral("20:00"));
        dialog->setProperty("enteredTime", QStringLiteral("20:05"));
        dialog->setProperty("endedTime", QStringLiteral("20:30"));
        QVERIFY(fixture.submit());
        QCOMPARE(creations.count(), 1);
        QVERIFY(!QDir(fixture.files.runDir()).exists());

        // The Collector names the new run; the folder takes that name.
        QVariant accepted;
        QVERIFY(QMetaObject::invokeMethod(dialog, "acceptSubmission", Q_RETURN_ARG(QVariant, accepted),
                                          Q_ARG(QVariant, QVariant(kRunId()))));
        QVERIFY(accepted.toBool());
        QVERIFY(!dialog->property("visible").toBool());
        QCOMPARE(fixture.files.store.imagesFor(kRunId()).size(), 1);
    }

#ifdef Q_OS_WIN
    void createdRunShowsTheLockedCopyAndRetriesOnlyTheMissingImage()
    {
        DialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto *dialog = fixture.dialog();
        QVERIFY(QMetaObject::invokeMethod(dialog, "openForCreate"));
        QSignalSpy creations(dialog, SIGNAL(createRequested(QVariant,QString)));
        const QString first = fixture.files.picture(QStringLiteral("one.png"));
        const QString second = fixture.files.picture(QStringLiteral("two.png"), Qt::blue);
        QVERIFY(fixture.stage(first));
        QVERIFY(fixture.stage(second));
        dialog->setProperty("matchedTime", QStringLiteral("20:00"));
        dialog->setProperty("enteredTime", QStringLiteral("20:05"));
        dialog->setProperty("endedTime", QStringLiteral("20:30"));
        QVERIFY(fixture.submit());
        QCOMPARE(creations.count(), 1);

        HANDLE lock = INVALID_HANDLE_VALUE;
        const auto release = qScopeGuard([&] { if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock); });
        fixture.files.store.setCopyFunctionForTesting([&](const QString &source, const QString &target) {
            if (source != first || !QFile::copy(source, target))
                return false;
            lock = CreateFileW(reinterpret_cast<LPCWSTR>(target.utf16()), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            return true;
        });
        QVERIFY(QMetaObject::invokeMethod(dialog, "acceptSubmission", Q_ARG(QVariant, QVariant(kRunId()))));
        QVERIFY(lock != INVALID_HANDLE_VALUE);
        QCOMPARE(dialog->property("savedRunId").toString(), kRunId());
        QCOMPARE(fixture.rows().size(), 2);
        QCOMPARE(qmlList(dialog->property("existingImages")).size(), 1);
        const auto pending = qmlList(dialog->property("pendingImageAdds"));
        QCOMPARE(pending.size(), 1);
        QCOMPARE(mrtest::qmlMap(pending.first()).value(QStringLiteral("path")).toString(), second);

        fixture.files.store.setCopyFunctionForTesting({});
        QVERIFY(fixture.submit());
        QCOMPARE(creations.count(), 1);
        QCOMPARE(fixture.files.store.imagesFor(kRunId()).size(), 2);
    }
#endif

    void aFailedImageSaveKeepsTheDialogOpenWithoutResendingTheRecord_data()
    {
        QTest::addColumn<bool>("editing");
        QTest::newRow("create") << false;
        QTest::newRow("correct") << true;
    }

    void aFailedImageSaveKeepsTheDialogOpenWithoutResendingTheRecord()
    {
        QFETCH(bool, editing);
        DialogFixture fixture;
        QVERIFY2(fixture.create(), qPrintable(fixture.errors));
        auto *dialog = fixture.dialog();
        if (editing)
            QVERIFY(fixture.openForRun());
        else
            QVERIFY(QMetaObject::invokeMethod(dialog, "openForCreate"));
        QSignalSpy creations(dialog, SIGNAL(createRequested(QVariant,QString)));
        QSignalSpy corrections(dialog, SIGNAL(correctRequested(QVariant,QString)));

        const QString shot = fixture.files.picture(QStringLiteral("shot.png"));
        QVERIFY(fixture.stage(shot));
        dialog->setProperty("matchedTime", QStringLiteral("20:00"));
        dialog->setProperty("enteredTime", QStringLiteral("20:05"));
        dialog->setProperty("endedTime", QStringLiteral("20:30"));
        QVERIFY(fixture.submit());
        QCOMPARE(creations.count() + corrections.count(), 1);

        // The source vanished between choosing it and the Collector's answer.
        QVERIFY(QFile::remove(shot));
        QVariant accepted;
        QVERIFY(QMetaObject::invokeMethod(dialog, "acceptSubmission", Q_RETURN_ARG(QVariant, accepted),
                                          Q_ARG(QVariant, QVariant(kRunId()))));
        QVERIFY(accepted.toBool());
        QVERIFY(dialog->property("visible").toBool());
        QCOMPARE(dialog->property("errorCode").toString(), QStringLiteral("ERR_NOTE_IMAGE"));
        QCOMPARE(dialog->property("savedRunId").toString(), kRunId());
        QVERIFY(dialog->property("imagesDirty").toBool());
        for (const char *name : {"wizardStep1", "wizardStep2", "matchedDateField",
                                 "matchedTimeField", "enteredTimeField", "endedTimeField",
                                 "reasonField", "noteField", "prevStepButton"}) {
            const auto *field = dialog->findChild<QObject *>(QLatin1String(name));
            QVERIFY2(field, name);
            QVERIFY2(!field->property("enabled").toBool(), name);
        }
        const auto *strip = dialog->findChild<QObject *>(QStringLiteral("noteImageStrip"));
        QVERIFY(strip && strip->property("enabled").toBool());
        QVERIFY(strip->property("editable").toBool());
        auto *save = dialog->findChild<QObject *>(QStringLiteral("saveRunButton"));
        QVERIFY(save && save->property("enabled").toBool());
        QCOMPARE(save->property("text").toString(), QString::fromUtf8("重试图片"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "prevStep"));
        QCOMPARE(dialog->property("currentStep").toInt(), 3);

        // A second 保存 must not create the record again; dropping the image
        // and saving once more just closes the dialog.
        QVERIFY(fixture.submit());
        QCOMPARE(creations.count() + corrections.count(), 1);
        QVERIFY(dialog->property("visible").toBool());
        const QVariantMap pending = fixture.rows().constFirst().toMap();
        QVERIFY(QMetaObject::invokeMethod(dialog, "unstageNoteImage", Q_ARG(QVariant, QVariant(pending))));
        QVERIFY(!dialog->property("imagesDirty").toBool());
        QVERIFY(save->property("enabled").toBool());
        QVERIFY(fixture.submit());
        QCOMPARE(creations.count() + corrections.count(), 1);
        QVERIFY(!dialog->property("visible").toBool());
        QVERIFY(dialog->property("savedRunId").toString().isEmpty());
        QVERIFY(QMetaObject::invokeMethod(dialog, "openForCreate"));
        QVERIFY(dialog->findChild<QObject *>(QStringLiteral("noteField"))->property("enabled").toBool());
    }
};
} // namespace

MR_DESKTOP_TEST_SUITE(NoteImageWizard)
{
    // Never run against the user's own Collector, database or serve lease - see
    // TestCollectorGuard.h. Must precede any construction.
    mrtest::disableCollectorLaunch();
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QGuiApplication app(argc, argv);
    NoteImageWizardTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "NoteImageWizardTests.moc"
