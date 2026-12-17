using System.Text.Json.Nodes;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Events;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Decoded;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Evidence survives a restart of the Collector: what the observer has learned is persisted,
/// so installing a new version or restarting the software does not throw it away and cost the
/// player another evening of play to collect it again.
/// </summary>
public sealed class CalibrationEvidenceStoreTests : IDisposable
{
    private const string Build = "2026.09.01.0000.0000";
    private const string TemplateSha = "template-sha";

    /// <summary>The session id the shared traffic helpers stamp their messages with.</summary>
    private const string FirstSession = "calibration-session";

    private readonly TempDirectory _root = TempDirectory.Reserve();

    public void Dispose() => _root.Dispose();

    private string FilePath => _root.Combine(CalibrationEvidenceStore.FileNameFor(Region.Cn, Build));

    private static CalibrationSnapshot Observe(IEnumerable<DecodedMessage> traffic) =>
        CalibrationTrafficCases.Observe(traffic);

    /// <summary>A coordinator armed for the build; its session is begun by the test.</summary>
    private static CalibrationCoordinator Armed()
    {
        var coordinator = new CalibrationCoordinator();
        coordinator.Arm(CalibrationObserverTests.Template(), Region.Cn, Build);
        return coordinator;
    }

    /// <summary>Hands the traffic to the coordinator in the order given.</summary>
    private static void Feed(CalibrationCoordinator coordinator, IEnumerable<DecodedMessage> traffic)
    {
        foreach (var message in traffic)
        {
            coordinator.Accept(message);
        }
    }

    /// <summary>The Collector starting again: a coordinator armed for the build, carrying what the file holds.</summary>
    private CalibrationCoordinator Restarted()
    {
        var restarted = Armed();
        restarted.Carry(CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha));
        return restarted;
    }

    /// <summary>
    /// The marker-offset evening observed, its announcement opcode then disproved by the traffic, and the
    /// evidence saved when the capture stops.
    /// </summary>
    private void SaveAnEveningWhoseAnnouncementTheTrafficDisproved()
    {
        var coordinator = Armed();
        coordinator.Begin(FirstSession);
        Feed(coordinator, CalibrationTrafficCases.Traffic(CalibrationTrafficCases.MarkerOffset));
        Assert.Equal(CalibrationMatchSource.MarkerOffset, coordinator.CurrentDraft()!.MatchSource);
        coordinator.RejectPopOpcode(CalibrationTrafficCases.Announce);
        coordinator.Stop();
        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, coordinator.Evidence()!));
    }

    [Fact]
    public void SameBuildCnAndTcEvidenceCanBeSavedAndDeletedIndependently()
    {
        var snapshot = Observe(CalibrationObserverTests.Session1());
        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, snapshot));
        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Tc, Build, TemplateSha, snapshot));
        Assert.NotEqual(CalibrationEvidenceStore.FileNameFor(Region.Cn, Build),
            CalibrationEvidenceStore.FileNameFor(Region.Tc, Build));
        Assert.StartsWith("tc.", CalibrationEvidenceStore.FileNameFor(Region.Tc, Build));
        CalibrationEvidenceStore.Delete(_root.Path, Region.Tc, Build);
        Assert.Null(CalibrationEvidenceStore.Load(_root.Path, Region.Tc, Build, TemplateSha));
        Assert.NotNull(CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha));
        Assert.Throws<ArgumentException>(() => CalibrationEvidenceStore.FileNameFor(Region.Unknown, Build));
    }

    /// <summary>
    /// docs/privacy-boundary.md section 4.4. Elevated, the evidence is saved, read and deleted in the data directory as
    /// before; through a junction an ordinary program put where the <c>calibration</c> folder is, nothing is read,
    /// written or deleted, and what it points to stays as it was.
    /// </summary>
    [Fact]
    public void ElevatedEvidenceIsKeptInPlaceButNeverThroughAJunctionedFolder()
    {
        using var root = new PinnedDataRoot("CalibrationEvidenceStore");
        var snapshot = Observe(CalibrationObserverTests.Session1());
        var plain = root.Combine(CalibrationEvidenceStore.DirectoryName);
        Assert.True(CalibrationEvidenceStore.Save(plain, Region.Cn, Build, TemplateSha, snapshot));
        Assert.NotNull(CalibrationEvidenceStore.Load(plain, Region.Cn, Build, TemplateSha));
        CalibrationEvidenceStore.Delete(plain, Region.Cn, Build);
        Assert.Equal("NO_FILE", CalibrationEvidenceStore.Explain(plain, Region.Cn, Build, TemplateSha));

        Assert.True(CalibrationEvidenceStore.Save(root.Protected, Region.Cn, Build, TemplateSha, snapshot));
        var before = root.ProtectedContents();
        var linked = root.Combine("linked");
        Junction.Create(linked, root.Protected);

        Assert.Null(CalibrationEvidenceStore.Load(linked, Region.Cn, Build, TemplateSha));
        Assert.Equal("UNREADABLE", CalibrationEvidenceStore.Explain(linked, Region.Cn, Build, TemplateSha));
        Assert.False(CalibrationEvidenceStore.Save(linked, Region.Tc, Build, TemplateSha, snapshot));
        Assert.ThrowsAny<IOException>(() => CalibrationEvidenceStore.Delete(linked, Region.Cn, Build));
        Assert.Equal(before, root.ProtectedContents());
    }

    /// <summary>
    /// A job reading that broke the constraints inside a burst disqualifies the shape for that
    /// burst, and the file has to say so, or a restart would turn a contradicted shape into a
    /// clean one and declare it.
    /// </summary>
    [Fact]
    public void AJobViolationInsideABurstSurvivesARestart()
    {
        var template = CalibrationObserverTests.Template();
        var before = Observe(CalibrationObserverTests.Session1().Concat(new[]
        {
            CalibrationObserverTests.Message(MessageDirection.Inbound, CalibrationObserverTests.JobOpcode,
                CalibrationObserverTests.Bytes(16, (0, 200)), 125_470),
        }));
        Assert.DoesNotContain(CalibrationDraft.Derive(before, template).Messages, message => message.Name == "PLAYER_JOB");

        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, before));
        var carried = CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha);

        Assert.NotNull(carried);
        Assert.Equal(1, carried!.Clusters[1].JobViolations[CalibrationObserverTests.JobOpcode]);
        Assert.Equal(new long[] { 21, 21 }, carried.Clusters[2].JobValues[CalibrationObserverTests.JobOpcode]);
        Assert.DoesNotContain(CalibrationDraft.Derive(carried, template).Messages, message => message.Name == "PLAYER_JOB");
    }

    /// <summary>
    /// Audit 2026-10-20, C-6. The player marked a line of the timeline wrong. The evidence was saved and
    /// carried over a restart, but what the player rejected lived in memory only, so the restarted
    /// Collector put the very same timeline to them again at once - while the card had told them it would
    /// check again after another roulette. What was rejected is kept with the evidence it was about.
    /// </summary>
    [Fact]
    public void AWrongVerdictSurvivesARestart()
    {
        var coordinator = Armed();
        coordinator.Begin(FirstSession);
        Feed(coordinator, CalibrationObserverTests.Session1());

        coordinator.Stop();
        var draft = coordinator.CurrentDraft()!;
        Assert.Equal(CalibrationState.Ready, coordinator.State);
        var verdicts = draft.Events.Where(item => item.RequiresConfirmation)
            .ToDictionary(item => item.EventId, _ => CalibrationVerdict.Correct);
        verdicts[draft.Events.First(item => item.Kind == "pop").EventId] = CalibrationVerdict.Wrong;
        Assert.Null(coordinator.Judge(verdicts));
        Assert.NotEqual(CalibrationState.Ready, coordinator.Snapshot().State);

        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, coordinator.Evidence()!));
        var restarted = Restarted();
        restarted.Begin("after-restart");

        Assert.NotEqual(CalibrationState.Ready, restarted.Snapshot().State);
    }

    /// <summary>
    /// Audit 2026-11-03, C-2. A pop opcode the traffic itself disproved stays refused when 清空校准进度
    /// is pressed after a restart, exactly as it does within one run
    /// (<c>CalibrationVerdictTests.ObservingAgainKeepsWhatTheTrafficDisproved</c>). The file kept it in
    /// one list with what the player rejected, and a restarted Collector could not tell the two apart.
    /// </summary>
    [Fact]
    public void APopOpcodeTheTrafficDisprovedSurvivesARestartAndObservingAgain()
    {
        SaveAnEveningWhoseAnnouncementTheTrafficDisproved();

        var restarted = Restarted();
        restarted.Begin(FirstSession);
        restarted.Discard(FirstSession);
        Feed(restarted, CalibrationTrafficCases.Traffic(CalibrationTrafficCases.MarkerOffset));

        Assert.NotEqual(CalibrationMatchSource.MarkerOffset, restarted.CurrentDraft()!.MatchSource);
    }

    /// <summary>
    /// Re-review 2026-11-03, RV1-3. The same, when 清空校准进度 is pressed before any session has begun: the
    /// Collector started in the tray with the game closed, calibration armed from the remembered install and
    /// the evidence carried but not yet adopted. The discard drops that evidence unread; what the traffic
    /// disproved must already have been kept.
    /// </summary>
    [Fact]
    public void APopOpcodeTheTrafficDisprovedSurvivesObservingAgainBeforeAnySessionBegins()
    {
        SaveAnEveningWhoseAnnouncementTheTrafficDisproved();

        var restarted = Restarted();
        restarted.Discard(null);
        restarted.Begin(FirstSession);
        Feed(restarted, CalibrationTrafficCases.Traffic(CalibrationTrafficCases.MarkerOffset));

        Assert.NotEqual(CalibrationMatchSource.MarkerOffset, restarted.CurrentDraft()!.MatchSource);
    }

    /// <summary>
    /// Re-review 2026-11-03, RV6-1. 清空校准进度 deletes the evidence file, and with no session running nothing wrote
    /// the disproved opcodes back: quitting, a reboot or a re-arm before the next session forgot them. What the pipeline
    /// now writes after the discard holds them, and nothing else of the discarded evidence.
    /// </summary>
    [Fact]
    public void WhatTheDiscardLeavesOnDiskKeepsTheDisprovedOpcodesAcrossTheNextRestart()
    {
        SaveAnEveningWhoseAnnouncementTheTrafficDisproved();

        // The Collector restarts with the game closed, and the player presses 清空校准进度 before any session.
        var discarding = Restarted();
        discarding.Discard(null);
        Assert.Null(discarding.Evidence());
        // What the pipeline does: delete the file, then write what the coordinator says must stay.
        CalibrationEvidenceStore.Delete(_root.Path, Region.Cn, Build);
        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, discarding.DisprovedOnly()!));
        var kept = CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha)!;
        Assert.Equal(0, kept.MessagesSeen);
        Assert.Empty(kept.Pairs);
        Assert.Empty(kept.Clusters);
        Assert.Empty(kept.FrequentOpcodes);
        Assert.Equal(new HashSet<ushort> { CalibrationTrafficCases.Announce }, kept.Rejections.PopOpcodes);
        Assert.Equal(new HashSet<ushort> { CalibrationTrafficCases.Announce }, kept.Rejections.DisprovedPopOpcodes);

        // And the Collector restarts again before any session began - where the player may press 清空 once more.
        var third = Restarted();
        third.Discard(null);
        third.Begin(FirstSession);
        Feed(third, CalibrationTrafficCases.Traffic(CalibrationTrafficCases.MarkerOffset));

        Assert.NotEqual(CalibrationMatchSource.MarkerOffset, third.CurrentDraft()!.MatchSource);
    }

    /// <summary>
    /// Audit 2026-11-03, C-4. The frequency gates count one session at a time now, so what an earlier
    /// session found to be ordinary traffic is kept with the evidence: after a restart, the movement
    /// packet is still not the queue before the new session has counted it past the ceiling again.
    /// </summary>
    [Fact]
    public void AnOpcodeOneSessionSawTooOftenStaysTooFrequentAfterARestart()
    {
        const ushort movement = 0xD001;
        const string afterRestart = "after-restart";
        var chatter = Enumerable.Range(0, CalibrationDraft.MaxCandidateOccurrences + 1)
            .Select(index => CalibrationObserverTests.Message(
                MessageDirection.Outbound, movement, CalibrationObserverTests.Bytes(24, (0, 200)), 10_000 + index * 20));
        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha,
            Observe(CalibrationObserverTests.Cluster(5_000, 5000).Concat(chatter))));
        var carried = CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha)!;
        Assert.Contains((PacketDirection.ClientToServer, movement), carried.FrequentOpcodes);

        var observer = new CalibrationObserver(CalibrationObserverTests.Template(), Region.Cn, afterRestart);
        observer.AdoptEvidence(carried);
        // The next evening's first queue, with a movement packet carrying the queued roulette between
        // the request and its echo; nothing has paired yet, so no request opcode is dominant.
        foreach (var message in new[]
                 {
                     CalibrationObserverTests.Message(
                         MessageDirection.Outbound, CalibrationTrafficCases.Request, CalibrationObserverTests.Bytes(24, (0, 2)), 300_000),
                     CalibrationObserverTests.Message(
                         MessageDirection.Outbound, movement, CalibrationObserverTests.Bytes(24, (0, 2)), 300_050),
                     CalibrationObserverTests.Message(
                         MessageDirection.Inbound, CalibrationTrafficCases.Reply,
                         CalibrationObserverTests.Bytes(40, (9, 5), (16, 2)), 300_120),
                 })
        {
            observer.Accept(message with { CaptureSessionId = afterRestart });
        }

        var pair = Assert.Single(observer.Snapshot().Pairs);
        Assert.Equal(CalibrationTrafficCases.Request, pair.RequestOpcode);
    }

    /// <summary>Every kind of rejection reads back as it was written; a file without any reads as none.</summary>
    [Fact]
    public void RejectionsRoundTripThroughTheFile()
    {
        var at = new DateTimeOffset(2026, 9, 9, 12, 2, 0, 123, TimeSpan.Zero);
        var rejections = new CalibrationRejections(
            new HashSet<ushort> { 0xC002 },
            new HashSet<MessageKey> { new(PacketDirection.ServerToClient, 0xA107, 456) })
        {
            TimedOpcodes = new HashSet<ushort> { 0xF00D },
            MatchStates = new[]
            {
                ((ushort)0xC002, (IReadOnlyList<CalibrationSelectorReading>)new[] { new CalibrationSelectorReading("finder_state", 3) }),
            },
            Requests = new HashSet<DateTimeOffset> { at },
            Entries = new HashSet<DateTimeOffset> { at.AddMinutes(1) },
            Exits = new HashSet<DateTimeOffset> { at.AddMinutes(2) },
            DisprovedPopOpcodes = new HashSet<ushort> { 0xC002 },
        };
        var plain = Observe(CalibrationObserverTests.Session1());
        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, plain));
        Assert.Same(CalibrationRejections.None, CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha)!.Rejections);
        Assert.DoesNotContain("rejections", File.ReadAllText(FilePath), StringComparison.Ordinal);

        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, plain with { Rejections = rejections }));
        var read = CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha)!.Rejections;

        Assert.Equal(rejections.PopOpcodes, read.PopOpcodes);
        Assert.Equal(rejections.ZoneKeys, read.ZoneKeys);
        Assert.Equal(rejections.TimedOpcodes, read.TimedOpcodes);
        var state = Assert.Single(read.MatchStates);
        Assert.Equal(0xC002, state.Opcode);
        Assert.True(CalibrationObserver.SameSelectors(rejections.MatchStates[0].Selectors, state.Selectors));
        Assert.Equal(rejections.Requests, read.Requests);
        Assert.Equal(rejections.Entries, read.Entries);
        Assert.Equal(rejections.Exits, read.Exits);
        Assert.Equal(rejections.DisprovedPopOpcodes, read.DisprovedPopOpcodes);
    }

    [Fact]
    public void EvidenceSurvivesARestartAndStillDerivesTheSameDraft()
    {
        var template = CalibrationObserverTests.Template();
        var before = Observe(CalibrationObserverTests.Session1());
        var expected = CalibrationDraft.Derive(before, template);

        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, before));
        var carried = CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha);

        Assert.NotNull(carried);
        var restored = new CalibrationObserver(template, Region.Cn, "session-two");
        restored.AdoptEvidence(carried!);
        var after = restored.Snapshot();

        Assert.Equal(before.Pairs.Count, after.Pairs.Count);
        Assert.Equal(before.Pops.Count, after.Pops.Count);
        Assert.Equal(before.Clusters.Count, after.Clusters.Count);
        Assert.Equal(before.MessagesSeen, after.MessagesSeen);
        Assert.Equal(before.OutsideCounts.Count, after.OutsideCounts.Count);
        Assert.Equal(before.Markers.Count, after.Markers.Count);
        Assert.Equal(before.FirstMessageAtUtc, after.FirstMessageAtUtc);
        Assert.Equal(before.LastMessageAtUtc, after.LastMessageAtUtc);

        // The invariant that matters: the same draft comes out the other side.
        var actual = CalibrationDraft.Derive(after, template);
        Assert.Equal(expected.Status, actual.Status);
        Assert.Equal(expected.MatchSource, actual.MatchSource);
        Assert.Equal(
            expected.Messages.Select(message => (message.Name, message.Opcode, message.ExpectedLength)),
            actual.Messages.Select(message => (message.Name, message.Opcode, message.ExpectedLength)));
        Assert.Equal(expected.Events.Select(item => item.Kind), actual.Events.Select(item => item.Kind));
    }

    [Fact]
    public void AnObserverCarriesOnCollectingAfterAdopting()
    {
        var template = CalibrationObserverTests.Template();
        // Everything except the duty the player has not finished yet.
        var firstEvening = CalibrationObserverTests.Session1()
            .Where(message => message.Mono < TimeSpan.FromMilliseconds(200_000))
            .ToArray();
        var before = Observe(firstEvening);
        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, before));

        var restored = new CalibrationObserver(template, Region.Cn, "session-two");
        restored.AdoptEvidence(CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha)!);
        foreach (var message in CalibrationObserverTests.Session1()
            .Where(message => message.Mono >= TimeSpan.FromMilliseconds(200_000))
            .OrderBy(message => message.Mono))
        {
            restored.Accept(message with { CaptureSessionId = "session-two" });
        }

        restored.Flush();
        var after = restored.Snapshot();

        // Adopting is a starting point, not a freeze: the evening carries on into the same
        // tables. (Whether the draft then completes also depends on the entry and the exit
        // sharing a capture session, which is a separate rule.)
        Assert.True(after.Clusters.Count > before.Clusters.Count);
        Assert.True(after.MessagesSeen > before.MessagesSeen);
        Assert.True(after.SessionCount >= 2);
        Assert.Equal(before.FirstMessageAtUtc, after.FirstMessageAtUtc);
        Assert.True(after.LastMessageAtUtc > before.LastMessageAtUtc);
    }

    /// <summary>
    /// The one failure mode persistence can invent. An observer that failed to adopt -
    /// unreadable file, changed template, anything - starts empty, and the periodic save must
    /// not write that emptiness over an evening's work.
    /// </summary>
    [Fact]
    public void APoorerSnapshotNeverOverwritesARicherOne()
    {
        var rich = Observe(CalibrationObserverTests.Session1());
        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, rich));

        var thin = Observe(CalibrationObserverTests.Cluster(5_000, 5000));
        Assert.True(thin.MessagesSeen < rich.MessagesSeen);
        Assert.False(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, thin));

        var kept = CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha);
        Assert.NotNull(kept);
        Assert.Equal(rich.MessagesSeen, kept!.MessagesSeen);
        Assert.Equal(rich.Clusters.Count, kept.Clusters.Count);
        Assert.Equal(rich.Pairs.Count, kept.Pairs.Count);
    }

    /// <summary>
    /// Discarding is the one legitimate way to end up with less, and it still works: the file is
    /// deleted first, so the next save has nothing to be poorer than.
    /// </summary>
    [Fact]
    public void AfterDiscardingASmallSnapshotIsWrittenNormally()
    {
        var rich = Observe(CalibrationObserverTests.Session1());
        CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, rich);
        CalibrationEvidenceStore.Delete(_root.Path, Region.Cn, Build);

        var thin = Observe(CalibrationObserverTests.Cluster(5_000, 5000));

        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, thin));
        Assert.Equal(
            thin.MessagesSeen,
            CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha)!.MessagesSeen);
    }

    /// <summary>
    /// The report must distinguish adopted evidence from a fresh start, or "it started over"
    /// stays a guess: an observer that adopted nothing reads carried = 0.
    /// </summary>
    [Fact]
    public void TheReportSaysHowMuchWasCarried()
    {
        var template = CalibrationObserverTests.Template();
        var before = Observe(CalibrationObserverTests.Session1());
        CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, before);

        var restored = new CalibrationObserver(template, Region.Cn, "session-two");
        restored.AdoptEvidence(CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha)!);

        Assert.Equal(
            before.MessagesSeen,
            CalibrationEvidenceSummary.From(restored.Snapshot(), template).Carried);
        Assert.Equal(0, CalibrationEvidenceSummary.From(before, template).Carried);
    }

    /// <summary>
    /// Why a run started from nothing. A report of carried = 0 alone reads the same whether the
    /// file was absent, written under another template, or unreadable, so the store has to name
    /// which of them it was.
    /// </summary>
    [Fact]
    public void TheStoreSaysWhyItHandedNothingOver()
    {
        Assert.Equal("NO_FILE", CalibrationEvidenceStore.Explain(_root.Path, Region.Cn, Build, TemplateSha));

        CalibrationEvidenceStore.Save(
            _root.Path, Region.Cn, Build, TemplateSha, Observe(CalibrationObserverTests.Session1()));

        Assert.Equal("OK", CalibrationEvidenceStore.Explain(_root.Path, Region.Cn, Build, TemplateSha));
        Assert.Equal("OTHER_TEMPLATE",
            CalibrationEvidenceStore.Explain(_root.Path, Region.Cn, Build, "a-different-template"));
        Assert.Equal("NO_FILE",
            CalibrationEvidenceStore.Explain(_root.Path, Region.Cn, "2026.10.01.0000.0000", TemplateSha));

        File.WriteAllText(FilePath, "{ no");
        Assert.Equal("UNREADABLE", CalibrationEvidenceStore.Explain(_root.Path, Region.Cn, Build, TemplateSha));
    }

    [Fact]
    public void EvidenceCollectedUnderAnotherTemplateIsNotAdopted()
    {
        var before = Observe(CalibrationObserverTests.Session1());
        CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, before);

        Assert.Null(CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, "a-different-template"));
        Assert.Null(CalibrationEvidenceStore.Load(_root.Path, Region.Cn, "2026.10.01.0000.0000", TemplateSha));
    }

    [Fact]
    public void ACorruptOrMissingFileIsSimplyNoEvidence()
    {
        Assert.Null(CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha));

        Directory.CreateDirectory(_root.Path);
        File.WriteAllText(FilePath, "{ not json");

        Assert.Null(CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha));
    }

    [Fact]
    public void DiscardingRemovesTheFileSoARestartDoesNotBringItBack()
    {
        var before = Observe(CalibrationObserverTests.Session1());
        CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, before);
        Assert.NotNull(CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha));

        CalibrationEvidenceStore.Delete(_root.Path, Region.Cn, Build);

        Assert.Null(CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha));
        CalibrationEvidenceStore.Delete(_root.Path, Region.Cn, Build); // Twice is not an error.
    }

    /// <summary>
    /// The timing tables are the slowest evidence of all to collect - they need two duties on two
    /// different roulettes - so losing them to a restart would cost the player the whole evening
    /// twice over. A sighting still waiting for a duty to explain it keeps waiting: the software
    /// stopping is not the window running out.
    /// </summary>
    [Fact]
    public void TheTimingTablesSurviveARestart()
    {
        var template = CalibrationObserverTests.Template();
        var before = Observe(CalibrationTrafficCases.Traffic(CalibrationTrafficCases.QueueRequestAnnounced));
        var announced = before.TimedShapes.Single(shape => shape.Opcode == CalibrationTrafficCases.Announce);
        Assert.True(announced.InQueue > 0);

        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, before));
        var carried = CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha);

        Assert.NotNull(carried);
        var restored = new CalibrationObserver(template, Region.Cn, "session-two");
        restored.AdoptEvidence(carried!);
        var after = restored.Snapshot();

        Assert.Equal(before.TimedShapes.Count, after.TimedShapes.Count);
        Assert.Equal(before.TimedDead.Count, after.TimedDead.Count);
        Assert.Equal(before.TimingOverflow, after.TimingOverflow);
        var carriedShape = after.TimedShapes.Single(shape => shape.Opcode == CalibrationTrafficCases.Announce);
        Assert.Equal(
            (announced.Length, announced.Total, announced.InQueue, announced.PreDuty, announced.Stray,
                announced.SightingsComplete),
            (carriedShape.Length, carriedShape.Total, carriedShape.InQueue, carriedShape.PreDuty,
                carriedShape.Stray, carriedShape.SightingsComplete));
        Assert.Equal(
            announced.Sightings.Select(sighting => (sighting.AtUtc, sighting.TMs, sighting.ConnectionTag)),
            carriedShape.Sightings.Select(sighting => (sighting.AtUtc, sighting.TMs, sighting.ConnectionTag)));

        // The invariant that matters: the same message comes out the other side.
        Assert.Equal(
            CalibrationDraft.Derive(before, template).TimedAnnouncement?.Shape,
            CalibrationDraft.Derive(after, template).TimedAnnouncement?.Shape);
    }

    /// <summary>
    /// A file written by a version that had no timing tables still loads. Players upgrade in the
    /// middle of a build's life, and refusing their evidence would send them back to the start.
    /// </summary>
    [Fact]
    public void AFileWrittenBeforeTheTimingTablesExistedStillLoads()
    {
        CalibrationEvidenceStore.Save(
            _root.Path, Region.Cn, Build, TemplateSha, Observe(CalibrationObserverTests.Session1()));
        var document = JsonNode.Parse(File.ReadAllText(FilePath))!.AsObject();
        document.Remove("timed_shapes");
        document.Remove("timed_dead");
        document.Remove("timing_overflow");
        File.WriteAllText(FilePath, document.ToJsonString());

        var carried = CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha);

        Assert.NotNull(carried);
        Assert.Empty(carried!.TimedShapes);
        Assert.Empty(carried.TimedDead);
        Assert.Equal(0, carried.TimingOverflow);
    }

    /// <summary>
    /// Owner 2026-12-03. Evidence names the table each overflow fell out of, and the names survive a
    /// restart, so a report can say which table filled instead of leaving it to be worked out.
    /// </summary>
    [Fact]
    public void OverflowSourcesSurviveARestart()
    {
        var evidence = Observe(CalibrationObserverTests.Session1()) with { OverflowCount = 3 };
        evidence = evidence with
        {
            OverflowSources = new Dictionary<string, int> { [CalibrationOverflowSource.Pops] = 3 },
        };
        CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, evidence);

        var restored = new CalibrationObserver(CalibrationObserverTests.Template(), Region.Cn, "session-two");
        restored.AdoptEvidence(CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha)!);
        var snapshot = restored.Snapshot();

        Assert.Equal(3, snapshot.OverflowCount);
        Assert.Equal(3, snapshot.OverflowSources[CalibrationOverflowSource.Pops]);
        Assert.Equal(new[] { "pops=3" },
            CalibrationEvidenceSummary.From(snapshot, CalibrationObserverTests.Template()).OverflowSources);
    }

    /// <summary>
    /// Owner 2026-12-03/04. A file written before the sources were recorded says only how much overflowed,
    /// and its tables decide what that can have been. Every table under its bound and no pop bucket full:
    /// only the connection table or the message ring, which no longer void anything - carried as a
    /// diagnostic. Full pop buckets of one opcode only (the owner's file: 0x034e, ordinary traffic in the
    /// pop's shape): filed as that opcode's pop samples, which the draft does not read while no request
    /// pair has it as its reply, so nothing blocks. Full buckets of two opcodes: unknown, and it blocks.
    /// </summary>
    [Theory]
    [InlineData(0)]
    [InlineData(1)]
    [InlineData(2)]
    public void AnOverflowFromBeforeTheSourcesIsFiledByWhatTheFileCanProve(int fullBucketOpcodes)
    {
        var evidence = Observe(CalibrationObserverTests.Session1()) with { OverflowCount = 17 };
        var pops = evidence.Pops.ToList();
        for (var opcode = 0; opcode < fullBucketOpcodes; opcode++)
        {
            var pop = new PopHit("zone", (ushort)(0x034e + opcode), 4, 1_000, DateTimeOffset.UnixEpoch, false,
                Array.Empty<CalibrationSelectorReading>());
            pops.AddRange(Enumerable.Repeat(pop, CalibrationObserver.MaxPopsPerBucket));
        }

        evidence = evidence with { Pops = pops };
        Assert.DoesNotContain(evidence.Pairs, pair => pair.ReplyOpcode is 0x034e or 0x034f);
        CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, evidence);
        var document = JsonNode.Parse(File.ReadAllText(FilePath))!.AsObject();
        Assert.True(document.Remove("overflow_sources"));
        Assert.True(document.Remove("pop_overflow"));
        File.WriteAllText(FilePath, document.ToJsonString());

        var restored = new CalibrationObserver(CalibrationObserverTests.Template(), Region.Cn, "session-two");
        restored.AdoptEvidence(CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha)!);
        var snapshot = restored.Snapshot();
        var blocked = CalibrationDraft.Derive(snapshot, CalibrationObserverTests.Template()).Blockers
            .Any(blocker => blocker.Key == CollectorTexts.CalibrationBlockerOverflow().Key);

        Assert.Equal(fullBucketOpcodes == 0 ? 0 : 17, snapshot.OverflowCount);
        Assert.Equal(fullBucketOpcodes == 0 ? 17 : 0, snapshot.DiagnosticsOverflow - evidence.DiagnosticsOverflow);
        Assert.Equal(fullBucketOpcodes == 2, blocked);
        switch (fullBucketOpcodes)
        {
            case 1:
                Assert.Equal(17, snapshot.OverflowSources[CalibrationOverflowSource.Pops]);
                Assert.Equal(17, snapshot.PopOverflow[0x034e]);
                break;
            case 2:
                Assert.Equal(17, snapshot.OverflowSources[CalibrationOverflowSource.Unknown]);
                break;
        }
    }

    /// <summary>
    /// Audit 2026-12-06, C1-1. The code that wrote a file before 2026-12-04 never counted an overflow for a full pop
    /// bucket the observer compresses: the replies of one roulette queued five times, the reply state of a queue that
    /// ticks over, or four GLOBAL popups of one roulette on one connection. A harmless overflow carried beside such a
    /// bucket - a long session's connection table, say - is a diagnostic, not a reason to clear the progress.
    /// </summary>
    [Theory]
    [InlineData("echo")]
    [InlineData("reply-state")]
    [InlineData("global")]
    public void ALegacyOverflowBesideABucketTheOldCodeCompressedIsReleased(string evening)
    {
        var global = evening == "global";
        var template = global ? CalibrationSeparateReplyTests.GlobalTemplate() : CalibrationObserverTests.Template();
        var region = global ? Region.Global : Region.Cn;
        var observer = new CalibrationObserver(template, region, FirstSession);
        foreach (var message in CompressedBucketEvening(evening).OrderBy(message => message.Mono))
        {
            observer.Accept(message);
        }

        observer.Flush();
        var observed = observer.Snapshot();
        Assert.Equal(0, observed.OverflowCount);
        Assert.Equal(CalibrationObserver.MaxPopsPerBucket, evening switch
        {
            "echo" => observed.Pops.Count(pop => pop.WithinEcho),
            "reply-state" => observed.Pops.Count(pop => !pop.WithinEcho && pop.Selectors.Single().Value == 5),
            _ => observed.Pops.Count(pop => pop.Opcode == CalibrationSeparateReplyTests.Pop),
        });
        var evidence = observed with { OverflowCount = 17 };
        Assert.True(CalibrationEvidenceStore.Save(_root.Path, region, Build, TemplateSha, evidence));
        var path = _root.Combine(CalibrationEvidenceStore.FileNameFor(region, Build));
        var document = JsonNode.Parse(File.ReadAllText(path))!.AsObject();
        Assert.True(document.Remove("overflow_sources"));
        Assert.True(document.Remove("pop_overflow"));
        File.WriteAllText(path, document.ToJsonString());

        var restored = new CalibrationObserver(template, region, "session-two");
        restored.AdoptEvidence(CalibrationEvidenceStore.Load(_root.Path, region, Build, TemplateSha)!);
        var snapshot = restored.Snapshot();

        Assert.Equal(0, snapshot.OverflowCount);
        Assert.Equal(17, snapshot.DiagnosticsOverflow - evidence.DiagnosticsOverflow);
        Assert.DoesNotContain(CalibrationDraft.Derive(snapshot, template).Blockers,
            blocker => blocker.Key == CollectorTexts.CalibrationBlockerOverflow().Key);
    }

    /// <summary>
    /// An evening that fills a pop bucket the observer compresses: Session1 with its roulette queued four times more
    /// (the replies inside the echo window), Session1 with the queue's reply state repeated ten times after the duty
    /// loaded, or a GLOBAL evening with three more matches of the same roulette on the same connection.
    /// </summary>
    /// <param name="evening"><c>echo</c>, <c>reply-state</c> or <c>global</c>.</param>
    private static IEnumerable<DecodedMessage> CompressedBucketEvening(string evening) => evening switch
    {
        "echo" => CalibrationObserverTests.Session1().Concat(Enumerable.Range(0, 4)
            .SelectMany(queue => CalibrationTrafficCases.SecondQueue(roulette: 1, at: 300_000 + queue * 10_000))),
        "reply-state" => CalibrationObserverTests.Session1().Concat(Enumerable.Range(0, 10)
            .Select(index => CalibrationObserverTests.Message(MessageDirection.Inbound, CalibrationTrafficCases.Reply,
                CalibrationObserverTests.Bytes(40, (9, 5), (16, 1)), 130_000 + index * 10))),
        _ => Enumerable.Range(1, 3).Aggregate(CalibrationSeparateReplyTests.Evening(), (traffic, run) => traffic
            .Concat(CalibrationSeparateReplyTests.Queue(300_000L * run, 9, 25))
            .Concat(CalibrationSeparateReplyTests.Noise(300_000L * run + 1_000, 300_000L * run + 29_000))
            .Concat(CalibrationSeparateReplyTests.Match(300_000L * run + 30_000, 9))
            .Concat(CalibrationSeparateReplyTests.Load(300_000L * run + 56_000, 430))
            .Concat(CalibrationSeparateReplyTests.Noise(300_000L * run + 61_000, 300_000L * run + 150_000))
            .Concat(CalibrationSeparateReplyTests.Load(300_000L * run + 150_000, 641))),
    };

    /// <summary>Owner 2026-12-04. Pop samples lost per opcode survive a restart, so the draft weighs them the same afterwards.</summary>
    [Fact]
    public void PopOverflowByOpcodeSurvivesARestart()
    {
        var evidence = Observe(CalibrationObserverTests.Session1()) with
        {
            OverflowCount = 5,
            OverflowSources = new Dictionary<string, int> { [CalibrationOverflowSource.Pops] = 5 },
            PopOverflow = new Dictionary<ushort, int> { [0x034e] = 5 },
        };
        CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, evidence);

        var carried = CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha)!;

        Assert.Equal(5, carried.PopOverflow[0x034e]);
        Assert.Equal(new[] { "0x034e=5" },
            CalibrationEvidenceSummary.From(carried, CalibrationObserverTests.Template()).PopOverflow);
    }

    /// <summary>
    /// Audit 2026-10-03, OCal-1. A file written while every movement packet that started with a
    /// roulette id stood as the player's queue holds tables gathered against the wrong queue: here
    /// the real match of the evening filed as the server's reply to a movement packet, and both scan
    /// tables overflowed. Carried as it is, the next real match carries the same state and the draft
    /// blocks with "需要新版本的软件" for good. Such a file is still adopted - its zone loads and
    /// request/echo pairs are sound - but everything the queue decided starts over.
    /// </summary>
    [Fact]
    public void AFileGatheredUnderTheOldQueueRuleStartsItsQueueTablesOver()
    {
        var template = CalibrationObserverTests.Template();
        var before = Observe(CalibrationObserverTests.Session1());
        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, before));
        var document = JsonNode.Parse(File.ReadAllText(FilePath))!.AsObject();
        document.Remove("queue_rule");
        foreach (var pop in document["pops"]!.AsArray())
        {
            pop!["echo"] = true;
        }

        document["marker_overflow"] = 4;
        document["timing_overflow"] = 2;
        File.WriteAllText(FilePath, document.ToJsonString());

        var carried = CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha);

        Assert.NotNull(carried);
        Assert.Equal("OLD_QUEUE_RULE", CalibrationEvidenceStore.Explain(_root.Path, Region.Cn, Build, TemplateSha));
        Assert.Empty(carried!.Pops);
        Assert.Empty(carried.Markers);
        Assert.Empty(carried.MarkerShapeTotals);
        Assert.Empty(carried.RouletteEchoHits);
        Assert.Empty(carried.TimedShapes);
        Assert.Equal(0, carried.MarkerOverflow);
        Assert.Equal(0, carried.TimingOverflow);
        Assert.Equal(before.Pairs.Count, carried.Pairs.Count);
        Assert.Equal(before.Clusters.Count, carried.Clusters.Count);
        Assert.Equal(before.MessagesSeen, carried.MessagesSeen);

        // The next evening's real match is a match, not the contradiction the misfiled one made it.
        var restored = new CalibrationObserver(template, Region.Cn, "session-two");
        restored.AdoptEvidence(carried);
        foreach (var message in CalibrationObserverTests.Session1().OrderBy(message => message.Mono))
        {
            restored.Accept(message with
            {
                CaptureSessionId = "session-two",
                ObservedAtUtc = message.ObservedAtUtc + TimeSpan.FromHours(2),
            });
        }

        restored.Flush();
        var draft = CalibrationDraft.Derive(restored.Snapshot(), template);
        Assert.NotEqual(CalibrationDraftStatus.Blocked, draft.Status);
        Assert.Equal(CalibrationMatchSource.ReplyState, draft.MatchSource);
    }

    /// <summary>
    /// Audit 2026-10-03, OCal-5. An update that ships a new template makes yesterday's file
    /// unloadable (OTHER_TEMPLATE), and the observer starts empty. That file is not evidence for
    /// anything the observer will ever hold, so it cannot be "richer": refusing every save until
    /// one session out-counted it meant the evidence under the new template was never written, and
    /// a restart started it from nothing again.
    /// </summary>
    [Fact]
    public void AFileOfAnotherTemplateOrLayoutIsReplacedRatherThanCountedAgainst()
    {
        var rich = Observe(CalibrationObserverTests.Session1());
        var thin = Observe(CalibrationObserverTests.Cluster(5_000, 5000));
        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, "the-old-template", rich));

        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, thin));
        Assert.Equal(thin.MessagesSeen, CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha)!.MessagesSeen);

        var document = JsonNode.Parse(File.ReadAllText(FilePath))!.AsObject();
        document["schema_version"] = CalibrationEvidenceStore.SchemaVersion + 1;
        document["messages_seen"] = rich.MessagesSeen;
        File.WriteAllText(FilePath, document.ToJsonString());
        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, thin));
        Assert.Equal("OK", CalibrationEvidenceStore.Explain(_root.Path, Region.Cn, Build, TemplateSha));
    }

    /// <summary>
    /// "Never throws" holds for any file a crash, a disk tool or a hand edit can leave behind. A
    /// file whose root is not an object used to throw out of the save's richness check, so no
    /// save ever succeeded again; one with a repeated entry threw out of the load.
    /// </summary>
    [Theory]
    [InlineData("[1, 2, 3]")]
    [InlineData("42")]
    [InlineData("\"text\"")]
    public void AFileThatIsNotAnObjectIsNoEvidenceAndBlocksNoSave(string content)
    {
        Directory.CreateDirectory(_root.Path);
        File.WriteAllText(FilePath, content);

        Assert.Null(CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha));
        Assert.Equal("UNREADABLE", CalibrationEvidenceStore.Explain(_root.Path, Region.Cn, Build, TemplateSha));
        var thin = Observe(CalibrationObserverTests.Cluster(5_000, 5000));
        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, thin));
        Assert.NotNull(CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha));
    }

    [Fact]
    public void AFileWithARepeatedEntryIsNoEvidenceAndBlocksNoSave()
    {
        var rich = Observe(CalibrationObserverTests.Session1());
        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, rich));
        var document = JsonNode.Parse(File.ReadAllText(FilePath))!.AsObject();
        var opcodes = document["opcodes"]!.AsArray();
        opcodes.Add(opcodes[0]!.DeepClone());
        File.WriteAllText(FilePath, document.ToJsonString());

        Assert.Null(CalibrationEvidenceStore.Load(_root.Path, Region.Cn, Build, TemplateSha));
        var thin = Observe(CalibrationObserverTests.Cluster(5_000, 5000));
        Assert.True(CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, thin));
    }

    [Fact]
    public void NoPayloadEverReachesTheFile()
    {
        // The snapshot has never held a payload byte, and this is the one place it would leak
        // if one ever started to. The duty name is the only free text a snapshot carries, and
        // it comes from the shipped duty table rather than from the wire.
        var before = Observe(CalibrationObserverTests.Session1());
        CalibrationEvidenceStore.Save(_root.Path, Region.Cn, Build, TemplateSha, before);
        var text = File.ReadAllText(FilePath);

        Assert.DoesNotContain("payload", text, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("bytes", text, StringComparison.OrdinalIgnoreCase);
        foreach (var cluster in before.Clusters)
        {
            Assert.DoesNotContain(cluster.ConnectionTag + "|", text, StringComparison.Ordinal);
        }
    }
}
