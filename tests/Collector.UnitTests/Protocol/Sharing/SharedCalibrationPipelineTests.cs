using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Pipeline;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Protocol.Sharing;
using MentorRecorder.Collector.Storage.Repositories;
using Bed = MentorRecorder.Collector.UnitTests.SharedCalibrationTestBed;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Shared calibration inside the live pipeline: a build with no profile downloads a code, stages what it
/// would record, verifies it against the login burst and the first match, and only then binds it inside the
/// running session - losing nothing while the profile is written, recording nothing before it passes, and
/// leaving local calibration untouched when nothing can be downloaded.
/// </summary>
public sealed class SharedCalibrationPipelineTests : IDisposable
{
    private readonly Bed _bed = new();

    public void Dispose() => _bed.Dispose();

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task RebuildingAnUnreadableStateReportsSuccessOnlyAfterReplacement(bool blockReplacement)
    {
        _bed.Publish(_bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState));
        var pipeline = await _bed.ReadyPipelineAsync();
        var reported = new List<string?>();
        pipeline.CalibrationFault += (name, reason, _) =>
        {
            if (name == "shared_state_rebuilt") reported.Add(reason);
        };
        // This pipeline already checked consent while the state was readable.
        File.WriteAllText(_bed.StatePath, "{");
        using var stateLock = blockReplacement ? _bed.HoldStateFile(FileShare.Read) : null;
        Assert.Equal(SharedCheckOutcome.Started, pipeline.CheckSharedCalibrationNow());
        await Bed.Idle(pipeline);

        var backup = Assert.Single(Directory.GetFiles(Path.GetDirectoryName(_bed.StatePath)!,
            SharedCalibrationStore.StateFileName + SharedCalibrationStore.UnreadableSuffix + "*"));
        Assert.Equal("{", File.ReadAllText(backup));
        if (blockReplacement)
        {
            Assert.Equal("{", File.ReadAllText(_bed.StatePath));
            Assert.Empty(reported);
        }
        else
        {
            Assert.NotNull(_bed.Store.LastFetch(Region.Cn, Bed.Build, Bed.TemplateSha));
            Assert.Equal(Path.GetFileName(backup), Assert.Single(reported));
        }
    }

    [Fact]
    public async Task ADownloadedCodeVerifiesOnLiveTrafficAndRecordsInsideTheSameSession()
    {
        _bed.Publish(_bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState));

        var pipeline = await _bed.ReadyPipelineAsync();
        var verifying = pipeline.CalibrationStatus().Shared;
        Assert.Equal(SharedCalibrationPhase.Verifying, verifying.Phase);
        Assert.Equal(SharedCandidateSource.Downloaded, Assert.Single(verifying.Candidates).Source);
        Assert.Equal(SharedFetchStatus.Ok, verifying.LastFetchStatus);
        Assert.Equal(ProfileStatus.UnsupportedBuild, pipeline.Current.Status);

        var session = _bed.Start(pipeline);
        var evening = Bed.Evening().ToArray();
        await Bed.FeedAndSettleAsync(pipeline, session, Bed.Before(evening, 200_000));

        var current = pipeline.Current;
        Assert.Equal(ProfileStatus.Verified, current.Status);
        Assert.Equal(ProfileOrigin.Shared, current.Origin);
        Assert.Equal(Bed.SharedProfileId, current.ProfileId);
        Assert.True(File.Exists(_bed.SharedProfilePath));
        Assert.Equal(current.ProfileId, new CaptureSessionRepository(_bed.Db.Database).Get(session)!.ProtocolProfileId);
        // The pop and the duty entry arrive before the profile exists; once drained they form a complete run.
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        var run = Assert.Single(_bed.RunsOf(session));
        Assert.Equal(9, run.MentorRouletteId);
        Assert.NotNull(run.EnteredAtUtc);
        Assert.Equal(current.ProfileId, run.ProtocolProfileId);
        var bound = pipeline.CalibrationStatus();
        Assert.Equal(SharedCalibrationPhase.Verified, bound.Shared.Phase);
        Assert.NotNull(bound.Shared.BoundAtUtc);
        Assert.Equal(SharedCandidateStatus.InUse, Assert.Single(bound.Shared.Candidates).Status);
        // Watched until it records a complete duty; meanwhile a ready local draft is not offered to the player.
        Assert.True(pipeline.CalibrationArmed);
        Assert.NotEqual(CalibrationState.Ready, bound.State);

        Bed.Feed(pipeline, session, Bed.From(evening, 200_000));

        Assert.NotNull(Assert.Single(_bed.RunsOf(session)).EndedAtUtc);
        var done = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Done, done.State);
        Assert.Equal(SharedCandidateStatus.Proven, Assert.Single(done.Shared.Candidates).Status);
    }

    /// <summary>
    /// Review 2026-12-16, M9: after a software update brings a new template, the codes of the template before it for the
    /// same build - more of them, with more submitters - took all eight downloads and were only discarded afterwards, so the
    /// one code this template can use was never downloaded and sharing went quiet. The index names each code's template,
    /// and the download passes over the others before it takes its eight; an entry that names none still counts.
    /// </summary>
    [Fact]
    public async Task CodesOfAnotherTemplateDoNotCrowdOutTheCodeForTheTemplateInForce()
    {
        var usable = _bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState);
        var otherTemplate = new string('e', 64);
        var older = Enumerable.Range(0, SharedCalibrationIndex.MaxCandidates)
            .Select(i => Bed.Encode(usable.Payload with
            {
                TemplateSha256 = otherTemplate,
                Pop = usable.Payload.Pop with { Opcode = (ushort)(0x7000 + i) },
            }))
            .Select(code => new Bed.Listing(code, Submitters: 5, TemplateSha12: otherTemplate[..12]))
            .ToArray();
        _bed.PublishListed(older.Append(new Bed.Listing(usable, TemplateSha12: Bed.TemplateSha[..12])).ToArray());

        var pipeline = await _bed.ReadyPipelineAsync();

        var candidate = Assert.Single(pipeline.CalibrationStatus().Shared.Candidates);
        Assert.Equal(usable.Sha, candidate.CodeSha256);
        Assert.DoesNotContain(_bed.Transport.Requests, uri =>
            older.Any(listing => uri.AbsolutePath.Contains(listing.Code.Sha[..12], StringComparison.Ordinal)));
    }

    [Fact]
    public async Task ADutyEntryThatArrivesWhileTheSharedProfileIsBeingWrittenIsNotLost()
    {
        using var writing = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        var (pipeline, session) = await StartWithTheBindHeldAsync(release, writing);
        var evening = Bed.Evening().ToArray();

        Bed.Feed(pipeline, session, Bed.Before(evening, 200_000));
        Assert.True(writing.Wait(TimeSpan.FromSeconds(30)), "the candidate never passed");

        // The write is held open: the first duty ends and a second mentor roulette enters its duty meanwhile.
        Bed.Feed(pipeline, session, Bed.From(evening, 200_000));
        Bed.Feed(pipeline, session, Bed.SecondDuty());
        Assert.Equal(RunState.Idle, pipeline.RunState);
        Assert.Empty(_bed.RunsOf(session));
        Assert.Equal(ProfileStatus.UnsupportedBuild, pipeline.Current.Status);

        release.Set();
        await Bed.Idle(pipeline);

        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        var runs = _bed.RunsOf(session).OrderBy(run => run.EnteredAtUtc).ToArray();
        Assert.Equal(2, runs.Length);
        Assert.NotNull(runs[0].EndedAtUtc);
        Assert.NotNull(runs[1].EnteredAtUtc);
        Assert.Null(runs[1].EndedAtUtc);
    }

    /// <summary>
    /// The CN clear arrives while the shared profile is still being written: the staging parses it with the
    /// candidate's profile, the drain hands it over in its place, and the drained duty ends as 通关. That
    /// complete duty proves the profile at the clear, before the player has even left, exactly as a profile
    /// with a result message would; and the drained clear is counted like a live one (duty-result design,
    /// section 4 item 8).
    /// </summary>
    [Fact]
    public async Task AClearStagedBeforeASharedBindCompletesTheDrainedRun()
    {
        using var release = new ManualResetEventSlim();
        var (pipeline, session) = await StartWithTheBindHeldAsync(release);
        var evening = Bed.Evening().ToArray();
        Bed.Feed(pipeline, session, Bed.Before(evening, 200_000));
        var clear = CalibrationTrafficCases.Clear(200_000);
        Bed.Feed(pipeline, session, new[] { clear });
        Assert.Empty(_bed.RunsOf(session));

        release.Set();
        await Bed.Idle(pipeline);

        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        var run = Assert.Single(_bed.RunsOf(session));
        Assert.Equal(RunResult.Completed, run.Result);
        Assert.False(run.PendingReview);
        Assert.Equal(clear.ObservedAtUtc, run.EndedAtUtc);
        var done = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Done, done.State);
        Assert.Equal(SharedCandidateStatus.Proven, Assert.Single(done.Shared.Candidates).Status);
        Assert.Equal(1, pipeline.DutyClearSignalCount);
        Assert.Equal(1, pipeline.DutyClearCompletionCount);
    }

    /// <summary>
    /// The counters belong to the capture session, not to the parser in force. The revocation arrives
    /// mid-duty and is held until the clear ends the run, as every withdrawal is - so the withdrawal settles
    /// at the clear itself. The session that now records nothing still reports the clear that completed its
    /// run; the exit that follows reaches no parser, and no exit line is written for it.
    /// </summary>
    [Fact]
    public async Task AWithdrawalAtTheClearKeepsTheSessionsClearCounters()
    {
        var code = _bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState);
        _bed.Publish(code);
        var pipeline = _bed.Pipeline(_bed.Services());
        var notes = new List<DutyClearNote>();
        pipeline.DutyClearObserved += notes.Add;
        pipeline.Refresh(Bed.Game());
        await Bed.Idle(pipeline);
        var session = _bed.Start(pipeline);
        await Bed.FeedAndSettleAsync(pipeline, session, Bed.Before(Bed.Evening().ToArray(), 200_000));
        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);

        _bed.PublishRevoked(code);
        Assert.Equal(SharedCheckOutcome.Started, pipeline.CheckSharedCalibrationNow());
        await Bed.Idle(pipeline);
        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);

        await Bed.FeedAndSettleAsync(pipeline, session, new[] { CalibrationTrafficCases.Clear(200_000) });

        Assert.Equal(RunResult.Completed, Assert.Single(_bed.RunsOf(session)).Result);
        Assert.Null(pipeline.CalibrationStatus().Shared.ProfileId);
        Bed.Feed(pipeline, session, Bed.From(Bed.Evening().ToArray(), 200_000));

        var signal = Assert.Single(notes);
        Assert.True(signal.Completed);
        Assert.Equal((1, 1), (signal.Signals, signal.Completions));
        Assert.Equal(1, pipeline.DutyClearSignalCount);
        Assert.Equal(1, pipeline.DutyClearCompletionCount);
    }

    /// <summary>
    /// The clear and then the loss of the game connection are staged while the shared profile is written; the
    /// drain completes the run and then hands the loss over. The zone change after it is no longer known to be
    /// the exit from that duty, so no exit line is written for it.
    /// </summary>
    [Fact]
    public async Task AConnectionLostAfterAStagedClearDropsTheExitLine()
    {
        using var release = new ManualResetEventSlim();
        var (pipeline, session) = await StartWithTheBindHeldAsync(release);
        var notes = new List<DutyClearNote>();
        pipeline.DutyClearObserved += notes.Add;
        var evening = Bed.Evening().ToArray();
        Bed.Feed(pipeline, session, Bed.Before(evening, 200_000));
        Bed.Feed(pipeline, session, new[] { CalibrationTrafficCases.Clear(200_000) });
        pipeline.OnConnectionLost(session);

        release.Set();
        await Bed.Idle(pipeline);
        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        Bed.Feed(pipeline, session, Bed.From(evening, 200_000));

        Assert.Equal(RunResult.Completed, Assert.Single(_bed.RunsOf(session)).Result);
        Assert.True(Assert.Single(notes).Completed);
        Assert.Equal(1, pipeline.DutyClearCompletionCount);
    }

    /// <summary>
    /// Audit 2026-10-03, CS3a-X1. While nothing is bound, a direction given up is staged as a gap in
    /// sequence, as an overflow is: the duty the staging replays after the bind ends where the hole is,
    /// at LOW and pending review, instead of being entered across it.
    /// </summary>
    [Fact]
    public async Task ADirectionLostBeforeASharedBindIsReplayedAsAGapInItsPlace()
    {
        using var release = new ManualResetEventSlim();
        var (pipeline, session) = await StartWithTheBindHeldAsync(release);
        var evening = Bed.Evening().ToArray();
        Bed.Feed(pipeline, session, Bed.Before(evening, 122_000));
        pipeline.OnDirectionDamaged(session, "zone", Protocol.Decoded.MessageDirection.Inbound);
        Bed.Feed(pipeline, session, Bed.From(Bed.Before(evening, 200_000), 122_000));

        release.Set();
        await Bed.Idle(pipeline);

        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        var run = Assert.Single(_bed.RunsOf(session));
        Assert.Equal(RunResult.CancelledBeforeEntry, run.Result);
        Assert.Equal(DetectionConfidence.Low, run.DetectionConfidence);
        Assert.True(run.PendingReview);
    }

    /// <summary>
    /// Audit 2026-10-03, S33-5. A direction lost while nothing is bound is staged with its connection, and
    /// judged when the bind drains it the way the replay after a confirmed local calibration judges it: against
    /// the connections and directions the events drained before it came from. Every staged event of this duty
    /// came in on the zone connection from the server, so the chat server's connection, or the zone
    /// connection's outbound direction, losing a direction costs the duty nothing, and it is entered.
    /// </summary>
    [Theory]
    [InlineData("chat", Protocol.Decoded.MessageDirection.Inbound)]
    [InlineData("zone", Protocol.Decoded.MessageDirection.Outbound)]
    public async Task ADirectionLostBeforeASharedBindThatNoStagedEventCameFromIsNoGap(
        string connection, Protocol.Decoded.MessageDirection direction)
    {
        using var release = new ManualResetEventSlim();
        var (pipeline, session) = await StartWithTheBindHeldAsync(release);
        var evening = Bed.Evening().ToArray();
        Bed.Feed(pipeline, session, Bed.Before(evening, 122_000));
        pipeline.OnDirectionDamaged(session, connection, direction);
        Bed.Feed(pipeline, session, Bed.From(Bed.Before(evening, 200_000), 122_000));

        release.Set();
        await Bed.Idle(pipeline);

        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        var run = Assert.Single(_bed.RunsOf(session));
        Assert.Equal(9, run.MentorRouletteId);
        Assert.NotNull(run.EnteredAtUtc);
        Assert.Null(run.EndedAtUtc);
    }

    /// <summary>
    /// Audit 2026-10-03, CS3a-X1 and S33-5. Once a shared bind has drained its staging, the connections and
    /// directions the drained events came from are known, as they are after the replay of a confirmed local
    /// calibration: losing one of them ends the replayed duty INTERRUPTED at LOW, and losing a direction of the
    /// chat server's connection leaves it alone.
    /// </summary>
    [Theory]
    [InlineData("zone", RunResult.Interrupted)]
    [InlineData("chat", null)]
    public async Task ADirectionLostRightAfterASharedBindIsJudgedByWhereTheDrainedEventsCameFrom(
        string connection, RunResult? expected)
    {
        using var release = new ManualResetEventSlim();
        var (pipeline, session) = await StartWithTheBindHeldAsync(release);
        Bed.Feed(pipeline, session, Bed.Before(Bed.Evening().ToArray(), 200_000));
        release.Set();
        await Bed.Idle(pipeline);
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);

        pipeline.OnDirectionDamaged(session, connection, Protocol.Decoded.MessageDirection.Inbound);

        var run = Assert.Single(_bed.RunsOf(session));
        if (expected is { } result)
        {
            Assert.Equal(result, run.Result);
            Assert.Equal(DetectionConfidence.Low, run.DetectionConfidence);
        }
        else
        {
            Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
            Assert.Null(run.EndedAtUtc);
        }
    }

    /// <summary>
    /// A session verifying a published code whose shared profile is held at the write until the test sets
    /// <paramref name="release"/>, so everything fed before that is staged and the bind replays all of it.
    /// </summary>
    /// <param name="release">Lets the held write go on.</param>
    /// <param name="writing">Set when the write is reached, if given.</param>
    private async Task<(LiveProtocolPipeline Pipeline, string Session)> StartWithTheBindHeldAsync(
        ManualResetEventSlim release, ManualResetEventSlim? writing = null)
    {
        _bed.Publish(_bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState));
        var services = _bed.Services() with
        {
            WriteSharedProfile = built =>
            {
                writing?.Set();
                Assert.True(release.Wait(TimeSpan.FromSeconds(30)));
                return SharedProfileFiles.Write(built, _bed.SharedRoot);
            },
        };
        var pipeline = await _bed.ReadyPipelineAsync(services);
        return (pipeline, _bed.Start(pipeline));
    }

    /// <summary>
    /// A code pasted (or downloaded) after login stages nothing of the login burst, and on a build whose duty bursts
    /// do not repeat the job the staging holds no job at all. The observer has read the job at login, so the first
    /// record after the shared bind carries it - as it does after a local confirmation - instead of 职业未知.
    /// </summary>
    [Fact]
    public async Task AJobReadBeforeTheCodeArrivedIsOnTheFirstSharedRecord()
    {
        var pipeline = _bed.Pipeline(_bed.Services(fetch: false));
        pipeline.Refresh(Bed.Game());
        var code = _bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState);
        var session = _bed.Start(pipeline);
        var evening = Bed.Evening()
            .Where(message => message.Opcode != CalibrationTrafficCases.Job || message.Mono < TimeSpan.FromMilliseconds(10_000))
            .Select(message => message.Opcode == CalibrationTrafficCases.Job
                ? message with { Payload = CalibrationObserverTests.Bytes(16, (0, 30)) }
                : message)
            .ToArray();

        Bed.Feed(pipeline, session, Bed.Before(evening, 10_000));
        Assert.Equal(SharedImportOutcome.Applied, pipeline.ImportCalibrationCode(code.Code).Outcome);
        await Bed.FeedAndSettleAsync(pipeline, session, Bed.From(Bed.Before(evening, 200_000), 10_000));

        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        Assert.Equal(30, Assert.Single(_bed.RunsOf(session)).JobId);
    }

    [Fact]
    public async Task WhenEverySourceFailsCalibrationCarriesOnAndALocalConfirmationStillWorks()
    {
        _bed.Transport.Unreachable = true;

        var pipeline = await _bed.ReadyPipelineAsync();

        var status = pipeline.CalibrationStatus();
        Assert.Equal(SharedCalibrationPhase.Unavailable, status.Shared.Phase);
        Assert.Equal(SharedFetchStatus.IndexUnavailable, status.Shared.LastFetchStatus);
        Assert.Equal(SharedCalibrationClient.SourceOrder.Count, status.Shared.LastIndexAttempts.Count);
        Assert.True(pipeline.CalibrationArmed);
        Assert.Equal(CalibrationState.Waiting, status.State);

        var session = _bed.Start(pipeline);
        Bed.Feed(pipeline, session, CalibrationObserverTests.Session1());
        var ready = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Ready, ready.State);

        var result = pipeline.ConfirmCalibration(Bed.AllCorrect(ready));

        Assert.True(result.BoundInSession);
        Assert.Equal(ProfileOrigin.Local, pipeline.Current.Origin);
        Assert.False(File.Exists(_bed.SharedProfilePath));
        await Bed.Idle(pipeline);
    }

    [Fact]
    public async Task AQueueInferredCodeWaitsForConsentAndThenBinds()
    {
        _bed.Publish(_bed.CodeFromEveningA(CalibrationTrafficCases.QueueRequest));
        var pipeline = await _bed.ReadyPipelineAsync();
        Assert.Equal(SharedConsentOutcome.NothingToAccept, pipeline.AcceptSharedQueueInference());

        var session = _bed.Start(pipeline);
        await Bed.FeedAndSettleAsync(pipeline, session, Bed.Before(Bed.Evening(pop: false), 200_000));

        var waiting = pipeline.CalibrationStatus().Shared;
        Assert.Equal(SharedCalibrationPhase.AwaitingConsent, waiting.Phase);
        Assert.Equal(SharedCandidateStatus.AwaitingConsent, Assert.Single(waiting.Candidates).Status);
        Assert.False(File.Exists(_bed.SharedProfilePath));
        Assert.Equal(RunState.Idle, pipeline.RunState);
        Assert.Empty(_bed.RunsOf(session));

        Assert.Equal(SharedConsentOutcome.Accepted, pipeline.AcceptSharedQueueInference());
        await Bed.Idle(pipeline);

        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        Assert.NotNull(Assert.Single(_bed.RunsOf(session)).EnteredAtUtc);
        // Asked once per machine per build: the answer is kept with this machine's other settings.
        var remembered = new SettingsRepository(_bed.Db.Database, _bed.Db.Clock).GetSetting(SharedCalibrationSession.QueueConsentSetting);
        Assert.Contains("cn/" + Bed.Build, remembered, StringComparison.Ordinal);
    }

    /// <summary>
    /// A real machine: the player had retired her local profile so she could use the code a
    /// friend sent her, and the client downloaded the published queue-inferred one first. It
    /// passed, so the card parked on "同意一次" - and the two answers on offer were to bind that
    /// weaker code or to refuse every shared code for the build. The Collector never refused an
    /// import in this phase; only the desktop hid the button. This pins both halves: the import
    /// is taken, and a code that reads the server's own match outranks one that infers it.
    /// </summary>
    [Fact]
    public async Task ACodePastedWhileConsentIsPendingIsTakenAndOutranksTheInferredOne()
    {
        _bed.Publish(_bed.CodeFromEveningA(CalibrationTrafficCases.QueueRequest));
        var pipeline = await _bed.ReadyPipelineAsync();

        var session = _bed.Start(pipeline);
        await Bed.FeedAndSettleAsync(pipeline, session, Bed.Before(Bed.Evening(), 124_000));
        Assert.Equal(SharedCalibrationPhase.AwaitingConsent, pipeline.CalibrationStatus().Shared.Phase);
        Assert.False(File.Exists(_bed.SharedProfilePath));

        // The friend's code, which reads the server's own match message.
        var better = _bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState);
        Assert.Equal(SharedImportOutcome.Applied, pipeline.ImportCalibrationCode(better.Code).Outcome);
        await Bed.FeedAndSettleAsync(pipeline, session, Bed.From(Bed.Before(Bed.Evening(), 200_000), 124_000));

        // It binds without asking about queue inference at all, because it does not infer.
        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        var bound = Assert.Single(
            pipeline.CalibrationStatus().Shared.Candidates,
            candidate => candidate.Status == SharedCandidateStatus.InUse);
        Assert.Equal(better.Sha[..12], bound.Sha12);
        Assert.NotEqual(CalibrationMatchSource.QueueRequest, bound.MatchSource);
        Assert.Null(new SettingsRepository(_bed.Db.Database, _bed.Db.Clock)
            .GetSetting(SharedCalibrationSession.QueueConsentSetting));
    }

    [Fact]
    public async Task AConsentSettingThatCannotBeReadAsksAgainInsteadOfFailing()
    {
        // A damaged value: a key and a stamp .NET cannot read as text; it reopens the question, never stands as consent.
        new SettingsRepository(_bed.Db.Database, _bed.Db.Clock).SetSetting(
            SharedCalibrationSession.QueueConsentSetting,
            "{\"\\ud800\":\"2026-09-01T00:00:00.000Z\",\"cn/" + Bed.Build + "\":\"\\udc00\"}");
        _bed.Publish(_bed.CodeFromEveningA(CalibrationTrafficCases.QueueRequest));
        var pipeline = await _bed.ReadyPipelineAsync();

        var session = _bed.Start(pipeline);
        await Bed.FeedAndSettleAsync(pipeline, session, Bed.Before(Bed.Evening(pop: false), 200_000));

        Assert.Equal(SharedCalibrationPhase.AwaitingConsent, pipeline.CalibrationStatus().Shared.Phase);
        Assert.Equal(SharedConsentOutcome.Accepted, pipeline.AcceptSharedQueueInference());
        await Bed.Idle(pipeline);

        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        var remembered = new SettingsRepository(_bed.Db.Database, _bed.Db.Clock).GetSetting(SharedCalibrationSession.QueueConsentSetting);
        Assert.Contains("cn/" + Bed.Build, remembered, StringComparison.Ordinal);
        Assert.DoesNotContain("\\ud", remembered, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public async Task APastedCodeBindsTheSameWayAndAnotherBuildsCodeIsRefusedWithAReason()
    {
        var pipeline = _bed.Pipeline(_bed.Services(fetch: false));
        pipeline.Refresh(Bed.Game());
        var code = _bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState);

        var otherBuild = pipeline.ImportCalibrationCode(Bed.Encode(code.Payload with { GameBuild = Bed.OtherBuild }).Code);
        Assert.Equal(SharedImportOutcome.NotApplicable, otherBuild.Outcome);
        Assert.Equal("OTHER_BUILD", otherBuild.Reason);
        Assert.Contains(Bed.OtherBuild, otherBuild.Message, StringComparison.Ordinal);
        Assert.DoesNotContain("0x", otherBuild.Message, StringComparison.OrdinalIgnoreCase);

        var otherTemplate = pipeline.ImportCalibrationCode(Bed.Encode(code.Payload with { TemplateSha256 = new string('1', 64) }).Code);
        Assert.Equal("OTHER_TEMPLATE", otherTemplate.Reason);

        var garbage = pipeline.ImportCalibrationCode("MRC1.???");
        Assert.Equal(SharedImportOutcome.Malformed, garbage.Outcome);
        Assert.Matches("[\\u4e00-\\u9fff]", garbage.Message);
        Assert.Equal(SharedCalibrationPhase.None, pipeline.CalibrationStatus().Shared.Phase);

        var applied = pipeline.ImportCalibrationCode(code.Code);
        Assert.Equal(SharedImportOutcome.Applied, applied.Outcome);
        Assert.Equal(code.Sha, applied.CodeSha256);
        Assert.Equal(SharedCandidateSource.Manual, Assert.Single(pipeline.CalibrationStatus().Shared.Candidates).Source);

        var session = _bed.Start(pipeline);
        await Bed.FeedAndSettleAsync(pipeline, session, Bed.Before(Bed.Evening(), 200_000));

        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        Assert.Equal(RunState.EnteredDuty, pipeline.RunState);
        Assert.Empty(_bed.Transport.Requests);
    }

    [Theory]
    [InlineData("setting-off")]
    [InlineData("disarm")]
    [InlineData("build-change")]
    [InlineData("service-stop")]
    public async Task AnInterruptedDownloadIsCancelledAndItsLateResultIgnored(string how)
    {
        _bed.Publish(_bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState));
        using var entered = new SemaphoreSlim(0);
        var release = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var held = 0;
        CancellationToken seen = default;
        _bed.Transport.BeforeAnswer = async (_, token) =>
        {
            if (Interlocked.Exchange(ref held, 1) != 0)
            {
                return;
            }

            seen = token;
            entered.Release();
            await release.Task.ConfigureAwait(false); // Deliberately ignores cancellation: the answer arrives late.
        };
        var pipeline = _bed.Pipeline(_bed.Services());

        pipeline.Refresh(Bed.Game());
        Assert.True(await entered.WaitAsync(TimeSpan.FromSeconds(30)));
        switch (how)
        {
            case "setting-off":
                pipeline.ApplySharedCalibrationSetting(false);
                break;
            case "disarm":
                pipeline.ApplyCalibrationSetting(false);
                break;
            case "build-change":
                pipeline.Refresh(Bed.Game(Bed.OtherBuild));
                break;
            default:
                pipeline.StopSharedCalibration();
                break;
        }

        Assert.True(seen.IsCancellationRequested);
        release.SetResult();
        await Bed.Idle(pipeline);

        var shared = pipeline.CalibrationStatus().Shared;
        Assert.Empty(shared.Candidates);
        Assert.NotEqual(SharedCalibrationPhase.Verifying, shared.Phase);
    }

    /// <summary>
    /// Audit 2026-11-03, E-2: a candidate dropped while its profile is being written - the setting switched off,
    /// 不用共享的, the service stopping - leaves no document behind on the build's one path, so the next catalogue read
    /// or restart does not adopt a code the player turned away or that was never committed.
    /// </summary>
    [Theory]
    [InlineData("setting-off")]
    [InlineData("player-refusal")]
    [InlineData("service-stop")]
    public async Task ACandidateDroppedWhileItsProfileIsWrittenLeavesNoProfileBehind(string how)
    {
        _bed.Publish(_bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState));
        var pipeline = await _bed.ReadyPipelineAsync();
        using var writing = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        _bed.HoldReload(writing, release);
        var session = _bed.Start(pipeline);
        try
        {
            Bed.Feed(pipeline, session, Bed.Before(Bed.Evening(), 30_000));
            Assert.True(writing.Wait(TimeSpan.FromSeconds(30)));
            Assert.True(File.Exists(_bed.SharedProfilePath));
            switch (how)
            {
                case "setting-off":
                    pipeline.ApplySharedCalibrationSetting(false);
                    break;
                case "player-refusal":
                    pipeline.RejectSharedCalibration();
                    break;
                default:
                    pipeline.StopSharedCalibration();
                    break;
            }
        }
        finally
        {
            release.Set();
            await Bed.Idle(pipeline);
            _bed.BeforeReload = null;
        }

        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
        Assert.False(File.Exists(_bed.SharedProfilePath));
        Assert.NotEqual(ProfileOrigin.Shared, _bed.DiskSelect()(Bed.Game()).Origin);
        Assert.NotEqual(ProfileOrigin.Shared, pipeline.Current.Origin);
    }

    [Fact]
    public async Task TheKillSwitchMeansTheTransportIsNeverCalled()
    {
        _bed.Environment = name => name == SharedCalibrationClient.DisableVariable ? "1" : null;
        _bed.Publish(_bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState));

        var pipeline = await _bed.ReadyPipelineAsync();
        Assert.Equal(SharedCheckOutcome.Started, pipeline.CheckSharedCalibrationNow());
        await Bed.Idle(pipeline);

        Assert.Empty(_bed.Transport.Requests);
        var shared = pipeline.CalibrationStatus().Shared;
        Assert.Equal(SharedFetchStatus.Disabled, shared.LastFetchStatus);
        Assert.Equal(SharedCalibrationPhase.None, shared.Phase);
        Assert.Empty(shared.Candidates);
    }

    [Fact]
    public async Task TheSettingIsOnByDefaultPersistsAndOffMeansNoDownloadButImportStillWorks()
    {
        var settings = new SettingsRepository(_bed.Db.Database, _bed.Db.Clock);
        Assert.True(CaptureSettingsStore.Read(settings).SharedCalibrationEnabled);

        var applied = CaptureSettingsStore.Apply(settings, new CaptureSettingsUpdate { SharedCalibrationEnabled = false });

        Assert.False(applied.SharedCalibrationEnabled);
        Assert.False(CaptureSettingsStore.Read(settings).SharedCalibrationEnabled);
        Assert.Equal("false", settings.GetSetting(CaptureSettingsStore.SharedCalibrationSetting));
        Assert.True(applied.AutoCalibrationEnabled);

        var code = _bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState);
        _bed.Publish(code);
        var pipeline = await _bed.ReadyPipelineAsync();

        Assert.Empty(_bed.Transport.Requests);
        Assert.Equal(SharedCheckOutcome.Disabled, pipeline.CheckSharedCalibrationNow());
        Assert.Equal(SharedImportOutcome.Applied, pipeline.ImportCalibrationCode(code.Code).Outcome);

        pipeline.ApplySharedCalibrationSetting(true);
        await Bed.Idle(pipeline);
        Assert.NotEmpty(_bed.Transport.Requests);
    }

    [Fact]
    public async Task ServicesATestBuildsForItselfNeverScheduleADownload()
    {
        var inert = new CalibrationServices(
            _ => Bed.Template,
            _bed.DiskSelect,
            (draft, template, build, now) => LocalProfileWriter.Prepare(draft, template, build, now, _bed.LocalRoot));
        Assert.False(inert.SharedFetchWired);

        var pipeline = await _bed.ReadyPipelineAsync(inert);

        Assert.Equal(SharedCheckOutcome.Disabled, pipeline.CheckSharedCalibrationNow());
        Assert.Equal(SharedCalibrationPhase.None, pipeline.CalibrationStatus().Shared.Phase);
        Assert.Throws<InvalidOperationException>(() => inert.WriteSharedProfile(new SharedProfileBuildResult(SharedProfileBuildStatus.Built)));
    }

    // ------------------------------------------------------------------ claims are given back

    // The two claims shared calibration holds while work runs off the pipeline's gate - "a download is running" and
    // "a candidate is being written" - are given back however that work ends. A throw nobody foresaw used to leave
    // either set for the rest of the arm: every later 立即检查 answered "already fetching", or the candidate that passed
    // never bound again (audit 2026-10-03, unclosed suspicions under OE).

    [Fact]
    public async Task ADownloadThatThrowsBeforeItIsClaimedDoesNotBlockTheNextCheck()
    {
        var services = _bed.Services();
        var real = services.FetchSharedCalibration;
        var calls = 0;
        services = services with
        {
            // The first answer carries a code with no payload, which nothing downstream expects.
            FetchSharedCalibration = (region, build, template, token) => Interlocked.Increment(ref calls) == 1
                ? Task.FromResult(Bed.Fetched(
                    SharedFetchStatus.Ok,
                    new SharedCalibrationCandidate(
                        new string('a', 64), "MRC1.unexpected", null!, 1, Bed.Confirmed, SharedCalibrationIndexTests.Commit())))
                : real(region, build, template, token),
        };
        _bed.Publish(_bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState));
        var pipeline = await _bed.ReadyPipelineAsync(services);
        Assert.Equal(1, calls);
        Assert.Empty(pipeline.CalibrationStatus().Shared.Candidates);

        _bed.Db.Clock.Elapsed += SharedCalibrationSession.ManualCheckInterval;
        Assert.Equal(SharedCheckOutcome.Started, pipeline.CheckSharedCalibrationNow());
        await Bed.Idle(pipeline);

        Assert.Equal(2, calls);
        Assert.Single(pipeline.CalibrationStatus().Shared.Candidates);
    }

    [Fact]
    public async Task ABindThatThrowsBeforeItIsCommittedLetsTheCandidateBindInTheNextSession()
    {
        _bed.Publish(_bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState));
        var thrown = 0;
        _bed.BeforeReload = () =>
        {
            if (Interlocked.Exchange(ref thrown, 1) == 0)
            {
                throw new KeyNotFoundException("the catalogue reload failed in a way nothing foresaw");
            }
        };
        var pipeline = await _bed.ReadyPipelineAsync();

        var login = Bed.Before(Bed.Evening(), 30_000);
        _bed.Play(pipeline, login, hour: 0);
        await Bed.Idle(pipeline);
        Assert.Equal(1, thrown);
        Assert.NotEqual(ProfileOrigin.Shared, pipeline.Refresh(Bed.Game()).Origin);

        var session = _bed.Start(pipeline);
        await Bed.FeedAndSettleAsync(pipeline, session, login, hour: 24);

        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        Assert.Equal(SharedCandidateStatus.InUse, Assert.Single(pipeline.CalibrationStatus().Shared.Candidates).Status);
    }

    /// <summary>
    /// Review 2026-12-16 (low): the verified code is to bind into the counting session, but the session row will not take
    /// its id just then. It is selected all the same, and its staging is kept and fed until the row takes the id after a
    /// later message: the duty matched and entered before the bind is still recorded in this session, whole, instead of
    /// the session recording nothing more until the next one - as a swap the session row refused is retried (review
    /// 2026-12-14, item 5).
    /// </summary>
    [Fact]
    public async Task ABindTheSessionRowRefusedGoesAheadAfterALaterMessageWithItsStaging()
    {
        _bed.Publish(_bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState));
        var pipeline = await _bed.ReadyPipelineAsync();
        var session = _bed.Start(pipeline);
        var evening = Bed.Evening().ToArray();
        SessionRowRefusesProfiles(refuse: true);

        await Bed.FeedAndSettleAsync(pipeline, session, Bed.Before(evening, 200_000));

        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        Assert.Null(new CaptureSessionRepository(_bed.Db.Database).Get(session)!.ProtocolProfileId);
        Assert.Empty(_bed.RunsOf(session));

        SessionRowRefusesProfiles(refuse: false);
        Bed.Feed(pipeline, session, Bed.From(evening, 200_000));

        Assert.Equal(Bed.SharedProfileId, new CaptureSessionRepository(_bed.Db.Database).Get(session)!.ProtocolProfileId);
        var run = Assert.Single(_bed.RunsOf(session));
        Assert.Equal(9, run.MentorRouletteId);
        Assert.NotNull(run.EnteredAtUtc);
        Assert.NotNull(run.EndedAtUtc);
        Assert.NotNull(pipeline.CalibrationStatus().Shared.BoundAtUtc);
    }

    /// <summary>Makes every change of a capture session's profile fail, the way a write the database refuses fails.</summary>
    private void SessionRowRefusesProfiles(bool refuse)
    {
        using var command = _bed.Db.Database.CreateCommand();
        command.CommandText = refuse
            ? "CREATE TRIGGER refuse_session_profile BEFORE UPDATE OF protocol_profile_id ON capture_sessions " +
              "BEGIN SELECT RAISE(ABORT, 'synthetic session row failure'); END;"
            : "DROP TRIGGER refuse_session_profile;";
        command.ExecuteNonQuery();
    }

    // ---------------------------------- adopting the shared profile the selection holds ----
    // B2a review finding 2: SharedCalibrationSession.Retains only answers a question, and the shared
    // profile the selection holds is adopted - its code recovered and registered for verification - by
    // SharedCalibrationSession.Sync, which every arm of calibration ends with.

    private (SharedCode Code, ProtocolProfile Profile) SharedProfileOnDisk()
    {
        var code = _bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState);
        var built = Bed.BuildSharedProfile(code.Payload);
        SharedProfileFiles.Write(built, _bed.SharedRoot);
        return (code, built.Profile!);
    }

    [Fact]
    public void RetainsIsAQueryAndSyncIsWhereTheSelectedSharedProfileIsAdopted()
    {
        var (code, profile) = SharedProfileOnDisk();
        var selection = new ProfileSelection(
            ProfileCompatibilityStatus.Verified, profile.ToBinding(), profile, Region.Cn, Bed.Build, "selected", ProfileOrigin.Shared);
        var host = new RecordingHost(selection, new SharedContext(
            new SharedKey(Region.Cn, Bed.Build, Bed.TemplateSha, 1), Bed.Template, selection, null));
        var session = new SharedCalibrationSession(new object(), host, _bed.Services(fetch: false), _bed.Db.Clock, null, enabled: false);
        var untouched = session.Signature();

        Assert.True(session.Retains(selection));
        Assert.True(session.Retains(selection));

        Assert.Equal(untouched, session.Signature());
        Assert.Null(session.Snapshot().ProfileId);
        Assert.Empty(host.Registered);

        session.Sync();

        var adopted = session.Snapshot();
        Assert.Equal(profile.ProfileId, adopted.ProfileId);
        Assert.Equal(code.Sha[..12], Assert.Single(adopted.Candidates).Sha12);
        Assert.Equal(new[] { code.Sha }, host.Registered);
        Assert.True(session.Retains(selection));
    }

    [Fact]
    public void EveryPathThatArmsCalibrationBesideASharedProfileWatchesItUnderItsCode()
    {
        var (code, _) = SharedProfileOnDisk();
        var pipeline = _bed.Pipeline(_bed.Services(fetch: false));
        Assert.Equal(ProfileOrigin.Shared, pipeline.Refresh(Bed.Game()).Origin);

        pipeline.ApplyCalibrationSetting(false);
        Assert.False(pipeline.CalibrationArmed);
        pipeline.ApplyCalibrationSetting(true);

        Assert.True(pipeline.CalibrationArmed);
        var inUse = Assert.Single(pipeline.CalibrationStatus().Shared.Candidates);
        Assert.Equal(code.Sha[..12], inUse.Sha12);
        Assert.Equal(SharedCandidateStatus.InUse, inUse.Status);
    }

    /// <summary>Just enough of the pipeline to watch what the session asks of it.</summary>
    private sealed class RecordingHost : ISharedCalibrationHost
    {
        private readonly ProfileSelection _selection;
        private readonly SharedContext _context;

        public RecordingHost(ProfileSelection selection, SharedContext context)
        {
            _selection = selection;
            _context = context;
        }

        public List<string> Registered { get; } = new();

        SharedContext? ISharedCalibrationHost.SharedContext() => _context;

        ProfileSelection ISharedCalibrationHost.SharedSelection() => _selection;

        CalibrationSnapshot? ISharedCalibrationHost.SharedEvidence() => null;

        void ISharedCalibrationHost.RegisterSharedCandidate(DeclaredCandidate candidate)
        {
            if (!Registered.Contains(candidate.CandidateId))
            {
                Registered.Add(candidate.CandidateId);
            }
        }

        void ISharedCalibrationHost.UnregisterSharedCandidate(string candidateId) => Registered.Remove(candidateId);

        bool ISharedCalibrationHost.HasFinishedSharedRun(string profileId, DateTimeOffset? sinceUtc) => false;

        bool ISharedCalibrationHost.SharedRunInFlight() => false;

        SharedBindResult ISharedCalibrationHost.CommitSharedBind(SharedBindRequest request) =>
            throw new InvalidOperationException("nothing binds in this test");

        void ISharedCalibrationHost.UnbindSharedProfile(string profileId) =>
            throw new InvalidOperationException("nothing is withdrawn in this test");

        int ISharedCalibrationHost.FlagSharedRecords(string profileId, DateTimeOffset? sinceUtc, string reason) =>
            throw new InvalidOperationException("nothing is withdrawn in this test");

        void ISharedCalibrationHost.SharedRetentionFinished(string profileId, bool matchFromQueue) =>
            throw new InvalidOperationException("nothing is proven in this test");

        void ISharedCalibrationHost.ReselectAfterSharedChange(Func<GameProcessDetection, ProfileSelection> select) =>
            throw new InvalidOperationException("nothing is withdrawn in this test");

        void ISharedCalibrationHost.SharedCalibrationChanged()
        {
        }
    }
}
