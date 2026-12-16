using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.StateMachine;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Pipeline;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Calibration end to end inside the live pipeline: a build with no profile runs as a
/// counting sink, the observer learns the opcodes, the user confirms, a local profile is
/// written and re-loaded from disk, and the same session starts recording with it.
///
/// The evidence kept on disk is covered in <see cref="CalibrationEvidenceOnDiskTests"/>, and what the session saw
/// while the card waited, replayed on confirming, in <see cref="CalibrationCardWaitTests"/>.
/// </summary>
public sealed class CalibrationPipelineTests : IDisposable
{
    private const string Build = "2026.09.01.0000.0000";
    private readonly TempDirectory _localRoot = TempDirectory.Reserve();

    public void Dispose() => _localRoot.Dispose();

    private static ProfileSelection NoProfile(GameProcessDetection game) => new(
        ProfileCompatibilityStatus.Unsupported, ProfileBinding.FailClosed, null, game.Region, game.GameBuild,
        ProfileSelector.NoProfileMatchesReason);

    private static ProfileSelection Ambiguous(GameProcessDetection game) => new(
        ProfileCompatibilityStatus.Ambiguous, ProfileBinding.FailClosed, null, game.Region, game.GameBuild,
        "two or more profiles claim this region and build");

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

    private static IReadOnlyList<MentorRun> AllRuns(TestDatabase db) =>
        new RunRepository(db.Database).Query(null, null, 1, 50).Items;

    private static void Feed(LiveProtocolPipeline pipeline, string sessionId, IEnumerable<DecodedMessage> traffic)
    {
        foreach (var message in traffic)
        {
            pipeline.Accept(message with { CaptureSessionId = sessionId });
        }
    }

    [Fact]
    public void ANewBuildRunsAsACountingSinkUntilTheUserConfirmsAndThenRecordsInTheSameSession()
    {
        using var db = new TestDatabase();
        var pipeline = Pipeline(db, Services());
        var states = new List<CalibrationState>();
        pipeline.CalibrationChanged += states.Add;

        var before = pipeline.Refresh(NewBuild);
        Assert.Equal(ProfileStatus.UnsupportedBuild, before.Status);
        Assert.True(before.CalibrationActive);
        Assert.True(pipeline.CalibrationArmed);
        Assert.Equal(CalibrationState.Waiting, pipeline.CalibrationStatus().State);

        var sessionId = db.OpenCaptureSession(Region.Cn, Build);
        pipeline.OnCaptureStarted(sessionId);
        Assert.Equal(CalibrationState.Observing, pipeline.CalibrationStatus().State);
        Assert.Contains(CalibrationState.Observing, states);

        Feed(pipeline, sessionId, CalibrationObserverTests.Session1());
        var ready = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Ready, ready.State);
        Assert.Equal(Build, ready.GameBuild);
        Assert.Equal("cn.template", ready.TemplateProfileId);
        Assert.Equal(4, ready.Events.Count(item => item.RequiresConfirmation));
        Assert.Equal(RunState.Idle, pipeline.RunState);
        Assert.Equal(0, pipeline.ParseOkCount);

        var result = pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready));

        Assert.True(result.BoundInSession);
        Assert.Equal("cn.2026.09.01.0000.0000.local", result.ProfileId);
        Assert.True(File.Exists(result.ProfilePath));
        Assert.Empty(ProfileLoader.Validate(result.ProfilePath).Errors);
        var after = pipeline.Current;
        Assert.Equal(ProfileStatus.Verified, after.Status);
        Assert.Equal(result.ProfileId, after.ProfileId);
        Assert.Equal(ProfileOrigin.Local, after.Origin);
        Assert.False(after.CalibrationActive);
        var done = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Done, done.State);
        Assert.Equal(result.ProfileId, done.LocalProfileId);
        Assert.NotNull(done.BoundAtUtc);
        Assert.Equal(CalibrationState.Done, states[^1]);
        var row = new CaptureSessionRepository(db.Database).Get(sessionId);
        Assert.Equal(result.ProfileId, row!.ProtocolProfileId);
        Assert.Equal(ProfileStatus.Verified, row.ProfileStatus);

        // The same session now records: a mentor pop on the learned opcode, then a zone change.
        Feed(pipeline, sessionId, new[]
        {
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xC002,
                CalibrationObserverTests.Bytes(40, (9, 3), (16, 9)), 300_000),
        });
        Assert.Equal(RunState.MentorMatched, pipeline.RunState);
        Feed(pipeline, sessionId, new[]
        {
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xA107, new byte[456], 310_000),
        });
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
    }

    [Fact]
    public void SwitchingRegionOnTheSameBuildRearmsCalibrationWithoutReusingEvidence()
    {
        using var db = new TestDatabase();
        var cn = CalibrationObserverTests.Template();
        var global = CalibrationTemplate.From(cn.Source with { Region = Region.Global, ProfileId = "global.template" })!;
        var services = Services(cn) with { SelectTemplate = region => region == Region.Cn ? cn : global };
        var pipeline = Started(db, services, out var first);
        Feed(pipeline, first, CalibrationObserverTests.Session1());
        Assert.Equal(CalibrationState.Ready, pipeline.CalibrationStatus().State);
        pipeline.OnCaptureStopped(first, CaptureEndReason.UserStop);

        pipeline.Refresh(NewBuild with { Region = Region.Global });

        var status = pipeline.CalibrationStatus();
        Assert.Equal("global.template", status.TemplateProfileId);
        Assert.Equal(CalibrationState.Waiting, status.State);
        Assert.Empty(status.Events);
    }

    /// <summary>
    /// The job is announced at login and on zone changes, so the observer has already seen it
    /// by the time the user confirms the calibration. A pop straight after binding must carry
    /// that job, otherwise the record stays job-less until the next zone change.
    /// </summary>
    [Fact]
    public void TheJobSeenDuringCalibrationIsOnTheFirstRecord()
    {
        using var db = new TestDatabase();
        var pipeline = Started(db, Services(), out var sessionId);
        Feed(pipeline, sessionId, CalibrationObserverTests.Session1(exitJob: 30));
        var ready = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Ready, ready.State);

        var result = pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready));
        Assert.True(result.BoundInSession);

        Feed(pipeline, sessionId, new[]
        {
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xC002,
                CalibrationObserverTests.Bytes(40, (9, 3), (16, 9)), 300_000),
        });
        Assert.Equal(RunState.MentorMatched, pipeline.RunState);
        var run = pipeline.GetCurrentRun().Run;
        Assert.NotNull(run);
        Assert.Equal(30, run!.JobId);
    }

    [Theory]
    [InlineData(111, 0, 0, false, 30)]
    [InlineData(222, 0, 0, false, null)]
    [InlineData(111, 0, 1, false, null)]
    [InlineData(111, null, null, false, null)]
    [InlineData(111, null, 0, false, null)]
    [InlineData(111, 0, null, false, null)]
    [InlineData(222, 0, 0, true, 24)]
    public void CalibrationKeepsProtocolEvidenceButSeedsOnlyTheCurrentClientsJob(
        int nextPid, int? firstStartOffset, int? nextStartOffset, bool observeFreshJob, int? expectedJob)
    {
        using var db = new TestDatabase();
        var pipeline = Pipeline(db, Services());
        GameProcessDetection Game(int pid, int? startOffset) => NewBuild with
        {
            Running = true,
            ProcessId = pid,
            StartedAtUtc = startOffset is { } offset ? db.Clock.UtcNow.AddSeconds(offset) : null,
        };
        pipeline.Refresh(Game(111, firstStartOffset));
        var first = db.OpenCaptureSession(Region.Cn, Build);
        pipeline.OnCaptureStarted(first);
        Feed(pipeline, first, CalibrationObserverTests.Session1(exitJob: 30));
        Assert.Equal(CalibrationState.Ready, pipeline.CalibrationStatus().State);
        pipeline.OnCaptureStopped(first, CaptureEndReason.UserStop);

        pipeline.Refresh(Game(nextPid, nextStartOffset));
        var second = db.OpenCaptureSession(Region.Cn, Build);
        pipeline.OnCaptureStarted(second);
        if (observeFreshJob)
        {
            Feed(pipeline, second, new[]
            {
                CalibrationObserverTests.Message(MessageDirection.Inbound, CalibrationObserverTests.JobOpcode,
                    CalibrationObserverTests.Bytes(16, (0, 24)), 1_000),
            });
        }

        // The learned message shapes survive the switch and can still be confirmed immediately.
        var ready = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Ready, ready.State);
        Assert.True(pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready)).BoundInSession);
        Feed(pipeline, second, new[]
        {
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xC002,
                CalibrationObserverTests.Bytes(40, (9, 3), (16, 9)), 300_000),
        });
        pipeline.OnCaptureStopped(second, CaptureEndReason.UserStop);

        var run = Assert.Single(AllRuns(db));
        Assert.Equal(second, run.CaptureSessionId);
        Assert.Equal(expectedJob, run.JobId);
        Assert.Equal(expectedJob is null ? Role.Unknown : expectedJob == 24 ? Role.Healer : Role.Dps, run.Role);
    }

    /// <summary>
    /// The 2026-09-01 CN client end to end: nothing in the traffic announces a match, so the
    /// player's own queue request stands in for it, the session starts recording with it, and
    /// calibration keeps running underneath so the real announcement can still replace it.
    /// </summary>
    [Fact]
    public void AQueueInferredProfileRecordsAndKeepsLookingForTheRealAnnouncement()
    {
        using var db = new TestDatabase();
        var pipeline = Started(db, Services(), out var sessionId);

        // Session1 with its match message removed, plus a second roulette so the reply opcode
        // can still be locked by two separated pairs.
        Feed(pipeline, sessionId, CalibrationTrafficCases.Traffic(CalibrationTrafficCases.QueueRequest));

        var ready = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Ready, ready.State);
        Assert.DoesNotContain(ready.Events, item => item.Kind == "pop");

        var result = pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready));

        Assert.True(result.BoundInSession);
        Assert.Equal(ProfileStatus.Verified, pipeline.Current.Status);
        // Recording works and the search goes on: the card says OBSERVING, not DONE.
        var after = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Observing, after.State);
        Assert.Equal(result.ProfileId, after.LocalProfileId);
        Assert.Contains(after.Blockers, text => text.Chinese.Contains("导随记录照常进行", StringComparison.Ordinal));
        Assert.True(pipeline.CalibrationArmed);

        // A queue request is held in memory. It creates a run only on entry to a known duty.
        Feed(pipeline, sessionId, new[]
        {
            CalibrationObserverTests.Message(MessageDirection.Outbound, 0xC001,
                CalibrationObserverTests.Bytes(24, (0, 9)), 400_000),
        });
        Assert.Equal(RunState.Idle, pipeline.RunState);
        Assert.Null(pipeline.GetCurrentRun().Run);

        Feed(pipeline, sessionId, new[]
        {
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xA108,
                CalibrationObserverTests.Bytes(136, (2, 136), (3, 19)), 410_000),
            // The dedup key includes the payload hash, so two zone markers in one session must
            // differ somewhere; the profile declares no field on this message.
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xA107,
                CalibrationObserverTests.Bytes(456, (100, 1)), 410_100),
        });
        Assert.Equal(RunState.Idle, pipeline.RunState);
        Assert.Null(pipeline.GetCurrentRun().Run);

        Feed(pipeline, sessionId, new[]
        {
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xA108,
                CalibrationObserverTests.Bytes(136, (2, 15), (3, 4)), 420_000),
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xA107,
                CalibrationObserverTests.Bytes(456, (100, 2)), 420_100),
        });
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
    }

    [Fact]
    public void AWrongVerdictVoidsTheDraftAndTheSessionKeepsCounting()
    {
        using var db = new TestDatabase();
        var pipeline = Started(db, Services(), out var sessionId);
        Feed(pipeline, sessionId, CalibrationObserverTests.Session1());
        var ready = pipeline.CalibrationStatus();
        var verdicts = SharedCalibrationTestBed.AllCorrect(ready);
        verdicts[ready.Events.First(item => item.Kind == "pop").EventId] = CalibrationVerdict.Wrong;

        var error = Assert.Throws<CollectorException>(() => pipeline.ConfirmCalibration(verdicts));

        Assert.Equal(ErrorCodes.CalibrationRejected, error.Code);
        Assert.Equal(CalibrationState.Observing, pipeline.CalibrationStatus().State);
        Assert.Equal(ProfileStatus.UnsupportedBuild, pipeline.Current.Status);
        Assert.False(Directory.Exists(_localRoot.Path) && Directory.EnumerateFiles(_localRoot.Path, "*.json", SearchOption.AllDirectories).Any());

        // The rejected pop is not proposed again for this session's evidence: after another duty matched the very same
        // way, the draft has no popup line - the queue request may stand in for the match, the rejected reply state may
        // not (R4 L-D2: "not Ready" asserted right after the verdict, with nothing fed in between, could not fail).
        Feed(pipeline, sessionId, CalibrationObserverTests.QueueAndPop(300_000, 2, 360_000)
            .Concat(CalibrationObserverTests.Noise(361_000, 364_000))
            .Concat(CalibrationObserverTests.Cluster(365_000, 1039))
            .Concat(CalibrationObserverTests.Noise(370_000, 450_000))
            .Concat(CalibrationObserverTests.Cluster(455_000, 5000))
            .Concat(CalibrationObserverTests.Noise(460_000, 480_000)));
        var again = pipeline.CalibrationStatus();
        Assert.Equal(5, again.Progress?.ZoneClusters);
        Assert.Contains(again.Events, item => item.Kind == "finder_request" && item.TMs == 300_000);
        Assert.DoesNotContain(again.Events, item => item.Kind == "pop");
    }

    [Fact]
    public void ConfirmingWithoutAReadyDraftIsRefused()
    {
        using var db = new TestDatabase();
        var pipeline = Pipeline(db, Services());
        pipeline.Refresh(NewBuild);

        var error = Assert.Throws<CollectorException>(() =>
            pipeline.ConfirmCalibration(new Dictionary<string, CalibrationVerdict> { ["pop-1"] = CalibrationVerdict.Correct }));

        Assert.Equal(ErrorCodes.CalibrationNotReady, error.Code);
    }

    [Fact]
    public void OnlyAMissingProfileArmsCalibrationNeverAnAmbiguousDirectory()
    {
        using var db = new TestDatabase();
        var services = Services();
        var ambiguous = new LiveProtocolPipeline(
            db.Database, db.Clock, new LiveEventBus(db.Clock), Ambiguous, null, services);
        Assert.False(ambiguous.Refresh(NewBuild).CalibrationActive);
        Assert.False(ambiguous.CalibrationArmed);

        var missing = Pipeline(db, services);
        Assert.True(missing.Refresh(NewBuild).CalibrationActive);

        missing.ApplyCalibrationSetting(false);
        Assert.False(missing.CalibrationArmed);
        Assert.False(missing.Refresh(NewBuild).CalibrationActive);

        missing.ApplyCalibrationSetting(true);
        Assert.True(missing.Refresh(NewBuild).CalibrationActive);

        // No template for the region: nothing to calibrate from.
        var templateless = Pipeline(db, services with { SelectTemplate = _ => null });
        Assert.False(templateless.Refresh(NewBuild).CalibrationActive);
    }

    [Theory]
    [InlineData(0)]
    [InlineData(1)]
    [InlineData(2)]
    public void UnprovenCalibrationEvidenceCannotWriteOrBindAProfile(int scenario)
    {
        using var db = new TestDatabase();
        var pipeline = Started(db, Services(), out var sessionId);
        var popBeforeRequest = scenario == 1;
        var traffic = scenario == 2
            ? CalibrationObserverTests.Session1(zoneInitLength: 464)
                .Concat(CalibrationObserverTests.Cluster(300_000, 5000, connection: "lobby"))
                .Concat(CalibrationObserverTests.Cluster(320_000, 5000, connection: "lobby"))
                .Concat(CalibrationObserverTests.Cluster(340_000, 5000, connection: "lobby"))
            : CalibrationObserverTests.Cluster(5_000, 5000)
            .Concat(CalibrationObserverTests.QueueAndPop(
                60_000, 1, popBeforeRequest ? 50_000 : 61_500, popState: 7))
            .Concat(CalibrationObserverTests.Cluster(125_000, popBeforeRequest ? 1039 : 5000))
            .Concat(CalibrationObserverTests.Cluster(215_000, 5000));
        Feed(pipeline, sessionId, traffic.OrderBy(message => message.ObservedAtUtc));
        pipeline.OnCaptureStopped(sessionId, CaptureEndReason.ProcessExit);

        var status = pipeline.CalibrationStatus();
        Assert.NotEqual(CalibrationState.Ready, status.State);
        if (scenario != 2)
        {
            Assert.False(status.Progress!.PopSeen);
        }
        var error = Assert.Throws<CollectorException>(() => pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(status)));

        Assert.Equal(ErrorCodes.CalibrationNotReady, error.Code);
        Assert.Equal(ProfileStatus.UnsupportedBuild, pipeline.Current.Status);
        Assert.Equal(RunState.Idle, pipeline.RunState);
        Assert.Equal(0, pipeline.ParseOkCount);
        Assert.Null(new CaptureSessionRepository(db.Database).Get(sessionId)!.ProtocolProfileId);
        Assert.False(Directory.Exists(_localRoot.Path) &&
            Directory.EnumerateFiles(_localRoot.Path, "*.json", SearchOption.AllDirectories).Any());
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void ADiscardDuringTheDiskWriteWinsOverTheConfirmation(bool hasExistingProfile)
    {
        using var db = new TestDatabase();
        var template = CalibrationObserverTests.Template();
        var existing = hasExistingProfile
            ? LocalProfileWriter.Write(CalibrationTrafficCases.Derive(CalibrationTrafficCases.QueueRequest),
                template, Build, db.Clock.UtcNow.AddDays(-1), _localRoot.Path)
            : null;
        var original = existing is null ? null : File.ReadAllBytes(existing.Path);
        LiveProtocolPipeline? pipeline = null;
        var services = Services(template);
        services = services with
        {
            PrepareWrite = (draft, chosen, build, now) =>
            {
                var pending = LocalProfileWriter.Prepare(draft, chosen, build, now, _localRoot.Path);
                // The content is on disk, but another request discards before publication.
                pipeline!.DiscardCalibration();
                return pending;
            },
        };
        pipeline = Started(db, services, out var sessionId);
        Feed(pipeline, sessionId, CalibrationObserverTests.Session1());
        var ready = pipeline.CalibrationStatus();

        var error = Assert.Throws<CollectorException>(() => pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready)));

        Assert.Equal(ErrorCodes.CalibrationNotReady, error.Code);
        Assert.Equal(CalibrationState.Observing, pipeline.CalibrationStatus().State);
        Assert.Equal(ProfileStatus.UnsupportedBuild, pipeline.Current.Status);
        Assert.Equal(RunState.Idle, pipeline.RunState);
        Assert.Null(new CaptureSessionRepository(db.Database).Get(sessionId)!.ProtocolProfileId);

        // Rebuilding the catalogue is the next launch: a refused confirmation must leave
        // no usable new file, and must not remove or replace a previously valid profile.
        var restart = new ProfileSelector(ProfileCatalog.LoadMerged(null, _localRoot.Path))
            .Select(NewBuild.Region, Build);
        Assert.Equal(hasExistingProfile, restart.IsUsable);
        if (existing is not null)
        {
            Assert.Equal(original, File.ReadAllBytes(existing.Path));
        }
        Assert.Equal(hasExistingProfile ? 1 : 0,
            Directory.EnumerateFiles(_localRoot.Path, "*", SearchOption.AllDirectories).Count());
    }

    [Fact]
    public async Task ADiscardFromAnotherThreadCompletesBeforeThePreparedWriteIsPublished()
    {
        using var db = new TestDatabase();
        using var preparedSignal = new ManualResetEventSlim();
        using var continueSignal = new ManualResetEventSlim();
        var services = Services();
        var prepare = services.PrepareWrite;
        services = services with
        {
            PrepareWrite = (draft, template, build, now) =>
            {
                var pending = prepare(draft, template, build, now);
                preparedSignal.Set();
                if (!continueSignal.Wait(TimeSpan.FromSeconds(10)))
                {
                    pending.Dispose();
                    throw new TimeoutException("the test did not release the prepared write");
                }
                return pending;
            },
        };
        var pipeline = Started(db, services, out var sessionId);
        Feed(pipeline, sessionId, CalibrationObserverTests.Session1());
        var verdicts = SharedCalibrationTestBed.AllCorrect(pipeline.CalibrationStatus());
        var confirmation = Task.Run(() => Record.Exception(() => pipeline.ConfirmCalibration(verdicts)));
        try
        {
            Assert.True(await Task.Run(() => preparedSignal.Wait(TimeSpan.FromSeconds(10))));
            var discard = Task.Run(() => pipeline.DiscardCalibration());
            var status = await discard.WaitAsync(TimeSpan.FromSeconds(10));
            Assert.Equal(CalibrationState.Observing, status.State);
            Assert.False(new ProfileSelector(ProfileCatalog.LoadMerged(null, _localRoot.Path))
                .Select(NewBuild.Region, Build).IsUsable);
        }
        finally
        {
            continueSignal.Set();
        }

        var error = Assert.IsType<CollectorException>(await confirmation);
        Assert.Equal(ErrorCodes.CalibrationNotReady, error.Code);
        Assert.False(new ProfileSelector(ProfileCatalog.LoadMerged(null, _localRoot.Path))
            .Select(NewBuild.Region, Build).IsUsable);
        Assert.Empty(Directory.EnumerateFiles(_localRoot.Path, "*", SearchOption.AllDirectories));
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void APreparationFailurePreservesTheReadyDraftAndExistingProfile(bool hasExistingProfile)
    {
        using var db = new TestDatabase();
        var template = CalibrationObserverTests.Template();
        var existing = hasExistingProfile
            ? LocalProfileWriter.Write(CalibrationTrafficCases.Derive(CalibrationTrafficCases.QueueRequest),
                template, Build, db.Clock.UtcNow.AddDays(-1), _localRoot.Path)
            : null;
        var original = existing is null ? null : File.ReadAllBytes(existing.Path);
        var services = Services(template) with
        {
            PrepareWrite = (_, _, _, _) => throw new IOException("injected preparation failure"),
        };
        var pipeline = Started(db, services, out var sessionId);
        Feed(pipeline, sessionId, CalibrationObserverTests.Session1());
        var ready = pipeline.CalibrationStatus();

        var error = Assert.Throws<CollectorException>(() => pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready)));

        Assert.Equal(ErrorCodes.ExportFailed, error.Code);
        Assert.Equal(CalibrationState.Ready, pipeline.CalibrationStatus().State);
        Assert.Null(new CaptureSessionRepository(db.Database).Get(sessionId)!.ProtocolProfileId);
        if (existing is not null)
        {
            Assert.Equal(original, File.ReadAllBytes(existing.Path));
        }
        else
        {
            Assert.False(Directory.Exists(_localRoot.Path));
        }
    }

    [Fact]
    public void AReloadFailureAfterCommitDoesNotDeleteTheConfirmedProfile()
    {
        using var db = new TestDatabase();
        var services = Services() with
        {
            ReloadSelect = () => throw new IOException("injected catalogue read failure"),
        };
        var pipeline = Started(db, services, out var sessionId);
        Feed(pipeline, sessionId, CalibrationObserverTests.Session1());
        var ready = pipeline.CalibrationStatus();

        Assert.Throws<IOException>(() => pipeline.ConfirmCalibration(SharedCalibrationTestBed.AllCorrect(ready)));

        var restart = new ProfileSelector(ProfileCatalog.LoadMerged(null, _localRoot.Path))
            .Select(NewBuild.Region, Build);
        Assert.True(restart.IsUsable);
        Assert.Single(Directory.EnumerateFiles(_localRoot.Path, "*", SearchOption.AllDirectories));
        Assert.Null(new CaptureSessionRepository(db.Database).Get(sessionId)!.ProtocolProfileId);
    }

    [Fact]
    public void ARestartedCaptureSessionKeepsTheEvidenceOfThePreviousOne()
    {
        using var db = new TestDatabase();
        var pipeline = Started(db, Services(), out var first);
        Feed(pipeline, first, CalibrationObserverTests.Cluster(5_000, 5000));
        pipeline.OnCaptureStopped(first, CaptureEndReason.ProcessExit);
        Assert.Equal(CalibrationState.Observing, pipeline.CalibrationStatus().State);

        var second = db.OpenCaptureSession(Region.Cn, Build);
        pipeline.OnCaptureStarted(second);
        var status = pipeline.CalibrationStatus();

        Assert.Equal(CalibrationState.Observing, status.State);
        Assert.Equal(1, status.Progress!.ZoneClusters);
        Assert.Equal(2, status.Evidence!.Sessions);
    }

    [Fact]
    public void StoppingCaptureRefreshesACachedDraftAfterClosingTheLastCluster()
    {
        using var db = new TestDatabase();
        var pipeline = Started(db, Services(), out var sessionId);
        Feed(pipeline, sessionId, CalibrationObserverTests.Cluster(5_000, 5000));
        Feed(pipeline, sessionId, new[]
        {
            CalibrationObserverTests.Message(MessageDirection.Outbound, 0xE001,
                new byte[1], 5_900, "lobby"),
        });

        // Cache a draft while the zone burst is still open and the lobby message is
        // waiting in its own connection's ring. Stop must finalize both without new traffic.
        var before = pipeline.CalibrationStatus();
        var beforeEvidence = Assert.IsType<CalibrationEvidenceSummary>(before.Evidence);
        Assert.Equal(0, before.Progress!.ZoneClusters);
        Assert.Equal(0, beforeEvidence.Clusters);
        Assert.Equal(0, beforeEvidence.OutsideKeys);
        Assert.Empty(before.Events);

        pipeline.OnCaptureStopped(sessionId, CaptureEndReason.ProcessExit);
        var after = pipeline.CalibrationStatus();
        var afterEvidence = Assert.IsType<CalibrationEvidenceSummary>(after.Evidence);

        Assert.Equal(beforeEvidence.MessagesSeen, afterEvidence.MessagesSeen);
        Assert.Equal(1, afterEvidence.Clusters);
        Assert.Equal(afterEvidence.Clusters, after.Progress!.ZoneClusters);
        Assert.Equal(1, afterEvidence.OutsideKeys);
        Assert.Equal("login", Assert.Single(after.Events).Kind);
        Assert.Equal(CalibrationState.Observing, after.State);
    }

    [Fact]
    public void APopShapeOnlyProgressChangeStillTellsTheDesktop()
    {
        using var db = new TestDatabase();
        var pipeline = Started(db, Services(), out var sessionId);
        var before = pipeline.CalibrationStatus();
        var beforeProgress = Assert.IsType<CalibrationProgress>(before.Progress);
        Assert.False(beforeProgress.PopShapeSeen);
        var notifications = new List<CalibrationStatusSnapshot>();
        pipeline.CalibrationChanged += _ => notifications.Add(pipeline.CalibrationStatus());

        // An unrelated shape identifies no request, match or zone. It only changes the
        // diagnostic progress bit, which still requires the normal live notification.
        Feed(pipeline, sessionId, new[]
        {
            CalibrationObserverTests.Message(MessageDirection.Inbound, 0xE002,
                new byte[40], 2_000),
        });

        var after = Assert.Single(notifications);
        Assert.Equal(beforeProgress with { PopShapeSeen = true }, after.Progress);
        Assert.Equal(before.State, after.State);
        Assert.Equal(before.Blockers, after.Blockers);
        Assert.Empty(after.Events);
    }

    [Fact]
    public void ProgressThatDoesNotChangeTheStateStillTellsTheDesktop()
    {
        using var db = new TestDatabase();
        var pipeline = Started(db, Services(), out var sessionId);
        var notifications = 0;
        pipeline.CalibrationChanged += _ => notifications++;

        // Login burst then a roulette request answered by the server: the state stays
        // OBSERVING throughout, but two progress ticks light up, and the card only learns
        // about them if the pipeline reports the change.
        Feed(pipeline, sessionId, CalibrationObserverTests.Cluster(5_000, 5000));
        Feed(pipeline, sessionId, CalibrationObserverTests.Noise(10_000, 60_000));
        Feed(pipeline, sessionId, CalibrationObserverTests.QueueAndPop(60_000, 1, 300_000).Take(2));
        Feed(pipeline, sessionId, CalibrationObserverTests.Noise(61_000, 64_000));

        var status = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Observing, status.State);
        Assert.True(status.Progress!.FinderRequestSeen);
        Assert.Equal(1, status.Progress.ZoneClusters);
        Assert.True(notifications > 0, "a progress change must reach the desktop");
    }

    [Fact]
    public void DiscardingStartsObservingAgainWithinTheRunningSession()
    {
        using var db = new TestDatabase();
        var pipeline = Started(db, Services(), out var sessionId);
        Feed(pipeline, sessionId, CalibrationObserverTests.Session1());
        Assert.Equal(CalibrationState.Ready, pipeline.CalibrationStatus().State);

        var discarded = pipeline.DiscardCalibration();

        Assert.Equal(CalibrationState.Observing, discarded.State);
        Assert.Empty(discarded.Events);
        Assert.False(discarded.Progress!.PopSeen);
    }
}
