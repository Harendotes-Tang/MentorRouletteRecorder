using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.StateMachine;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Domain.Events;
using MentorRecorder.Collector.Replay;
using MentorRecorder.Collector.Storage;
using MentorRecorder.Collector.Storage.Repositories;
using Microsoft.Data.Sqlite;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Recovery;

namespace MentorRecorder.Collector.IntegrationTests;

/// <summary>
/// What happens when the Collector dies mid-run and starts again.
///
/// Rule under test: an unfinished run becomes INTERRUPTED and pending review, never COMPLETED.
/// Recovery never infers an outcome it did not observe.
/// </summary>
[Collection(CollectorProcessCollection.Name)]
public sealed class CrashRecoveryTests : IDisposable
{
    private readonly CollectorProcessFixture _collector;
    private readonly TempDirectory _directory = new("RecoveryIt");
    private readonly string _databasePath;

    public CrashRecoveryTests(CollectorProcessFixture collector)
    {
        _collector = collector;
        _databasePath = _directory.Combine("recovery.db");
    }

    /// <summary>Opens the test database with its default settings and runs <paramref name="write"/> in one transaction.</summary>
    private void Seed(Action<SqliteDatabase, SqliteTransaction> write)
    {
        using var database = SqliteDatabase.Open(_databasePath, SystemClock.Instance);
        new SettingsRepository(database, SystemClock.Instance).EnsureDefaults();
        database.RunInTransaction(tx => write(database, tx));
    }

    [Fact]
    public void ALeaseInAnotherLogonPreventsRecoveryBeforeThePipeIsReady()
    {
        var runId = SeedUnfinishedRun();
        var pipeName = "MentorRecorder.test." + Guid.NewGuid().ToString("N") + ".v1";
        // Simulate another logon: only the machine-wide event is visible. Neither the local
        // event nor the pipe exists yet, and the active session must not be mistaken for a crash.
        var name = Program.MachineServeLeaseName(pipeName);
        Assert.StartsWith(@"Global\", name, StringComparison.Ordinal);
        using var lease = new EventWaitHandle(false, EventResetMode.ManualReset, name, out var created);
        Assert.True(created);

        var (exitCode, _, _) = CollectorProcessFixture.RunToCompletion(
            "--serve", "--db", _databasePath, "--pipe", pipeName.ToUpperInvariant(), "--json");

        Assert.Equal(Program.ExitCodeAlreadyRunning, exitCode);
        Assert.False(File.Exists(_directory.Combine("logs", Program.ServePidFileNameFor(pipeName))));
        using var database = SqliteDatabase.Open(_databasePath, SystemClock.Instance);
        var run = new RunRepository(database).Get(runId)!;
        Assert.Equal(RunResult.Unknown, run.Result);
        Assert.False(run.PendingReview);
        Assert.Equal(1, run.Revision);
        Assert.Null(new CaptureSessionRepository(database).Get(run.CaptureSessionId!)!.EndedAtUtc);
        Assert.Equal(1, new RunRevisionRepository(database).ListForRun(runId, 1, 50).Total);
    }

    /// <summary>
    /// Writes a run that is still in flight, exactly as a process that died between the duty
    /// finder pop and the duty result would have left it.
    /// </summary>
    /// <param name="sessionEnded">
    /// Whether the capture session row was closed before the process went away. A session can
    /// be closed while a run under it stays open, so recovery keys off the run, not the
    /// session (docs/state-machine.md section 3.9).
    /// </param>
    private string SeedUnfinishedRun(bool sessionEnded = false)
    {
        var runId = Guid.NewGuid().ToString("D");
        var sessionId = Guid.NewGuid().ToString("D");
        var matched = new DateTimeOffset(2026, 9, 3, 20, 0, 0, TimeSpan.Zero);

        Seed((database, tx) =>
        {
            new CaptureSessionRepository(database).Insert(
                new CaptureSession
                {
                    CaptureSessionId = sessionId,
                    StartedAtUtc = matched.AddMinutes(-5),
                    EndedAtUtc = sessionEnded ? matched.AddMinutes(2) : null,
                    EndReason = sessionEnded ? CaptureEndReason.Unknown : null,
                    CollectorVersion = Program.Version,
                    ProfileStatus = ProfileStatus.Unverified,
                },
                tx);

            new RunRepository(database).Insert(
                new MentorRun
                {
                    RunId = runId,
                    Revision = 1,
                    CaptureSessionId = sessionId,
                    MentorRouletteId = 42,
                    ContentId = 900001,
                    JobId = 19,
                    JobName = "骑士",
                    Role = Role.Tank,
                    MatchedAtUtc = matched,
                    EnteredAtUtc = matched.AddMinutes(1),
                    Result = RunResult.Unknown,
                    DetectionConfidence = DetectionConfidence.Medium,
                    Source = RunSource.AutoNetwork,
                    CreatedAtUtc = matched,
                    UpdatedAtUtc = matched,
                },
                tx);

            new RunRevisionRepository(database).Append(
                new RunRevision
                {
                    RevisionId = Guid.NewGuid().ToString("D"),
                    RunId = runId,
                    Revision = 1,
                    ChangedAtUtc = matched,
                    ChangeKind = ChangeKind.CreateAuto,
                    Actor = RevisionActor.System,
                    Changes = new[] { new RunFieldChange("result", null, "UNKNOWN") },
                },
                tx);
        });

        return runId;
    }

    /// <summary>
    /// Writes a run that a CN-style profile finished by design: the duty ended, the profile
    /// could observe the ending but not its outcome, so the row is UNKNOWN with
    /// pending_review = 1 and a real ended_at_utc (docs/state-machine.md section 3.10).
    /// </summary>
    private string SeedFinishedUnknownRun()
    {
        var runId = Guid.NewGuid().ToString("D");
        var sessionId = Guid.NewGuid().ToString("D");
        var matched = new DateTimeOffset(2026, 9, 3, 21, 0, 0, TimeSpan.Zero);

        Seed((database, tx) =>
        {
            new CaptureSessionRepository(database).Insert(
                new CaptureSession
                {
                    CaptureSessionId = sessionId,
                    StartedAtUtc = matched.AddMinutes(-5),
                    CollectorVersion = Program.Version,
                    ProfileStatus = ProfileStatus.Verified,
                },
                tx);

            new RunRepository(database).Insert(
                new MentorRun
                {
                    RunId = runId,
                    Revision = 1,
                    CaptureSessionId = sessionId,
                    MentorRouletteId = 42,
                    ContentId = 900001,
                    MatchedAtUtc = matched,
                    EnteredAtUtc = matched.AddMinutes(1),
                    EndedAtUtc = matched.AddMinutes(26),
                    DurationMs = 1_500_000,
                    Result = RunResult.Unknown,
                    DetectionConfidence = DetectionConfidence.Low,
                    PendingReview = true,
                    Source = RunSource.AutoNetwork,
                    CreatedAtUtc = matched,
                    UpdatedAtUtc = matched.AddMinutes(26),
                },
                tx);
        });

        return runId;
    }

    /// <summary>
    /// The whole shipping CN profile ends its runs as UNKNOWN + pending review. Recovery must
    /// look at whether a run is still open, never at its result alone, or every finished
    /// mentor roulette is rewritten to INTERRUPTED on the next start.
    /// </summary>
    [Fact]
    public void Restart_LeavesAFinishedUnknownRunAlone_AndStillRecoversTheOpenOne()
    {
        var finished = SeedFinishedUnknownRun();
        var open = SeedUnfinishedRun();

        using var host = CollectorHost.Open(_databasePath, SystemClock.Instance);

        Assert.Equal(open, Assert.Single(host.Recovery.RecoveredRunIds));

        var untouched = host.Runs.Get(finished)!;
        Assert.Equal(RunResult.Unknown, untouched.Result);
        Assert.Equal(DetectionConfidence.Low, untouched.DetectionConfidence);
        Assert.True(untouched.PendingReview);
        Assert.Equal(1, untouched.Revision);
        Assert.DoesNotContain(host.Events.ListForRun(finished), item => item.EventType == "PROCESS_RESTART");

        var recovered = host.Runs.Get(open)!;
        Assert.Equal(RunResult.Interrupted, recovered.Result);
        Assert.True(recovered.PendingReview);
    }

    [Fact]
    public void Restart_MarksAnUnfinishedRunInterruptedAndPendingReview()
    {
        var runId = SeedUnfinishedRun();

        using var host = CollectorHost.Open(_databasePath, SystemClock.Instance);

        Assert.Equal(1, host.Recovery.RecoveredCount);
        Assert.Equal(runId, Assert.Single(host.Recovery.RecoveredRunIds));

        var run = host.Runs.Get(runId)!;
        Assert.Equal(RunResult.Interrupted, run.Result);
        Assert.Equal(DetectionConfidence.Low, run.DetectionConfidence);
        Assert.True(run.PendingReview);
        Assert.NotNull(run.EndedAtUtc);
        Assert.Equal(2, run.Revision);

        Assert.Equal(1, host.Statistics.GetDashboard().UnfinishedPendingReview);
    }

    /// <summary>
    /// The offline replay tool closes its capture session while leaving the run it was driving
    /// open, as does a process that closes its session row and then dies. Such a run is
    /// unfinished work whatever its session row says.
    /// </summary>
    [Fact]
    public void Restart_RecoversAnOpenRun_EvenWhenItsSessionWasAlreadyClosed()
    {
        var runId = SeedUnfinishedRun(sessionEnded: true);

        using var host = CollectorHost.Open(_databasePath, SystemClock.Instance);

        Assert.Equal(runId, Assert.Single(host.Recovery.RecoveredRunIds));
        Assert.Equal(RunResult.Interrupted, host.Runs.Get(runId)!.Result);
    }

    [Fact]
    public void Restart_NeverInfersACompletion()
    {
        var runId = SeedUnfinishedRun();

        using var host = CollectorHost.Open(_databasePath, SystemClock.Instance);

        Assert.NotEqual(RunResult.Completed, host.Runs.Get(runId)!.Result);
        Assert.Equal(0, host.Statistics.GetDashboard().CompletedCount);
    }

    [Fact]
    public void Restart_AppendsAProcessRestartEventAndAnAuditRevision()
    {
        var runId = SeedUnfinishedRun();

        using var host = CollectorHost.Open(_databasePath, SystemClock.Instance);

        var events = host.Events.ListForRun(runId);
        var marker = Assert.Single(events, item => item.EventType == "PROCESS_RESTART");
        Assert.Equal(RunState.InterruptedPendingReview, marker.ToState);
        Assert.Equal(DetectionConfidence.Low, marker.Confidence);

        var chain = host.Revisions.ListForRun(runId, 1, 50);
        Assert.Equal(2, chain.Total);
        Assert.Equal(RevisionActor.System, chain.Items[1].Actor);
        Assert.False(string.IsNullOrWhiteSpace(chain.Items[1].Reason));
    }

    [Fact]
    public void RestartingTwice_DoesNotReInsertTheMarkerOrRecoverAgain()
    {
        var runId = SeedUnfinishedRun();

        using (var first = CollectorHost.Open(_databasePath, SystemClock.Instance))
        {
            Assert.Equal(1, first.Recovery.RecoveredCount);
        }

        using var second = CollectorHost.Open(_databasePath, SystemClock.Instance);

        // The run is no longer UNKNOWN, so there is nothing left to recover, and the
        // PROCESS_RESTART marker is deduplicated by its event key regardless.
        Assert.Equal(0, second.Recovery.RecoveredCount);
        Assert.Single(second.Events.ListForRun(runId), item => item.EventType == "PROCESS_RESTART");
        Assert.Equal(2, second.Runs.Get(runId)!.Revision);
    }

    [Fact]
    public void Restart_ClosesTheOpenCaptureSession()
    {
        SeedUnfinishedRun();

        using var host = CollectorHost.Open(_databasePath, SystemClock.Instance);

        Assert.Equal(1, host.Recovery.ClosedSessionCount);
        Assert.DoesNotContain(
            host.Database.Read(_ => host.Sessions.ListOpen(null)),
            session => session.CaptureSessionId != host.CaptureSessionId);
    }

    [Fact]
    public void Restart_LeavesACompletedRunAlone()
    {
        var databasePath = _directory.Combine("completed.db");
        var fixturePath = Path.Combine(
            AppContext.BaseDirectory, "Fixtures", "synthetic-completed-v1.fixture.json");
        FixtureReplayRunner.Run(fixturePath, databasePath);

        using var host = CollectorHost.Open(databasePath, SystemClock.Instance);

        Assert.Equal(0, host.Recovery.RecoveredCount);
        var run = Assert.Single(host.Runs.Query(null, null, 1, 50).Items);
        Assert.Equal(RunResult.Completed, run.Result);
        Assert.False(run.PendingReview);
    }

    [Fact]
    public void RecoveredRun_CanOnlyBecomeCompletedThroughAHumanCorrection()
    {
        var runId = SeedUnfinishedRun();
        using var host = CollectorHost.Open(_databasePath, SystemClock.Instance);

        var outcome = host.Mutations.CorrectRun(new Domain.Mutations.CorrectRunCommand(
            Guid.NewGuid().ToString("D"),
            runId,
            2,
            "当时其实打完了，只是程序崩了",
            new Domain.Mutations.RunChangeSet
            {
                Specified = new HashSet<string>(StringComparer.Ordinal)
                {
                    Domain.Mutations.RunFields.Result,
                    Domain.Mutations.RunFields.EndedAtUtc,
                },
                Result = RunResult.Completed,
                EndedAtUtc = new DateTimeOffset(2026, 9, 3, 20, 31, 0, TimeSpan.Zero),
            }));

        var run = host.Runs.Get(runId)!;
        Assert.Equal(3, outcome.Revision);
        Assert.Equal(RunResult.Completed, run.Result);
        Assert.True(run.ManuallyCorrected);
        Assert.False(run.PendingReview);
        Assert.Equal(0, host.Statistics.GetDashboard().UnfinishedPendingReview);
    }

    [Fact]
    public void BoundedDedup_StaysBoundedAcrossOneHundredThousandEvents()
    {
        var machine = new MentorRunStateMachine(
            ProfileBinding.Synthetic("synthetic/v1", 42),
            new StateMachineOptions { DedupCapacity = 4096 });

        var session = Guid.NewGuid().ToString("D");
        var start = new DateTimeOffset(2026, 9, 3, 0, 0, 0, TimeSpan.Zero);

        for (var index = 0; index < 100_000; index++)
        {
            machine.Handle(new TimeoutTick
            {
                Key = new EventKey(session, PacketDirection.None, "TIMEOUT_TICK", index, null, "tick-" + index),
                ObservedAtUtc = start.AddMilliseconds(index),
                Mono = TimeSpan.FromMilliseconds(index),
            });
        }

        Assert.Equal(4096, machine.DedupSetCount);
        Assert.Equal(0, machine.DuplicateCount);

        // Replaying the tail is still recognised as duplicated.
        var duplicate = machine.Handle(new TimeoutTick
        {
            Key = new EventKey(session, PacketDirection.None, "TIMEOUT_TICK", 99_999, null, "tick-99999"),
            ObservedAtUtc = start.AddMilliseconds(99_999),
            Mono = TimeSpan.FromMilliseconds(99_999),
        });

        Assert.True(duplicate.Duplicate);
        Assert.Equal(4096, machine.DedupSetCount);
    }

    // -------------------------------------------------------- recovery across processes ----
    // Crash recovery from the outside in: a real Collector process leaves a run unfinished, a
    // real Collector process starts again over the same database, and a real client asks it
    // what happened.
    //
    // CrashRecoveryTests covers the rule in process. This file adds what only a
    // second process can show: the state survives a process boundary, a client connecting to the
    // restarted server is told the truth, and a further restart changes nothing.
    //
    // The unfinished run is produced by driving the shipping `--replay-decoded` mode over the
    // `synthetic_offset_oob` fixture, which stops mid-duty by design: the field that would end
    // the run reads past the end of its payload, the parser refuses it, and the run stays in
    // ENTERED_DUTY with `result = UNKNOWN`. That is a real process exiting with real
    // unfinished work rather than a hand-written row.

    [Fact]
    public async Task ARunLeftUnfinishedByADeadProcessComesBackAsInterruptedAndPendingReview()
    {
        var databasePath = _directory.Combine("recovery.db");
        var runId = SeedUnfinishedRunInAnotherProcess(databasePath);

        // ---- first restart: the recovery pass runs before the pipe is even created -------
        await using var first = await _collector.ServeAsync(databasePath);
        Assert.Equal(1, first.RecoveredRuns);

        await using (var client = await first.ConnectAsync())
        {
            var rows = (await client.SendAsync("QueryRuns", new JsonObject())).Require()["items"]!
                .AsArray();
            var run = Assert.Single(rows)!.AsObject();

            Assert.Equal(runId, run["run_id"]!.GetValue<string>());
            Assert.Equal("INTERRUPTED", run["result"]!.GetValue<string>());
            Assert.True(run["pending_review"]!.GetValue<bool>());
            Assert.Equal("LOW", run["detection_confidence"]!.GetValue<string>());
            Assert.Equal(2, run["revision"]!.GetValue<int>());

            // Recovery never infers a completion.
            Assert.NotEqual("COMPLETED", run["result"]!.GetValue<string>());
        }

        await first.KillAsync();

        // ---- second restart: nothing left to recover, and nothing changes ---------------
        await using var second = await _collector.ServeAsync(databasePath);
        Assert.Equal(0, second.RecoveredRuns);

        await using (var client = await second.ConnectAsync())
        {
            var rows = (await client.SendAsync("QueryRuns", new JsonObject())).Require()["items"]!
                .AsArray();
            var run = Assert.Single(rows)!.AsObject();

            Assert.Equal("INTERRUPTED", run["result"]!.GetValue<string>());
            Assert.True(run["pending_review"]!.GetValue<bool>());

            // Still revision 2: a second restart must not append a second correction.
            Assert.Equal(2, run["revision"]!.GetValue<int>());

            var revisions = (await client.SendAsync(
                    "GetRunRevisions", new JsonObject { ["run_id"] = runId }))
                .Require();
            Assert.Equal(2, revisions["page_info"]!["total"]!.GetValue<int>());
        }

        await second.KillAsync();

        // The PROCESS_RESTART marker carries a stable event key, so two restarts leave one
        // event, not two. Read it from the file once both servers are gone.
        using var database = SqliteDatabase.Open(databasePath, SystemClock.Instance);
        var trail = new RunEventRepository(database).ListForRun(runId);
        Assert.Single(trail, item => item.EventType == CrashRecoveryService.EventType);
        Assert.Equal(
            RunState.InterruptedPendingReview,
            Assert.Single(trail, item => item.EventType == CrashRecoveryService.EventType).ToState);
    }

    /// <summary>
    /// A client that subscribes <em>after</em> the Collector has started still learns about the
    /// runs the startup recovery pass repaired.
    ///
    /// <c>CollectorHost.Open</c> runs recovery before <c>PipeServer</c> exists, so no client can
    /// be subscribed when those events are published. <c>LiveEventBus</c> retains its most recent
    /// events and replays them into each new subscription; without that the Desktop would only
    /// find a recovered run by re-querying. The subscriber here arrives late on purpose.
    /// </summary>
    [Fact]
    public async Task ARecoveredRunReachesAClientThatSubscribesAfterStartup()
    {
        var databasePath = _directory.Combine("live.db");
        var runId = SeedUnfinishedRunInAnotherProcess(databasePath);

        await using var serving = await _collector.ServeAsync(databasePath);
        Assert.Equal(1, serving.RecoveredRuns);

        // Connecting only now: the recovery pass finished before this process had a pipe at
        // all, let alone a client on it.
        await using var subscriber = await serving.ConnectAsync();
        var log = new FrameLog(subscriber);

        var acknowledgement =
            (await subscriber.SendAsync("SubscribeLiveEvents", new JsonObject())).Require();
        Assert.True(Guid.TryParseExact(
            acknowledgement["subscription_id"]!.GetValue<string>(), "D", out _));

        // Two events: the corrected run, and the hint that cached statistics are now stale.
        await log.WaitForEventsAsync(
            events => events.Length >= 1, "the recovered run never reached the subscriber", TimeSpan.FromSeconds(15));
        await log.WaitForEventsAsync(
            events => events.Length >= 2,
            "the statistics-invalidated hint never reached the subscriber",
            TimeSpan.FromSeconds(15));

        var delivered = log.Events();

        var updated = Assert.Single(
            delivered, payload => payload["kind"]!.GetValue<string>() == "run_updated");
        Assert.Equal("RunUpdated", updated["event_type"]!.GetValue<string>());
        Assert.Equal(runId, updated["run"]!["run_id"]!.GetValue<string>());
        Assert.Equal("INTERRUPTED", updated["run"]!["result"]!.GetValue<string>());
        Assert.True(updated["run"]!["pending_review"]!.GetValue<bool>());
        Assert.Equal("LOW", updated["run"]!["detection_confidence"]!.GetValue<string>());

        var invalidated = Assert.Single(
            delivered, payload => payload["kind"]!.GetValue<string>() == "stats_invalidated");
        Assert.False(string.IsNullOrWhiteSpace(invalidated["message"]!.GetValue<string>()));

        // Replayed events are ordinary events and carry no marker: $defs/LiveEvent is
        // additionalProperties:false in v1, so there is nowhere legal to put one. They do carry
        // an unbroken sequence, which is how a client distinguishes a replay from a gap.
        var sequences = delivered
            .Select(payload => payload["sequence"]!.GetValue<long>())
            .OrderBy(value => value)
            .ToArray();
        Assert.Equal(sequences[0] + sequences.Length - 1, sequences[^1]);

        await serving.KillAsync();
    }

    /// <summary>
    /// Runs the real Collector executable in <c>--replay-decoded</c> mode over a fixture that
    /// stops mid-duty, and returns the id of the run it left behind.
    /// </summary>
    private string SeedUnfinishedRunInAnotherProcess(string databasePath)
    {
        var result = CollectorProcessFixture.RunToCompletion(
            "--replay-decoded",
            Path.Combine(AppContext.BaseDirectory, "Fixtures", "decoded", "synthetic_offset_oob.decoded.json"),
            "--profile",
            SyntheticProfile.Path,
            "--db",
            databasePath);

        Assert.Equal(0, result.ExitCode); // BOUNDARY-ALLOW(INJ-009): ExitCode of the fixture's ProcessResult record, not a Process member

        using var database = SqliteDatabase.Open(databasePath, SystemClock.Instance);
        var runs = new RunRepository(database);
        var run = Assert.Single(runs.Query(null, null, 1, 50).Items);

        // Precondition: the exited process really did leave an unfinished run.
        Assert.Equal(RunResult.Unknown, run.Result);
        Assert.False(run.PendingReview);
        Assert.NotNull(run.CaptureSessionId);
        return run.RunId;
    }

    // Windows can hold a WAL handle briefly; the temp cleaner will get it.
    public void Dispose() => _directory.Dispose();
}
