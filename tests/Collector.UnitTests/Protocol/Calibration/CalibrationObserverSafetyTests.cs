using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Events;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Profiles;
using static MentorRecorder.Collector.UnitTests.CalibrationObserverTests;

namespace MentorRecorder.Collector.UnitTests;

public sealed class CalibrationObserverSafetyTests
{
    private const ushort Reply = 0xC002;
    private static readonly ProfileField ContentField = new("content_id", 20, ProfileFieldType.U16, 0, ProfileEndian.Little,
        new ProfileFieldConstraints(1, 60_000, null), ProfileFieldRole.Value);

    [Theory]
    [InlineData(1)]
    [InlineData(2)]
    public void DiagnosticsCountMatchingShapesBeforeTheDraftHasEnoughBursts(int count)
    {
        var traffic = Enumerable.Range(0, count).SelectMany(index => Cluster(5_000 + index * 30_000, 5000));
        var (snapshot, draft) = Observe(traffic);

        Assert.Equal(1, CalibrationEvidenceSummary.From(snapshot, Template()).ZoneCandidates);
        Assert.NotEqual(CalibrationDraftStatus.Ready, draft.Status);
        Assert.Empty(draft.Messages);
    }

    /// <summary>
    /// A queue request and its echo, then 300 replies a millisecond apart, each with its own state and roulette:
    /// more distinct reply states than the pop table holds.
    /// </summary>
    internal static IEnumerable<DecodedMessage> OverflowingReplyStates() =>
        QueueAndPop(1_000, 1, 100_000).Take(2)
            .Concat(Enumerable.Range(0, 300).Select(index => Message(
                MessageDirection.Inbound, Reply,
                Bytes(40, (9, (byte)(index % 256)), (16, (byte)(1 + index / 256))), 3_000 + index)));

    [Fact]
    public void AFullPopEvidenceTableBlocksInsteadOfHidingLostStates()
    {
        var (snapshot, draft) = Observe(OverflowingReplyStates());

        Assert.Equal(CalibrationObserver.MaxPops, snapshot.Pops.Count);
        Assert.Equal(301 - CalibrationObserver.MaxPops, snapshot.OverflowCount);
        Assert.Equal(CalibrationDraftStatus.Blocked, draft.Status);
        Assert.Empty(draft.Messages);
    }

    [Theory]
    [InlineData(12, "zone")]
    [InlineData(1, "other-zone")]
    public void AnotherRouletteOrConnectionCannotEvictTheActualPop(byte roulette, string connection)
    {
        var earlier = Enumerable.Range(0, CalibrationObserver.MaxPopsPerBucket)
            .Select(index => Message(MessageDirection.Inbound, Reply,
                Bytes(40, (9, 3), (16, roulette)), 100_000 + index, connection));
        var (snapshot, _) = Observe(Session1().Concat(earlier));

        Assert.Contains(snapshot.Pops, pop => pop.RouletteId == 1 && pop.TMs == 120_000);
        Assert.Equal(0, snapshot.OverflowCount);
    }

    [Fact]
    public void LoginSamplesNoRequestPrecededGiveWayToTheGenuineMatch()
    {
        // The login burst fills the state-3 bucket. No request came before those samples, so
        // they can never chain to a duty; the later genuine match replaces one of them.
        var duringLogin = Enumerable.Range(0, CalibrationObserver.MaxPopsPerBucket)
            .Select(index => Message(MessageDirection.Inbound, Reply,
                Bytes(40, (9, 3), (16, 1)), 5_500 + index));
        var (snapshot, draft) = Observe(Session1().Concat(duringLogin));

        Assert.Equal(0, snapshot.OverflowCount);
        Assert.Contains(snapshot.Pops, pop => pop.TMs == 120_000);
        Assert.Equal(CalibrationDraftStatus.Ready, draft.Status);
    }

    [Fact]
    public void DiscardingASampleWhoseMatchWindowIsStillOpenInvalidatesTheEvidence()
    {
        // Four samples after the request fill the bucket; the duty load that decides what
        // they mean has not happened yet when the genuine match arrives, so none can go.
        var beforeTheMatch = Enumerable.Range(0, CalibrationObserver.MaxPopsPerBucket)
            .Select(index => Message(MessageDirection.Inbound, Reply,
                Bytes(40, (9, 3), (16, 1)), 100_000 + index));
        var (snapshot, draft) = Observe(Session1().Concat(beforeTheMatch));

        Assert.Equal(1, snapshot.OverflowCount);
        Assert.DoesNotContain(snapshot.Pops, pop => pop.TMs == 120_000);
        Assert.Equal(CalibrationDraftStatus.Blocked, draft.Status);
        Assert.Empty(draft.Messages);
    }

    [Fact]
    public void FiveMentorRunsOnOneConnectionKeepTheNewestSamplesWithoutOverflowing()
    {
        // The card waits for the player after the first duty and the player keeps playing:
        // the fifth genuine match of the same roulette on the same connection must not void it.
        var (snapshot, draft) = Observe(Session1().Concat(MoreMentorRuns(4)));

        Assert.Equal(0, snapshot.OverflowCount);
        Assert.Equal(CalibrationObserver.MaxPopsPerBucket,
            snapshot.Pops.Count(pop => !pop.WithinEcho && pop.Selectors.Single().Value == 3));
        Assert.DoesNotContain(snapshot.Pops, pop => pop.TMs == 120_000);
        Assert.Equal(CalibrationDraftStatus.Ready, draft.Status);
    }

    [Fact]
    public void ASampleWithTwoDutyLoadsInItsWindowIsNeverTheOneReplaced()
    {
        // The first match is followed by two known duties within the match window. Dropping it
        // would hide that ambiguity, so a later clean sample gives way instead.
        var traffic = Session1().Concat(Cluster(140_000, 1036)).Concat(MoreMentorRuns(4));
        var (snapshot, draft) = Observe(traffic);

        Assert.Equal(0, snapshot.OverflowCount);
        Assert.Contains(snapshot.Pops, pop => pop.TMs == 120_000);
        Assert.Equal(CalibrationDraftStatus.Blocked, draft.Status);
    }

    /// <summary>
    /// Re-review 2026-12-02, RV-C3. Five mentor runs on one connection, and the player said the second to fourth led
    /// to no duty - by their 进入副本 lines, or by their 排本 lines. The draft reads those samples with the rejections
    /// and counts none of them, so they cannot be what keeps the matched state supported when the fifth sample needs
    /// room: the first sample, a chain the draft does count, stays, and one of the rejected ones gives way.
    /// </summary>
    /// <param name="rejected">Which lines of the second to fourth run the player rejected.</param>
    [Theory]
    [InlineData("duty_enter")]
    [InlineData("finder_request")]
    public void ASampleThePlayerRejectedDoesNotKeepTheStateSupported(string rejected)
    {
        var traffic = Session1().Concat(MoreMentorRuns(4)).ToArray();
        var unjudged = Observe(traffic).Snapshot;
        var rejections = rejected == "duty_enter"
            ? CalibrationRejections.None with
            {
                Entries = unjudged.Clusters.Where(cluster => cluster.TerritoryHits.Count > 0 &&
                    cluster.LoadStartTMs is >= 300_000 and < 1_200_000).Select(cluster => cluster.LoadStartedAtUtc).ToHashSet(),
            }
            : CalibrationRejections.None with
            {
                Requests = unjudged.Pairs.Where(pair => pair.RequestTMs is >= 300_000 and < 1_200_000)
                    .Select(pair => pair.ReplyAtUtc - TimeSpan.FromMilliseconds(pair.ReplyTMs - pair.RequestTMs)).ToHashSet(),
            };
        Assert.Equal(3, rejected == "duty_enter" ? rejections.Entries.Count : rejections.Requests.Count);

        var observer = new CalibrationObserver(Template(), Region.Cn, "calibration-session", rejections: () => rejections);
        foreach (var message in traffic.OrderBy(message => message.Mono))
        {
            observer.Accept(message);
        }

        observer.Flush();
        var snapshot = observer.Snapshot();

        Assert.Equal(0, snapshot.OverflowCount);
        Assert.Contains(snapshot.Pops, pop => pop.TMs == 120_000);
        Assert.Equal(CalibrationDraftStatus.Ready, CalibrationDraft.Derive(snapshot, Template(), rejections).Status);
    }

    /// <summary>
    /// Further mentor runs after <c>Session1</c> on its connection, five minutes apart: queue, match,
    /// a known duty, its exit to town.
    /// </summary>
    /// <param name="count">Runs to add.</param>
    private static IEnumerable<DecodedMessage> MoreMentorRuns(int count)
    {
        var traffic = Enumerable.Empty<DecodedMessage>();
        for (var run = 1; run <= count; run++)
        {
            var at = 300_000L * run;
            traffic = traffic
                .Concat(QueueAndPop(at, 1, at + 60_000))
                .Concat(Noise(at + 1_000, at + 64_000))
                .Concat(Cluster(at + 65_000, 1039))
                .Concat(Noise(at + 70_000, at + 150_000))
                .Concat(Cluster(at + 155_000, 5000))
                .Concat(Noise(at + 160_000, at + 180_000));
        }

        return traffic;
    }

    [Fact]
    public void RepeatedKnownReplyStatesStayBoundedAndAccountForCompression()
    {
        // A queue that ticks over for twenty minutes must not be able to push the real match
        // out of the sample table, and a full report-only table must never void a claim.
        var chatter = Enumerable.Range(0, 2_000)
            .Select(index => Message(MessageDirection.Inbound, Reply,
                Bytes(40, (9, 5), (16, 1)), 130_000 + index * 10));
        var (snapshot, draft) = Observe(Session1().Concat(chatter));

        Assert.True(snapshot.Pops.Count <= CalibrationObserver.MaxPops);
        Assert.Equal(CalibrationObserver.MaxPopsPerBucket,
            snapshot.Pops.Count(pop => !pop.WithinEcho && pop.Selectors.Single().Value == 5));
        Assert.Equal(2_000 - CalibrationObserver.MaxPopsPerBucket, snapshot.DiagnosticsOverflow);
        Assert.Equal(0, snapshot.OverflowCount);
        Assert.Equal(CalibrationDraftStatus.Ready, draft.Status);
    }

    [Fact]
    public void TerritoryEvidenceOverflowBlocksInsteadOfHidingAnAmbiguousDutyEntry()
    {
        var successful = Session1().ToArray();
        var entryTerritory = successful.Single(message =>
            message.Mono == TimeSpan.FromMilliseconds(125_000));
        var repeated = Enumerable.Range(1, CalibrationObserver.MaxClusterKeys - 1)
            .Select(index => Message(MessageDirection.Inbound, entryTerritory.Opcode,
                entryTerritory.Payload.ToArray(), 125_000 + index));
        var differentKnownDuty = Message(MessageDirection.Inbound, entryTerritory.Opcode,
            Bytes(136, (2, (byte)(1036 & 0xff)), (3, (byte)(1036 >> 8))),
            125_000 + CalibrationObserver.MaxClusterKeys);
        var (snapshot, draft) = Observe(successful.Concat(repeated).Append(differentKnownDuty));

        Assert.Equal(1, snapshot.OverflowCount);
        Assert.Contains(snapshot.Clusters, cluster => cluster.OverflowCount == 1);
        Assert.Equal(CalibrationDraftStatus.Blocked, draft.Status);
        Assert.Empty(draft.Messages);
    }

    [Fact]
    public void JobEvidenceOverflowBlocksInsteadOfHidingAChangedValidJob()
    {
        var successful = Session1().ToArray();
        var entryJob = successful.Single(message =>
            message.Mono == TimeSpan.FromMilliseconds(125_450));
        var repeated = Enumerable.Range(0, CalibrationObserver.MaxClusterKeys - 2)
            .Select(index => Message(MessageDirection.Inbound, entryJob.Opcode,
                entryJob.Payload.ToArray(), 125_461 + index));
        var differentValidJob = Message(MessageDirection.Inbound, entryJob.Opcode,
            Bytes(16, (0, 22)), 125_461 + CalibrationObserver.MaxClusterKeys - 2);
        var (snapshot, draft) = Observe(successful.Concat(repeated).Append(differentValidJob));

        Assert.Equal(1, snapshot.OverflowCount);
        Assert.Contains(snapshot.Clusters, cluster => cluster.OverflowCount == 1);
        Assert.Equal(CalibrationDraftStatus.Blocked, draft.Status);
        Assert.Empty(draft.Messages);
    }

    [Fact]
    public void AReplyBeyondTheDiagnosticLimitCannotHideACompetingMatchedState()
    {
        var traffic = FillReplyDiagnostics().Concat(Session1()).Append(
            Message(MessageDirection.Inbound, Reply, Bytes(40, (9, 7), (16, 1)), 100_000));
        var (snapshot, draft) = Observe(traffic);

        Assert.Equal(CalibrationObserver.MaxReplyOpcodes + 1, snapshot.Pairs.Count);
        Assert.Equal(0, snapshot.OverflowCount);
        Assert.Equal(CalibrationDraftStatus.Blocked, draft.Status);
        Assert.Empty(draft.Messages);
        Assert.Contains(snapshot.Pops, pop => pop.Opcode == Reply && pop.WithinEcho &&
            pop.Selectors.Single().Value == 5);
        Assert.Contains(snapshot.Pops, pop => pop.Opcode == Reply && !pop.WithinEcho &&
            pop.Selectors.Single().Value == 7);
    }

    [Fact]
    public void AReplyBeyondTheDiagnosticLimitCanStillLearnAUniqueChangedMatchedState()
    {
        var (snapshot, draft) = Observe(FillReplyDiagnostics().Concat(Session1(popState: 7)));

        Assert.Equal(CalibrationObserver.MaxReplyOpcodes + 1, snapshot.Pairs.Count);
        Assert.Equal(0, snapshot.OverflowCount);
        Assert.Equal(CalibrationDraftStatus.Ready, draft.Status);
        var pop = Assert.Single(draft.Messages, message => message.Name == "CONTENT_FINDER_POP");
        Assert.Equal(Reply, pop.Opcode);
        Assert.Equal(new long[] { 7 }, pop.Field("finder_state")!.Constraints.In);
        Assert.DoesNotContain(snapshot.FinderSelectors.Keys, key => key.Opcode == Reply);
        Assert.True(snapshot.FinderSelectors.Keys.Select(key => key.Opcode).Distinct().Count() <=
            CalibrationObserver.MaxReplyOpcodes);
    }

    [Fact]
    public void ValueRoleFieldsNeverBecomeSelectorEvidenceOrLearnedConstraints()
    {
        var template = TemplateWithContentField();
        var traffic = Session1().Select(message =>
        {
            if (message.Opcode != Reply)
            {
                return message;
            }

            var payload = message.Payload.ToArray();
            payload[20] = message.Mono.TotalMilliseconds < 100_000 ? (byte)17 : (byte)29;
            payload[21] = 4;
            return message with { Payload = payload };
        });
        var (snapshot, draft) = Observe(traffic, template);
        var evidence = CalibrationEvidenceSummary.From(snapshot, template);

        Assert.All(snapshot.Pops, pop => Assert.All(pop.Selectors,
            reading => Assert.Equal("finder_state", reading.Field)));
        Assert.DoesNotContain(snapshot.FinderSelectors.Keys, key => key.Field == "content_id");
        Assert.DoesNotContain(evidence.FinderStates, state => state.Contains("content_id", StringComparison.Ordinal));
        Assert.Equal(CalibrationDraftStatus.Ready, draft.Status);
        Assert.Equal(ContentField, draft.Messages.Single(message => message.Name == "CONTENT_FINDER_POP").Field("content_id"));
    }

    [Fact]
    public void AFailedValueConstraintCannotBecomeAPopOnAPairedOpcode()
    {
        // The default fixture leaves content_id at zero, below the template's minimum.
        // Both the echo's old selector value and the match's accepted selector value must
        // still obey that value constraint once their opcode has been paired.
        var (snapshot, draft) = Observe(Session1(), TemplateWithContentField());

        Assert.Single(snapshot.Pairs);
        Assert.DoesNotContain(snapshot.Pops, pop => pop.Opcode == Reply);
        Assert.Contains(snapshot.PopRefusals, entry => entry.Key.Opcode == Reply && entry.Key.Field == "content_id");
        Assert.NotEqual(CalibrationDraftStatus.Ready, draft.Status);
        Assert.Empty(draft.Messages);
    }

    [Theory]
    [InlineData(4, 128)]
    [InlineData(CalibrationObserver.MaxClusters, CalibrationObserver.MaxClusterKeys)]
    public void OnceOnlySummaryPreservesCountsAndOrderAtBoundedTableSizes(int clusterCount, int membersPerCluster)
    {
        var clusters = new List<ZoneCluster>();
        var outside = new Dictionary<MessageKey, int>();
        for (var clusterIndex = 0; clusterIndex < clusterCount; clusterIndex++)
        {
            var members = new Dictionary<MessageKey, int>();
            for (var index = 0; index < membersPerCluster; index++)
            {
                // Shared shapes exercise exact-once versus repeated occurrences and ties;
                // distinct shapes also reach the observer's largest total member population.
                var opcode = index < 16 ? index : clusterIndex * membersPerCluster + index;
                var key = new MessageKey(index % 11 == 0 ? PacketDirection.ClientToServer : PacketDirection.ServerToClient,
                    (ushort)opcode, 400 + index % 3);
                members.Add(key, (index + clusterIndex) % 7 == 0 ? 2 : 1);
                if (index % 79 == 0)
                {
                    outside[key] = 1;
                }
            }

            clusters.Add(new ZoneCluster(clusterIndex, "zone", clusterIndex * 30_000, clusterIndex * 30_000 + 500,
                DateTimeOffset.UnixEpoch.AddSeconds(clusterIndex * 30),
                DateTimeOffset.UnixEpoch.AddSeconds(clusterIndex * 30 + 1), members,
                Array.Empty<TerritoryHit>(), new Dictionary<ushort, IReadOnlyList<long>>(), 0));
        }

        var snapshot = new CalibrationSnapshot("summary", Array.Empty<FinderPairHit>(), Array.Empty<PopHit>(),
            clusters, outside, new Dictionary<(PacketDirection, ushort), int>(), new Dictionary<ushort, int>(), 0, 0);
        var expected = clusters.SelectMany(cluster => cluster.Members.Keys).Distinct()
            .Where(key => key.Direction == PacketDirection.ServerToClient && !outside.ContainsKey(key))
            .Select(key => (Key: key, Count: clusters.Count(cluster => cluster.Members.TryGetValue(key, out var count) && count == 1)))
            .Where(entry => entry.Count >= 1)
            .OrderByDescending(entry => entry.Count).ThenBy(entry => entry.Key.Length).Take(8)
            .Select(entry => $"0x{entry.Key.Opcode:x4}:{entry.Key.Length}@{entry.Count}").ToArray();

        Assert.Equal(expected, CalibrationEvidenceSummary.From(snapshot, Template()).ZoneOnceOnly);
    }

    /// <summary>
    /// Audit 2026-10-03, OCal-6. The connection table is capped, and it used to keep the connections
    /// of every capture session the observer ever adopted. A player who restarts the game or
    /// switches characters twenty-odd times without restarting this software passed the cap, the
    /// overflow was written to disk with the evidence, and the draft blocked with "这次观察到的报文
    /// 种类积累的信息太多" - nothing about the traffic. A new session means the earlier ones are over:
    /// their connections are closed and set aside, and only their tags are remembered.
    /// </summary>
    [Fact]
    public void ConnectionsOfSessionsThatEndedDoNotCountAgainstTheCap()
    {
        var observer = new CalibrationObserver(Template(), Region.Cn, "session-0");
        const int sessions = 30;
        string[] connections = { "lobby", "zone", "chat" };
        Assert.True(sessions * connections.Length > CalibrationObserver.MaxConnections);
        for (var session = 0; session < sessions; session++)
        {
            var id = "session-" + session;
            if (session > 0)
            {
                observer.AdoptSession(id);
            }

            foreach (var connection in connections)
            {
                observer.Accept(Message(MessageDirection.Inbound, 0xD002, new byte[40], 1_000, connection) with
                {
                    CaptureSessionId = id,
                });
            }

            if (session == 0)
            {
                // A load still open when the session ended without a stop of its own.
                foreach (var message in Cluster(2_000, 5000, connection: "zone"))
                {
                    observer.Accept(message with { CaptureSessionId = id });
                }
            }
        }

        var snapshot = observer.Snapshot();

        Assert.Equal(0, snapshot.OverflowCount);
        Assert.Equal(sessions * connections.Length, snapshot.ConnectionSessions.Count);
        Assert.Equal(sessions, snapshot.ConnectionSessions.Values.Distinct().Count());
        Assert.Single(snapshot.Clusters);
        Assert.DoesNotContain(CalibrationDraft.Derive(snapshot, Template()).Blockers,
            blocker => blocker.Chinese.Contains("积累的信息太多", StringComparison.Ordinal));
    }

    /// <summary>
    /// Owner 2026-12-03. One long capture session - logins churning lobby connections, the chat server
    /// reconnecting - passed the connection cap within the session, and the overflow blocked the
    /// draft. The connection quiet the longest is ended instead, as at the end of a session; the one
    /// carrying the game keeps its state and its load, and nothing counts as overflow.
    /// </summary>
    [Fact]
    public void ManyShortConnectionsInOneSessionEndTheQuietestInsteadOfOverflowing()
    {
        var observer = new CalibrationObserver(Template(), Region.Cn, "session-0");
        var lobbies = CalibrationObserver.MaxConnections * 2;
        Accept(observer, Message(MessageDirection.Inbound, 0xD002, new byte[40], 500, "zone"));
        for (var lobby = 0; lobby < lobbies; lobby++)
        {
            Accept(observer, Message(MessageDirection.Inbound, 0xD002, new byte[40], 1_000 + lobby, "lobby-" + lobby));
            // The zone connection keeps talking, so it is never the quietest.
            Accept(observer, Message(MessageDirection.Inbound, 0xD003, new byte[24], 1_000 + lobby, "zone"));
        }

        foreach (var message in Cluster(2_000, 5000, connection: "zone"))
        {
            Accept(observer, message);
        }

        observer.Flush();
        var snapshot = observer.Snapshot();

        Assert.Equal(0, snapshot.OverflowCount);
        Assert.Single(snapshot.Clusters);
        Assert.Equal(lobbies + 1, snapshot.ConnectionSessions.Count);
        Assert.DoesNotContain(CalibrationDraft.Derive(snapshot, Template()).Blockers,
            blocker => blocker.Chinese.Contains("积累的信息太多", StringComparison.Ordinal));
    }

    /// <summary>
    /// Owner 2026-12-03. An overflow is recorded under the table it fell out of as well as in the total,
    /// so a report names the table: here more distinct opcodes than the opcode tables hold. The lifetime
    /// table only feeds the report, but the session's table marks the chatty shapes the frequency gates
    /// refuse, and a shape it could not count may be one of them: that part blocks the draft (audit
    /// 2026-12-06, C2-1; it used to pass as report-only, which let the gates fail open).
    /// </summary>
    [Fact]
    public void AnOverflowIsRecordedUnderTheTableItFellOutOf()
    {
        var observer = new CalibrationObserver(Template(), Region.Cn, "session-0");
        for (var opcode = 0; opcode < CalibrationObserver.MaxOpcodeCounts + 2; opcode++)
        {
            Accept(observer, Message(MessageDirection.Inbound, (ushort)opcode, new byte[8], 1_000 + opcode));
        }

        var snapshot = observer.Snapshot();

        Assert.Equal(4, snapshot.OverflowCount);
        Assert.Equal(new Dictionary<string, int>
        {
            [CalibrationOverflowSource.Opcodes] = 2,
            [CalibrationOverflowSource.SessionOpcodes] = 2,
        }, snapshot.OverflowSources);
        Assert.Equal(new[] { "opcodes=2", "session_opcodes=2" },
            CalibrationEvidenceSummary.From(snapshot, Template()).OverflowSources);
        Assert.Equal(2, CalibrationDraft.DecidingOverflow(snapshot, Template()));
        Assert.Contains(CalibrationDraft.Derive(snapshot, Template()).Blockers,
            blocker => blocker.Chinese.Contains("积累的信息太多", StringComparison.Ordinal));
    }

    /// <summary>
    /// Owner 2026-12-04. Only overflow a decision reads blocks the draft. Opcode counts feed the report
    /// only; pop samples of an opcode no request pair has as its reply are never read on a template whose
    /// reply is the pop. The same pop samples block once a pair names that opcode as its reply.
    /// </summary>
    [Theory]
    [InlineData("opcodes", false, false)]
    [InlineData("pops-of-other-opcode", false, false)]
    [InlineData("pops-of-the-reply", true, true)]
    [InlineData("outside-shapes", false, true)]
    public void OnlyOverflowADecisionReadsBlocksTheDraft(string source, bool popOfReply, bool blocks)
    {
        var observed = CalibrationTrafficCases.Observe(Session1());
        var reply = observed.Pairs[0].ReplyOpcode;
        var popOpcode = popOfReply ? reply : (ushort)(reply ^ 0x0101);
        var snapshot = source switch
        {
            "opcodes" => observed with
            {
                OverflowCount = 3,
                OverflowSources = new Dictionary<string, int> { [CalibrationOverflowSource.Opcodes] = 3 },
            },
            "outside-shapes" => observed with
            {
                OverflowCount = 3,
                OverflowSources = new Dictionary<string, int> { [CalibrationOverflowSource.OutsideShapes] = 3 },
            },
            _ => observed with
            {
                OverflowCount = 3,
                OverflowSources = new Dictionary<string, int> { [CalibrationOverflowSource.Pops] = 3 },
                PopOverflow = new Dictionary<ushort, int> { [popOpcode] = 3 },
            },
        };

        var blocked = CalibrationDraft.Derive(snapshot, Template()).Blockers
            .Any(blocker => blocker.Chinese.Contains("积累的信息太多", StringComparison.Ordinal));

        Assert.Equal(blocks, blocked);
        Assert.Equal(blocks ? 3 : 0, CalibrationDraft.DecidingOverflow(snapshot, Template()));
    }

    /// <summary>
    /// Owner 2026-12-03. A flood - more messages inside three seconds than one connection's ring holds,
    /// with no load opened - files the oldest as outside early. That is the misfiling a missed burst
    /// causes and the draft tolerates; it is reported as a diagnostic, never as an overflow that blocks.
    /// </summary>
    [Fact]
    public void AFloodThatFillsTheRingIsADiagnosticNotAnOverflow()
    {
        var observer = new CalibrationObserver(Template(), Region.Cn, "session-0");
        for (var index = 0; index < CalibrationObserver.MaxRingEntries + 10; index++)
        {
            Accept(observer, Message(MessageDirection.Inbound, 0xD003, new byte[24], 1_000, "zone"));
        }

        var snapshot = observer.Snapshot();

        Assert.Equal(0, snapshot.OverflowCount);
        Assert.Equal(10, snapshot.DiagnosticsOverflow);
        Assert.True(snapshot.OutsideCounts.TryGetValue(
            new MessageKey(PacketDirection.ServerToClient, 0xD003, 24), out var outside) && outside >= 10);
    }

    /// <summary>
    /// Audit 2026-10-20, C-4. Bursts and request/echo pairs were capped over everything the observer
    /// ever held, evidence carried from disk included, so about 64 zone changes on one build - an
    /// evening or two of play - overflowed the table for good: every draft blocked, and the roles that
    /// run beside a recording profile stopped until the player found 清空校准进度. The two tables keep
    /// the most recent bursts and pairs instead; letting the oldest go is not a loss the draft has to
    /// refuse over, so it is not counted as overflow, before or after a restart.
    /// </summary>
    [Fact]
    public void TwoHundredBurstsOverTenSessionsNeverOverflow()
    {
        const int sessions = 10;
        const int burstsPerSession = 20;
        const int queuesPerSession = 30;
        var observer = new CalibrationObserver(Template(), Region.Cn, "session-0");
        for (var session = 0; session < sessions; session++)
        {
            var id = "session-" + session;
            if (session > 0)
            {
                observer.AdoptSession(id);
            }

            var shift = TimeSpan.FromHours(session * 2);
            var traffic = Enumerable.Range(0, burstsPerSession)
                .SelectMany(index => Cluster(5_000 + (index * 30_000L), 5000))
                .Concat(Enumerable.Range(0, queuesPerSession)
                    .SelectMany(index => QueueAndPop(20_000 + (index * 30_000L), 1, 0).Take(2)))
                .OrderBy(message => message.Mono);
            foreach (var message in traffic)
            {
                observer.Accept(message with { CaptureSessionId = id, ObservedAtUtc = message.ObservedAtUtc + shift });
            }
        }

        observer.Flush();
        var snapshot = observer.Snapshot();

        Assert.Equal(0, snapshot.OverflowCount);
        Assert.Equal(CalibrationObserver.MaxClusters, snapshot.Clusters.Count);
        Assert.Equal(CalibrationObserver.MaxPairs, snapshot.Pairs.Count);
        // The newest are the ones kept, and every burst keeps an index of its own.
        Assert.Equal("session-9", snapshot.ConnectionSessions[snapshot.Clusters[^1].ConnectionTag]);
        Assert.Equal("session-9", snapshot.ConnectionSessions[snapshot.Pairs[^1].ConnectionTag]);
        Assert.DoesNotContain(snapshot.Clusters, cluster => snapshot.ConnectionSessions[cluster.ConnectionTag] == "session-0");
        Assert.Equal(snapshot.Clusters.Count, snapshot.Clusters.Select(cluster => cluster.Index).Distinct().Count());
        Assert.DoesNotContain(CalibrationDraft.Derive(snapshot, Template()).Blockers,
            blocker => blocker.Chinese.Contains("积累的信息太多", StringComparison.Ordinal));

        // Carried into the next run of the Collector and played on: still nothing lost to a cap.
        var restarted = new CalibrationObserver(Template(), Region.Cn, "session-10");
        restarted.AdoptEvidence(snapshot);
        foreach (var message in Cluster(5_000, 5000).Concat(QueueAndPop(20_000, 1, 0).Take(2)))
        {
            restarted.Accept(message with
            {
                CaptureSessionId = "session-10",
                ObservedAtUtc = message.ObservedAtUtc + TimeSpan.FromHours(sessions * 2),
            });
        }

        restarted.Flush();
        var carried = restarted.Snapshot();
        Assert.Equal(0, carried.OverflowCount);
        Assert.Equal(CalibrationObserver.MaxClusters, carried.Clusters.Count);
        Assert.Equal(CalibrationObserver.MaxPairs, carried.Pairs.Count);
        Assert.Equal(carried.Clusters.Count, carried.Clusters.Select(cluster => cluster.Index).Distinct().Count());
    }

    private static IEnumerable<DecodedMessage> FillReplyDiagnostics()
    {
        // Each earlier opcode only answers one request. None has a later matched state,
        // so these fill the diagnostic membership without supplying a competing duty chain.
        for (var index = 0; index < CalibrationObserver.MaxReplyOpcodes; index++)
        {
            foreach (var message in QueueAndPop(10_000 + index * 2_000, 1, 100_000).Take(2))
            {
                yield return message.Opcode == Reply
                    ? message with { Opcode = (ushort)(0xB000 + index) }
                    : message;
            }
        }
    }

    /// <summary>Feeds one helper message as part of the observer's own session ("session-0").</summary>
    private static void Accept(CalibrationObserver observer, DecodedMessage message) =>
        observer.Accept(message with { CaptureSessionId = "session-0" });

    private static (CalibrationSnapshot Snapshot, CalibrationDraft Draft) Observe(
        IEnumerable<DecodedMessage> traffic, CalibrationTemplate? template = null) =>
        CalibrationTrafficCases.ObserveAndDerive(traffic, template);

    private static CalibrationTemplate TemplateWithContentField()
    {
        var source = Template().Source;
        return CalibrationTemplate.From(source with
        {
            Messages = source.Messages.Select(message => message.Name == "CONTENT_FINDER_POP"
                ? message with { Fields = message.Fields.Append(ContentField).ToArray() }
                : message).ToArray(),
        })!;
    }
}
