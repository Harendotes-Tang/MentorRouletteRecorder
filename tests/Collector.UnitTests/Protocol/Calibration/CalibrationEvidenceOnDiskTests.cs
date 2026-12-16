using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.StateMachine;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Pipeline;
using MentorRecorder.Collector.Protocol.Profiles;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The calibration evidence the live pipeline keeps on disk: it survives a restart, a discard deletes it or fails
/// without discarding anything, and the periodic save neither holds up delivery nor overwrites the final snapshot.
/// The rest of calibration in the pipeline is in <see cref="CalibrationPipelineTests"/>, whose fixture this copies.
/// </summary>
public sealed class CalibrationEvidenceOnDiskTests : IDisposable
{
    private const string Build = "2026.09.01.0000.0000";
    private readonly TempDirectory _localRoot = TempDirectory.Reserve();

    public void Dispose() => _localRoot.Dispose();

    private static ProfileSelection NoProfile(GameProcessDetection game) => new(
        ProfileCompatibilityStatus.Unsupported, ProfileBinding.FailClosed, null, game.Region, game.GameBuild,
        ProfileSelector.NoProfileMatchesReason);

    private static GameProcessDetection NewBuild =>
        GameProcessDetection.NotRunning with { Region = Region.Cn, GameBuild = Build };

    /// <summary>Calibration services over the test's local root.</summary>
    /// <param name="template">
    /// Template to calibrate from; <see cref="CalibrationObserverTests.Template"/> by default.
    /// </param>
    private CalibrationServices Services(CalibrationTemplate? template = null)
    {
        var selected = template ?? CalibrationObserverTests.Template();
        return new(
            _ => selected,
            () =>
            {
                var selector = new ProfileSelector(ProfileCatalog.LoadMerged(null, _localRoot.Path));
                return game => selector.Select(game.Region, game.GameBuild);
            },
            (draft, chosen, build, now) => LocalProfileWriter.Prepare(draft, chosen, build, now, _localRoot.Path));
    }

    private static LiveProtocolPipeline Pipeline(TestDatabase db, CalibrationServices services) =>
        new(db.Database, db.Clock, new LiveEventBus(db.Clock), NoProfile, null, services);

    /// <summary>A pipeline refreshed for the new build, with a capture session started on it.</summary>
    private static LiveProtocolPipeline Started(TestDatabase db, CalibrationServices services, out string sessionId)
    {
        var pipeline = Pipeline(db, services);
        pipeline.Refresh(NewBuild);
        sessionId = db.OpenCaptureSession(Region.Cn, Build);
        pipeline.OnCaptureStarted(sessionId);
        return pipeline;
    }

    private static void Feed(LiveProtocolPipeline pipeline, string sessionId, IEnumerable<DecodedMessage> traffic)
    {
        foreach (var message in traffic)
        {
            pipeline.Accept(message with { CaptureSessionId = sessionId });
        }
    }

    /// <summary>
    /// Evidence must outlive the process. Installing a new version, or simply restarting the
    /// software, keeps what the observer has already learned instead of costing the player
    /// another evening of play.
    /// </summary>
    [Fact]
    public void EvidenceSurvivesARestartOfTheCollector()
    {
        using var db = new TestDatabase();
        var evidenceRoot = _localRoot.Combine("evidence");
        var services = Services().WithEvidenceIn(evidenceRoot);

        var first = Started(db, services, out var sessionId);
        Feed(first, sessionId, CalibrationObserverTests.Session1());
        var before = first.CalibrationStatus();
        Assert.Equal(CalibrationState.Ready, before.State);
        // An ordinary quit stops the capture, which is when the evidence is written.
        first.OnCaptureStopped(sessionId, CaptureEndReason.UserStop);

        // A brand new process, pointed at the same data directory.
        var second = Started(db, services, out _);
        var after = second.CalibrationStatus();

        Assert.Equal(CalibrationState.Ready, after.State);
        Assert.Equal(
            before.Events.Select(item => (item.Kind, item.Label)),
            after.Events.Select(item => (item.Kind, item.Label)));
    }

    /// <summary>
    /// 清空校准进度 must forget the evidence on disk as well as the evidence in memory; a file that
    /// hands it all back on the next launch would contradict the button.
    /// </summary>
    [Fact]
    public void DiscardingAlsoForgetsTheEvidenceOnDisk()
    {
        using var db = new TestDatabase();
        var evidenceRoot = _localRoot.Combine("evidence");
        var services = Services().WithEvidenceIn(evidenceRoot);

        var first = Started(db, services, out var sessionId);
        Feed(first, sessionId, CalibrationObserverTests.Session1());
        first.OnCaptureStopped(sessionId, CaptureEndReason.UserStop);

        var second = Started(db, services, out var secondSession);
        second.DiscardCalibration();
        second.OnCaptureStopped(secondSession, CaptureEndReason.UserStop);

        var third = Started(db, services, out _);

        Assert.Equal(CalibrationState.Observing, third.CalibrationStatus().State);
        Assert.Empty(third.CalibrationStatus().Events);
    }

    /// <summary>
    /// Audit 2026-11-20, C-2 (= 2026-11-10 C-1). Another program held the evidence file open when the
    /// player pressed 清空校准进度: the delete failed unseen, the fresh observer's saves were all refused
    /// as poorer than the old file, and the next start brought the cleared evidence back. A delete that
    /// fails now fails the request, and nothing is discarded; once the file is free the same press works.
    /// </summary>
    [Fact]
    public void ADiscardThatCannotDeleteTheEvidenceFailsAndDiscardsNothing()
    {
        using var db = new TestDatabase();
        var evidenceRoot = _localRoot.Combine("evidence");
        var services = Services().WithEvidenceIn(evidenceRoot);
        var pipeline = Started(db, services, out var sessionId);
        Feed(pipeline, sessionId, CalibrationObserverTests.Session1());
        pipeline.OnCaptureStopped(sessionId, CaptureEndReason.UserStop);
        var before = pipeline.CalibrationStatus();
        Assert.NotEmpty(before.Events);
        var path = Path.Combine(evidenceRoot, CalibrationEvidenceStore.FileNameFor(Region.Cn, Build));
        Assert.True(File.Exists(path));

        using (new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read))
        {
            var refused = Assert.Throws<CollectorException>(() => pipeline.DiscardCalibration());
            Assert.Equal(ErrorCodes.CalibrationNotReady, refused.Code);
            Assert.Equal("calibration.discard.evidence_busy", refused.Text?.Key);
            Assert.Equal(before.State, pipeline.CalibrationStatus().State);
            Assert.Equal(before.Events.Count, pipeline.CalibrationStatus().Events.Count);
        }

        Assert.True(File.Exists(path));
        pipeline.DiscardCalibration();

        var next = Started(db, services, out _);
        Assert.Equal(CalibrationState.Observing, next.CalibrationStatus().State);
        Assert.Empty(next.CalibrationStatus().Events);
    }

    /// <summary>
    /// The two-minute evidence save must leave both the delivery thread and the pipeline lock
    /// alone. Serialising a whole snapshot and moving the file takes real time. Done on the
    /// delivery thread it stalls delivery itself, and the queue feeding it is bounded, so the
    /// session drops the very messages calibration needs; done under the lock it also stalls
    /// every IPC status read. Both stalls hit exactly while calibration needed the traffic
    /// most (2026-09-21 full-audit finding 7).
    /// </summary>
    [Fact]
    public async Task ThePeriodicEvidenceSaveLeavesTheDeliveryThreadAndTheLockAlone()
    {
        using var db = new TestDatabase();
        using var writing = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        // The saves the observed evening triggers on its own pass straight through; only the
        // one after it is held open, so the test measures exactly the write it set up.
        var hold = false;
        var services = Services() with
        {
            SaveEvidence = (_, _, _, _) =>
            {
                if (hold)
                {
                    writing.Set();
                    release.Wait(TimeSpan.FromSeconds(10));
                }

                return true;
            },
        };

        var pipeline = Started(db, services, out var sessionId);
        Feed(pipeline, sessionId, CalibrationObserverTests.Session1());
        Assert.Equal(CalibrationState.Ready, pipeline.CalibrationStatus().State);

        hold = true;
        // Both throttles are measured on the capture source's own clock, so one message
        // stamped well past the interval is all it takes to make the save due.
        var saving = Task.Run(() => Feed(pipeline, sessionId, new[]
        {
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xD002, new byte[40], 1_800_000),
        }));
        try
        {
            Assert.True(writing.Wait(TimeSpan.FromSeconds(10)), "the periodic save never started");
            // Accept() runs on the queue's single delivery thread, and that queue is bounded:
            // a write done there would still have Feed blocked here, with the session dropping
            // the messages calibration is trying to learn from. Releasing the lock alone would
            // leave this assertion failing.
            await Finishes(saving, "the delivery thread was held for the whole evidence write");
            // What the desktop asks for every two seconds while the card is on screen.
            var status = Task.Run(pipeline.CalibrationStatus);
            await Finishes(status, "the pipeline lock was held for the whole evidence write");
            Assert.Equal(CalibrationState.Ready, (await status).State);
        }
        finally
        {
            release.Set();
        }
    }

    /// <summary>
    /// Audit 2026-10-03, OCal-8. The periodic save froze its snapshot on the session's last message
    /// and wrote it off the delivery thread. Stopping the capture closes what was still open and
    /// writes the final snapshot; when the periodic write only got going after that - a starved
    /// thread pool, a stop that gave up waiting - it carried the same message count, passed the
    /// "never poorer" check, and put the earlier snapshot back over the final one.
    /// </summary>
    [Fact]
    public void ALatePeriodicSaveNeverOverwritesTheFinalOne()
    {
        using var db = new TestDatabase();
        var template = CalibrationObserverTests.Template();
        var evidenceRoot = _localRoot.Combine("evidence");
        Action? late = null;
        var pipeline = new LiveProtocolPipeline(
            db.Database, db.Clock, new LiveEventBus(db.Clock), NoProfile, null, Services(template).WithEvidenceIn(evidenceRoot))
        {
            // Held back until the test says so; the stop finds nothing in the air to wait for.
            RunCalibrationFlush = write =>
            {
                late = write;
                return Task.CompletedTask;
            },
        };
        pipeline.Refresh(NewBuild);
        var sessionId = db.OpenCaptureSession(Region.Cn, Build);
        pipeline.OnCaptureStarted(sessionId);
        // The save falls due on the session's last message, which is still in the ring when frozen.
        var last = new MessageKey(Domain.Events.PacketDirection.ServerToClient, 0xE00E, 8);
        Feed(pipeline, sessionId, CalibrationObserverTests.Session1()
            .Where(message => message.Mono < TimeSpan.FromMilliseconds(100_000))
            .OrderBy(message => message.Mono)
            .Append(CalibrationObserverTests.Message(MessageDirection.Inbound, last.Opcode, new byte[last.Length], 125_000)));
        Assert.NotNull(late);

        pipeline.OnCaptureStopped(sessionId, CaptureEndReason.UserStop);
        Assert.True(CalibrationEvidenceStore.Load(evidenceRoot, Region.Cn, Build, template.Source.ProfileSha256)!
            .OutsideCounts.ContainsKey(last));

        late!();

        var kept = CalibrationEvidenceStore.Load(evidenceRoot, Region.Cn, Build, template.Source.ProfileSha256);
        Assert.NotNull(kept);
        Assert.True(kept!.OutsideCounts.ContainsKey(last), "the earlier snapshot was written over the final one");
    }

    /// <summary>
    /// 2026-11-20. A periodic save that did reach the disk reports back late: the capture has
    /// stopped by then (the stop gives up waiting after five seconds and writes the final
    /// snapshot), and a client of a region without a template has disarmed calibration. The
    /// report saw another generation, deleted the file - which held the final snapshot - and
    /// saved nothing in its place, because nothing was armed. The unfinished calibration of the
    /// region the player came from was lost. Deleting is for a reset inside the same
    /// calibration; a calibration that is no longer the pending write's leaves the file alone.
    ///
    /// Audit 2026-11-20, C-1: the same when calibration was disarmed (a running client whose build
    /// cannot be read) and re-armed for the same region and build before the report. The evidence is
    /// then only carried, nothing observes it, and nothing could be saved in the file's place; the
    /// file is deleted only when a snapshot is there to replace it (<c>Region.Cn</c> below).
    /// </summary>
    [Theory]
    [InlineData(Region.Tc)]
    [InlineData(Region.Global)]
    [InlineData(Region.Cn)]
    public void ASaveReportedAfterAnotherRegionsClientStartedKeepsTheEvidence(Region other)
    {
        using var db = new TestDatabase();
        var template = CalibrationObserverTests.Template();
        var evidenceRoot = _localRoot.Combine("evidence-" + other);
        var stored = Services(template).WithEvidenceIn(evidenceRoot);
        LiveProtocolPipeline? pipeline = null;
        var sessionId = string.Empty;
        var periodic = true;
        var services = stored with
        {
            SelectTemplate = region => region == Region.Cn ? template : null,
            // The periodic write lands; before it can report, the capture stops and the other
            // region's client is detected. Later writes (the stop's final one) go straight through.
            SaveEvidence = (region, build, sha, snapshot) =>
            {
                var written = stored.SaveEvidence(region, build, sha, snapshot);
                if (!periodic)
                {
                    return written;
                }

                periodic = false;
                pipeline!.OnCaptureStopped(sessionId, CaptureEndReason.ProcessExit);
                if (other == Region.Cn)
                {
                    pipeline.Refresh(NewBuild with { Running = true, GameBuild = null });
                    pipeline.Refresh(NewBuild);
                }
                else
                {
                    pipeline.Refresh(NewBuild with { Region = other });
                }

                return written;
            },
        };
        pipeline = new LiveProtocolPipeline(
            db.Database, db.Clock, new LiveEventBus(db.Clock), NoProfile, null, services)
        {
            RunCalibrationFlush = write =>
            {
                write();
                return Task.CompletedTask;
            },
        };
        pipeline.Refresh(NewBuild);
        sessionId = db.OpenCaptureSession(Region.Cn, Build);
        pipeline.OnCaptureStarted(sessionId);
        var last = new MessageKey(Domain.Events.PacketDirection.ServerToClient, 0xE00E, 8);
        Feed(pipeline, sessionId, CalibrationObserverTests.Session1()
            .Where(message => message.Mono < TimeSpan.FromMilliseconds(100_000))
            .OrderBy(message => message.Mono)
            .Append(CalibrationObserverTests.Message(MessageDirection.Inbound, last.Opcode, new byte[last.Length], 125_000)));

        Assert.False(periodic, "the periodic save never ran");
        Assert.Equal(
            other == Region.Cn ? CalibrationState.Waiting : CalibrationState.Idle,
            pipeline.CalibrationStatus().State);
        var kept = CalibrationEvidenceStore.Load(evidenceRoot, Region.Cn, Build, template.Source.ProfileSha256);
        Assert.NotNull(kept);
        Assert.True(kept!.OutsideCounts.ContainsKey(last), "the final snapshot is not the one on disk");
    }

    /// <summary>
    /// Fails with <paramref name="because"/> rather than a bare timeout when <paramref name="task"/>
    /// is still running. Awaited, not waited on: a blocking wait in a test can deadlock, and the
    /// analyser refuses it (xUnit1031).
    /// </summary>
    /// <param name="task">Task that should already be finishing.</param>
    /// <param name="because">What being stuck would mean.</param>
    private static async Task Finishes(Task task, string because)
    {
        try
        {
            await task.WaitAsync(TimeSpan.FromSeconds(5));
        }
        catch (TimeoutException)
        {
            Assert.Fail(because);
        }
    }
}
