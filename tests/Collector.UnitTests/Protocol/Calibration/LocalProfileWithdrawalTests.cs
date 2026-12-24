using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Pipeline;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Protocol.Sharing;
using MentorRecorder.Collector.Storage.Repositories;
using Bed = MentorRecorder.Collector.UnitTests.SharedCalibrationTestBed;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// A local profile this machine calibrated for itself is never looked at again once it binds -
/// a shared one is watched and can be withdrawn, a local one had nothing. The real machine's
/// 1.2.0 bug is what that costs: a VERIFIED local profile whose CONTENT_FINDER_POP was really
/// the retainer bell's list, so opening the bell announced a match and the next opening cancelled
/// it, and the evening's real matches were never recorded at all. These tests pin the way out:
/// live traffic that disproves a learned announcement withdraws it, marks what it recorded for
/// review, and puts calibration back to work.
/// </summary>
public sealed class LocalProfileWithdrawalTests : IDisposable
{
    private readonly Bed _bed = new();
    private readonly List<(Region Region, string GameBuild)> _retired = new();

    public void Dispose() => _bed.Dispose();

    // ------------------------------------------------------------------ helpers

    /// <summary>The bed's services with the local-profile seams wired and the retirement watched.</summary>
    /// <param name="select">Selector the reload hands back; the bed's own by default.</param>
    private CalibrationServices Services(Func<GameProcessDetection, ProfileSelection>? select = null)
    {
        var services = _bed.Services(fetch: false).WithLocalProfilesIn(_bed.LocalRoot);
        var retire = services.RetireLocalProfile;
        return services with
        {
            ReloadSelect = select is null ? services.ReloadSelect : () => select,
            RetireLocalProfile = (region, build, suffix) =>
            {
                _retired.Add((region, build));
                retire(region, build, suffix);
            },
        };
    }

    /// <summary>
    /// What the player really did: opened the retainer bell. Ten rows of the declared shape inside
    /// one second, each carrying its own slot number where the profile reads the roulette id.
    /// </summary>
    /// <param name="at">Session time of the first row.</param>
    private static IEnumerable<DecodedMessage> BellRows(long at) =>
        Enumerable.Range(0, 10).Select(slot => Bed.Announced((byte)slot, at + slot));

    /// <summary>The same list against a profile that reads the match off the queue reply's state.</summary>
    /// <param name="at">Session time of the first row.</param>
    private static IEnumerable<DecodedMessage> ReplyRows(long at) =>
        Enumerable.Range(0, 10).Select(slot => CalibrationObserverTests.Message(
            MessageDirection.Inbound, CalibrationTrafficCases.Reply,
            CalibrationObserverTests.Bytes(40, (9, 3), (16, (byte)slot)), at + slot));

    /// <summary>The same list against a profile that stands the player's own queue request in for a match.</summary>
    /// <param name="at">Session time of the first row.</param>
    private static IEnumerable<DecodedMessage> RequestRows(long at) =>
        Enumerable.Range(0, 10).Select(slot => CalibrationObserverTests.Message(
            MessageDirection.Outbound, CalibrationTrafficCases.Request,
            CalibrationObserverTests.Bytes(24, (0, (byte)slot)), at + slot));

    /// <summary>Login, a mentor match, the duty, and another roulette two minutes later.</summary>
    private static DecodedMessage[] OrdinaryEvening() => CalibrationObserverTests.Cluster(5_000, 5000)
        .Append(Bed.Announced(9, 60_000))
        .Concat(CalibrationObserverTests.Cluster(65_000, 1039))
        .Concat(CalibrationObserverTests.Cluster(125_000, 5000))
        .Append(Bed.Announced(2, 190_000))
        .OrderBy(message => message.Mono)
        .ToArray();

    // ------------------------------------------------------------------ the withdrawal

    [Fact]
    public void ALocalAnnouncementTheTrafficDisprovesWithdrawsItself()
    {
        _bed.WriteLocalProfile(CalibrationTrafficCases.Announcement);
        var pipeline = _bed.Pipeline(Services());
        pipeline.Refresh(Bed.Game());
        Assert.Equal(ProfileOrigin.Local, pipeline.Current.Origin);
        Assert.Equal(ProfileStatus.Verified, pipeline.Current.Status);

        // One match recorded under the profile before the traffic catches it out.
        var session = _bed.Start(pipeline);
        Bed.Feed(pipeline, session, new[] { Bed.Announced(9, 50_000) });
        var recorded = Assert.Single(_bed.RunsOf(session));
        Assert.False(recorded.PendingReview);

        Bed.Feed(pipeline, session, BellRows(100_000));

        Assert.NotEqual(ProfileStatus.Verified, pipeline.Current.Status);
        Assert.Equal((Region.Cn, Bed.Build), Assert.Single(_retired));
        Assert.False(File.Exists(_bed.LocalProfilePath));
        Assert.True(File.Exists(_bed.LocalProfilePath + LocalProfileFiles.RetiredSuffix));

        // Calibration is observing again, not idle and not done, so this build can be learned afresh.
        Assert.True(pipeline.CalibrationArmed);
        Assert.Equal(CalibrationState.Observing, pipeline.CalibrationStatus().State);

        // The run it left in flight is closed, and everything it recorded is marked for review.
        Assert.Equal(RunState.Idle, pipeline.RunState);
        Assert.Null(pipeline.GetCurrentRun().Run);
        var flagged = new RunRepository(_bed.Db.Database).Get(recorded.RunId)!;
        Assert.True(flagged.PendingReview);
        Assert.NotNull(flagged.EndedAtUtc);
        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);

        // And the opcode is refused for the rest of this process: a whole evening that would have
        // named it again infers the match from the queue instead.
        _bed.Play(pipeline, CalibrationTrafficCases.Traffic(CalibrationTrafficCases.Announcement), hour: 1);
        var status = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Ready, status.State);
        Assert.DoesNotContain(status.Events, item => string.Equals(item.Kind, "pop", StringComparison.Ordinal));
    }

    /// <summary>
    /// Audit 2026-10-20, D1-2. A local profile id names the build, not one file: confirming an upgrade of
    /// a queue-inferred profile rewrites the file under the same id. When the upgraded version is then
    /// disproved, only what that version recorded is marked for review; a run the earlier version made
    /// days before stands, and is not told it came from a profile the traffic disproved.
    /// </summary>
    [Fact]
    public void ADisprovedVersionMarksOnlyWhatThatVersionRecorded()
    {
        _bed.WriteLocalProfile(CalibrationTrafficCases.QueueRequest);
        var provisional = _bed.Pipeline(Services());
        provisional.Refresh(Bed.Game());
        var earlier = _bed.Start(provisional);
        Bed.Feed(provisional, earlier, new[]
            {
                CalibrationObserverTests.Message(MessageDirection.Outbound, CalibrationTrafficCases.Request,
                    CalibrationObserverTests.Bytes(24, (0, 9)), 60_000),
            }
            .Concat(CalibrationObserverTests.Cluster(65_000, 1039)), hour: 1);
        provisional.OnCaptureStopped(earlier, CaptureEndReason.UserStop);
        var before = Assert.Single(_bed.RunsOf(earlier));
        Assert.False(before.PendingReview);

        // Two hours after that run the player confirmed the upgrade: the same id, written anew.
        LocalProfileWriter.Write(
            CalibrationTrafficCases.Derive(CalibrationTrafficCases.Announcement), Bed.Template, Bed.Build,
            Bed.Confirmed.AddHours(2), _bed.LocalRoot);
        _bed.Db.Clock.UtcNow = Bed.Confirmed.AddHours(2.5);
        var upgraded = _bed.Pipeline(Services());
        upgraded.Refresh(Bed.Game());
        var later = _bed.Start(upgraded);
        Bed.Feed(upgraded, later, new[] { Bed.Announced(9, 50_000) }, hour: 3);
        var after = Assert.Single(_bed.RunsOf(later));
        Assert.Equal(before.ProtocolProfileId, after.ProtocolProfileId);

        Bed.Feed(upgraded, later, BellRows(100_000), hour: 3);

        var runs = new RunRepository(_bed.Db.Database);
        Assert.True(runs.Get(after.RunId)!.PendingReview);
        Assert.False(runs.Get(before.RunId)!.PendingReview);
    }

    [Fact]
    public void ARejectedPopOpcodeIsNeverProposedAgainInThisProcess()
    {
        var coordinator = new CalibrationCoordinator();
        coordinator.Arm(Bed.Template, Region.Cn, Bed.Build);
        coordinator.Begin("calibration-session");
        coordinator.RejectPopOpcode(CalibrationTrafficCases.Announce);
        foreach (var message in CalibrationTrafficCases.Traffic(CalibrationTrafficCases.Announcement))
        {
            coordinator.Accept(message);
        }

        coordinator.Stop();

        var draft = coordinator.CurrentDraft()!;
        Assert.NotEqual(CalibrationMatchSource.Announcement, draft.MatchSource);
        Assert.DoesNotContain(draft.Messages, message => message.Opcode == CalibrationTrafficCases.Announce);
    }

    // ------------------------------------------------------------------ what the watch leaves alone

    [Fact]
    public void TheSameBurstAgainstAShippedProfileChangesNothing()
    {
        var shipped = Path.Combine(_bed.Root, "shipped");
        _bed.WriteLocalProfile(CalibrationTrafficCases.Announcement, root: shipped);
        var selector = new ProfileSelector(ProfileCatalog.LoadMerged(shipped, _bed.LocalRoot, _bed.SharedRoot));
        ProfileSelection Select(GameProcessDetection game) => selector.Select(game.Region, game.GameBuild);
        var pipeline = new LiveProtocolPipeline(
            _bed.Db.Database, _bed.Db.Clock, new LiveEventBus(_bed.Db.Clock), Select, null, Services(Select));
        pipeline.Refresh(Bed.Game());
        Assert.Equal(ProfileOrigin.Shipped, pipeline.Current.Origin);

        var session = _bed.Start(pipeline);
        Bed.Feed(pipeline, session, BellRows(100_000));

        Assert.Empty(_retired);
        Assert.Equal(ProfileStatus.Verified, pipeline.Current.Status);
    }

    [Fact]
    public void TheSameBurstAgainstALocalProfileWithASelectorChangesNothing()
    {
        _bed.WriteLocalProfile(CalibrationTrafficCases.ReplyState);
        var pipeline = _bed.Pipeline(Services());
        pipeline.Refresh(Bed.Game());
        Assert.Equal(ProfileOrigin.Local, pipeline.Current.Origin);

        var session = _bed.Start(pipeline);
        Bed.Feed(pipeline, session, ReplyRows(100_000));

        Assert.Empty(_retired);
        Assert.Equal(ProfileStatus.Verified, pipeline.Current.Status);
    }

    [Fact]
    public void TheSameBurstAgainstAQueueInferredLocalProfileChangesNothing()
    {
        _bed.WriteLocalProfile(CalibrationTrafficCases.QueueRequest);
        var pipeline = _bed.Pipeline(Services());
        pipeline.Refresh(Bed.Game());
        Assert.Equal(ProfileOrigin.Local, pipeline.Current.Origin);
        Assert.True(pipeline.Current.ProfileId is not null);

        var session = _bed.Start(pipeline);
        Bed.Feed(pipeline, session, RequestRows(100_000));

        Assert.Empty(_retired);
        Assert.Equal(ProfileStatus.Verified, pipeline.Current.Status);
    }

    [Fact]
    public void OrdinaryPlayAgainstALocalAnnouncementProfileWithdrawsNothing()
    {
        _bed.WriteLocalProfile(CalibrationTrafficCases.Announcement);
        var pipeline = _bed.Pipeline(Services());
        pipeline.Refresh(Bed.Game());

        var session = _bed.Play(pipeline, OrdinaryEvening(), hour: 0);

        Assert.Empty(_retired);
        Assert.Equal(ProfileStatus.Verified, pipeline.Current.Status);
        var run = Assert.Single(_bed.RunsOf(session));
        Assert.Equal(9, run.MentorRouletteId);
        Assert.False(run.PendingReview);
    }

    // ------------------------------------------------------------------ failure paths

    [Fact]
    public void DisprovedProfileIsRetiredEvenWhenItsLastRunStillNeedsTheStopWrite()
    {
        _bed.WriteLocalProfile(CalibrationTrafficCases.Announcement);
        var pipeline = _bed.Pipeline(Services());
        pipeline.Refresh(Bed.Game());
        var session = _bed.Start(pipeline);
        // The second sighting opens the match. The third distinct roulette disproves the
        // declaration before the non-mentor pop could cancel that match itself.
        Bed.Feed(pipeline, session, new[] { Bed.Announced(2, 50_000), Bed.Announced(9, 50_010) });
        var recorded = Assert.Single(_bed.RunsOf(session));
        Assert.Equal(RunState.MentorMatched, pipeline.RunState);
        var disproved = Bed.Announced(3, 50_020);
        _bed.Db.Clock.UtcNow = disproved.ObservedAtUtc;
        using var command = _bed.Db.Database.CreateCommand();
        command.CommandText = """
            CREATE TRIGGER reject_stop BEFORE INSERT ON run_events
            WHEN NEW.event_type = 'CAPTURE_STOPPED' BEGIN SELECT RAISE(ABORT, 'stop refused'); END;
            """;
        command.ExecuteNonQuery();
        Assert.Throws<InvalidOperationException>(() => Bed.Feed(pipeline, session, new[] { disproved }));
        Assert.True(File.Exists(_bed.LocalProfilePath + LocalProfileFiles.RetiredSuffix));
        Assert.NotEqual(ProfileStatus.Verified, pipeline.Current.Status);
        Assert.True(pipeline.IsTrackingRun(recorded.RunId));
        Assert.Null(new RunRepository(_bed.Db.Database).Get(recorded.RunId)!.EndedAtUtc);

        command.CommandText = "DROP TRIGGER reject_stop";
        command.ExecuteNonQuery();
        _bed.Db.Clock.UtcNow = disproved.ObservedAtUtc.AddMinutes(1);
        pipeline.OnCaptureStopped(session, CaptureEndReason.Error);
        var ended = Assert.Single(_bed.RunsOf(session));
        Assert.Equal(RunResult.CancelledBeforeEntry, ended.Result);
        Assert.Equal(disproved.ObservedAtUtc, ended.EndedAtUtc);
        Assert.True(ended.PendingReview);
        Assert.Single(new RunEventRepository(_bed.Db.Database).ListForRun(ended.RunId),
            e => e.EventType == "CAPTURE_STOPPED");
    }

    [Fact]
    public void TheWithdrawalSurvivesARetirementAndAReloadThatThrow()
    {
        _bed.WriteLocalProfile(CalibrationTrafficCases.Announcement);
        var services = _bed.Services(fetch: false) with
        {
            RetireLocalProfile = (_, _, _) => throw new IOException("the profile file is held open"),
            ReloadSelect = () => throw new InvalidOperationException("the profile directory cannot be read"),
        };
        var pipeline = _bed.Pipeline(services);
        pipeline.Refresh(Bed.Game());
        var session = _bed.Start(pipeline);

        Bed.Feed(pipeline, session, BellRows(100_000));

        // The profile stops recording whatever the disk answers; only putting it away is lost.
        Assert.NotEqual(ProfileStatus.Verified, pipeline.Current.Status);
        Assert.Equal(RunState.Idle, pipeline.RunState);
        Assert.True(File.Exists(_bed.LocalProfilePath));
        Assert.True(pipeline.CalibrationArmed);
        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);

        // Review 2026-12-14, item 41: with no catalogue to re-read, the selector the pipeline started with is still
        // the one in force, and it still lists the file. The next selection must not hand the withdrawn profile back.
        Assert.NotEqual(ProfileStatus.Verified, pipeline.Refresh(Bed.Game()).Status);
        Assert.NotEqual(ProfileOrigin.Local, pipeline.Current.Origin);
    }

    /// <summary>
    /// The likelier disk failure: the file is held open, so it cannot be renamed, but the directory
    /// still lists it. The reloaded catalogue then offers the very profile the traffic has just
    /// disproved, and binding it again would replay the whole fault at the next bell opening.
    /// </summary>
    [Fact]
    public void AProfileThatCannotBePutAwayIsStillNotBoundAgain()
    {
        _bed.WriteLocalProfile(CalibrationTrafficCases.Announcement);
        var services = _bed.Services(fetch: false) with
        {
            RetireLocalProfile = (_, _, _) => throw new IOException("the profile file is held open"),
        };
        var pipeline = _bed.Pipeline(services);
        pipeline.Refresh(Bed.Game());
        var session = _bed.Start(pipeline);

        Bed.Feed(pipeline, session, BellRows(100_000));

        Assert.True(File.Exists(_bed.LocalProfilePath));
        Assert.NotEqual(ProfileStatus.Verified, pipeline.Current.Status);
        Assert.Equal(CalibrationState.Observing, pipeline.CalibrationStatus().State);
        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
    }

    /// <summary>
    /// Audit 2026-10-03 ODp-4. The selectors shared calibration hands over are reloaded straight off
    /// the disk. A bind the reloaded catalogue refused used to keep that selector anyway, and so did
    /// the reselect after a shared withdrawal; either way the next selection handed back the local
    /// profile the traffic had disproved, because its file could not be put away.
    /// </summary>
    [Fact]
    public void AProfileThatCannotBePutAwayIsNotBoundAgainThroughASharedSelector()
    {
        _bed.WriteLocalProfile(CalibrationTrafficCases.Announcement);
        var services = _bed.Services(fetch: false) with
        {
            RetireLocalProfile = (_, _, _) => throw new IOException("the profile file is held open"),
        };
        var pipeline = _bed.Pipeline(services);
        pipeline.Refresh(Bed.Game());
        var session = _bed.Start(pipeline);
        Bed.Feed(pipeline, session, BellRows(100_000));
        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
        Assert.True(File.Exists(_bed.LocalProfilePath));
        var host = (ISharedCalibrationHost)pipeline;

        // A shared bind the reloaded catalogue does not stand behind changes nothing.
        var refused = host.CommitSharedBind(new SharedBindRequest("cn.shared.refused", _bed.DiskSelect(), null));
        Assert.Equal(SharedBindOutcome.NotSelected, refused.Outcome);
        Assert.NotEqual(ProfileStatus.Verified, pipeline.Refresh(Bed.Game()).Status);

        // Nor does the reselect after a shared profile was withdrawn.
        host.ReselectAfterSharedChange(_bed.DiskSelect());
        Assert.NotEqual(ProfileStatus.Verified, pipeline.Current.Status);
        Assert.NotEqual(ProfileStatus.Verified, pipeline.Refresh(Bed.Game()).Status);
    }

    /// <summary>
    /// Audit 2026-10-03 ODp-5. The machine a withdrawal takes down has read the player's job this
    /// session; the profile bound in its place inside the same session starts from what that machine
    /// knew, not from what the previous session carried in (nothing, on the first one).
    /// </summary>
    [Fact]
    public void AProfileBoundAfterAWithdrawalKeepsTheJobReadThisSession()
    {
        _bed.WriteLocalProfile(CalibrationTrafficCases.Announcement);
        var code = _bed.CodeFromEveningA(CalibrationTrafficCases.ReplyState);
        _bed.WriteSharedProfile(code.Payload);
        var pipeline = _bed.Pipeline(Services());
        Assert.Equal(ProfileOrigin.Local, pipeline.Refresh(Bed.Game()).Origin);
        var session = _bed.Start(pipeline);

        Bed.Feed(pipeline, session, CalibrationObserverTests.Cluster(5_000, 5000, job: 24));
        Bed.Feed(pipeline, session, BellRows(100_000));
        Assert.Equal(ProfileOrigin.Shared, pipeline.Current.Origin);
        Assert.Equal(ProfileStatus.Verified, pipeline.Current.Status);

        Bed.Feed(pipeline, session, CalibrationObserverTests.QueueAndPop(200_000, 9, 210_000));

        var run = Assert.Single(_bed.RunsOf(session), item => item.ProtocolProfileId == pipeline.Current.ProfileId);
        Assert.Equal(24, run.JobId);
        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
    }

    /// <summary>
    /// The other side of ODp-4: a local profile id names a build, not a file version, so the profile the
    /// player calibrates afresh after a withdrawal carries the withdrawn one's id. The confirmation is the
    /// player vouching for the new file; a later shared reselect must still find it.
    /// </summary>
    [Fact]
    public void AProfileCalibratedAfreshAfterAWithdrawalSurvivesASharedReselect()
    {
        _bed.WriteLocalProfile(CalibrationTrafficCases.Announcement);
        var pipeline = _bed.Pipeline(Services());
        pipeline.Refresh(Bed.Game());
        var session = _bed.Start(pipeline);
        Bed.Feed(pipeline, session, BellRows(100_000));
        pipeline.OnCaptureStopped(session, CaptureEndReason.UserStop);
        Assert.NotEqual(ProfileStatus.Verified, pipeline.Current.Status);

        _bed.Play(pipeline, CalibrationTrafficCases.Traffic(CalibrationTrafficCases.Announcement), hour: 1);
        var offered = pipeline.CalibrationStatus();
        Assert.Equal(CalibrationState.Ready, offered.State);
        var confirmed = pipeline.ConfirmCalibration(Bed.AllCorrect(offered));
        Assert.Equal(ProfileStatus.Verified, pipeline.Current.Status);

        ((ISharedCalibrationHost)pipeline).ReselectAfterSharedChange(_bed.DiskSelect());

        Assert.Equal(ProfileStatus.Verified, pipeline.Current.Status);
        Assert.Equal(confirmed.ProfileId, pipeline.Current.ProfileId);
        Assert.Equal(ProfileOrigin.Local, pipeline.Current.Origin);
    }
}
