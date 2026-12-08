using System.Security.Cryptography;
using System.Text;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Events;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Reference;

namespace MentorRecorder.Collector.Protocol.Calibration;

/// <summary>
/// Watches decoded traffic on a build that has no profile and collects the evidence a
/// <see cref="CalibrationDraft"/> needs: request/echo pairs, pop-shaped messages, zone-load
/// bursts and what travels inside and outside them. It never keeps a payload. It evaluates
/// template shapes at the moment a message arrives and remembers only the id-type values
/// those shapes yield (roulette, territory, job), the same values a formal profile would
/// write into a record.
///
/// Every table is bounded. When a bound is hit the count is remembered in
/// <see cref="CalibrationSnapshot.OverflowCount"/>, under the table it fell out of. The shared-calibration
/// checks read that total; the draft reads only the part one of its own decisions rests on
/// (<see cref="CalibrationDraft.DecidingOverflow(CalibrationSnapshot, CalibrationTemplate)"/>, owner
/// 2026-12-04), and treats that as a reason to refuse the "never seen outside a burst" claim rather
/// than as a smaller sample. The bursts and the request/echo pairs are the exception: they keep the most recent
/// <see cref="MaxClusters"/> and <see cref="MaxPairs"/>, and letting the oldest go is not an
/// overflow (audit 2026-10-20, C-4). So are the connections, which end the one quiet the longest
/// when full, and the per-connection ring, whose oldest message a flood files as outside early;
/// the ring's drops are counted as a diagnostic only (owner 2026-12-03).
///
/// This is deliberately not <see cref="Parsing.CandidateObserver"/>: that one is keyed by
/// opcodes a CANDIDATE profile already names, and a new build names none.
/// </summary>
public sealed partial class CalibrationObserver
{
    /// <summary>Payload length from which a server message counts as large.</summary>
    public const int LargeBytes = 256;

    /// <summary>Payload length from which a server message anchors a zone-load burst.</summary>
    public const int AnchorBytes = 2000;

    /// <summary>Distinct large server shapes needed inside <see cref="Window"/> to open a burst.</summary>
    public const int MinDistinctLarge = 5;

    /// <summary>Connections tracked at once, counted over the running capture session only.</summary>
    public const int MaxConnections = 64;

    /// <summary>
    /// Connections of ended capture sessions whose session is still remembered, by tag only, for
    /// <see cref="CalibrationSnapshot.ConnectionSessions"/>; the oldest is forgotten first.
    /// </summary>
    public const int MaxEndedConnections = 1024;

    /// <summary>
    /// Bursts kept: the most recent, across sessions and evidence carried from disk. Each draft rests
    /// on the newest of them, so the oldest goes first, and that is not an overflow - capped over the
    /// observer's whole life, about 64 zone changes on one build blocked calibration for good (audit
    /// 2026-10-20, C-4).
    /// </summary>
    public const int MaxClusters = 64;

    /// <summary>Shapes counted per burst.</summary>
    public const int MaxClusterKeys = 512;

    /// <summary>Shapes counted outside bursts.</summary>
    public const int MaxOutsideKeys = 4096;

    /// <summary>Messages held per connection while waiting to see whether a burst opens.</summary>
    public const int MaxRingEntries = 4096;

    /// <summary>Request/echo pairs kept: the most recent, the oldest going first, as for <see cref="MaxClusters"/>.</summary>
    public const int MaxPairs = 256;

    /// <summary>Pops kept per session.</summary>
    public const int MaxPops = 256;

    /// <summary>Unanswered requests remembered per connection.</summary>
    public const int MaxPendingRequests = 64;

    /// <summary>Direction/opcode pairs counted per session.</summary>
    public const int MaxOpcodeCounts = 4096;

    /// <summary>Server opcodes a request/echo pair vouched for; the diagnostic tables follow these.</summary>
    public const int MaxReplyOpcodes = 16;

    /// <summary>Field refusals counted per session.</summary>
    public const int MaxPopRefusals = 32;

    /// <summary>Shapes counted by the roulette-echo scan.</summary>
    public const int MaxRouletteEchoes = 64;

    /// <summary>Roulette ids remembered per connection for that scan.</summary>
    public const int MaxRequestedRoulettes = 32;

    /// <summary>Timed hits kept by the roulette-echo scan, so they can be related to duty entries.</summary>
    public const int MaxEchoHits = 512;

    /// <summary>
    /// Timed hits kept per shape. The scan asks how many duty entries a shape preceded, and a
    /// shape that carries a roulette id hundreds of times is answering "by accident" however many
    /// of them are kept. Holding a few per shape leaves every rare shape - which is what the scan
    /// is for - intact, and stops one chatty shape from spending the whole table.
    /// </summary>
    public const int MaxEchoHitsPerShape = 8;

    /// <summary>Positions - opcode, length, offset - the marker scan tracks at once.</summary>
    public const int MaxMarkerKeys = 8192;

    /// <summary>Shapes the marker scan counts occurrences for.</summary>
    public const int MaxMarkerShapes = 1024;

    /// <summary>Distinct roulette ids remembered per position.</summary>
    public const int MaxMarkerIds = 4;

    /// <summary>Sighting times kept per position.</summary>
    public const int MaxMarkerTimes = 8;

    /// <summary>Length keys counted across all vouched opcodes in the diagnostic table.</summary>
    public const int MaxFinderLengths = 64;

    /// <summary>Selector-value keys counted across all vouched opcodes in the diagnostic table.</summary>
    public const int MaxFinderSelectors = 64;

    /// <summary>
    /// Pop-shaped samples kept per connection, opcode, roulette, echo side and selector value.
    /// Repeated known reply states are compressed and a sample the draft can do without gives way
    /// (<see cref="RememberPop"/>); dropping any other timed candidate is a pop overflow of its
    /// opcode, which blocks the draft once a request pair has that opcode as its reply. A
    /// two-message template keeps the newest samples instead (<see cref="RememberDeclaredPop"/>).
    /// </summary>
    public const int MaxPopsPerBucket = 4;

    /// <summary>Declared candidates watched at once; a build is verified against at most eight codes.</summary>
    public const int MaxCandidates = 8;

    /// <summary>Capture sessions each declared candidate keeps counts for.</summary>
    public const int MaxCandidateSessions = 16;

    /// <summary>Timed pop sightings each declared candidate keeps per session.</summary>
    public const int MaxCandidateSightings = 32;

    /// <summary>Capture sessions whose health is remembered.</summary>
    public const int MaxSessionHealth = 64;

    /// <summary>Opcodes whose pop-shaped sightings are tallied while a queue stands (two-message templates only).</summary>
    public const int MaxPopTallies = 256;

    /// <summary>Disagreeing pop sightings held per connection for one match window (two-message templates only).</summary>
    public const int MaxPendingDisagreements = 64;

    /// <summary>Window in which the opening condition of a burst must be met.</summary>
    public static readonly TimeSpan Window = TimeSpan.FromSeconds(3);

    /// <summary>Required silence unless a repeated zone/territory signature corroborates the burst.</summary>
    public static readonly TimeSpan PreQuiet = TimeSpan.FromSeconds(5);

    /// <summary>
    /// Longest gap between consecutive large server messages still counted as one load. A zone
    /// load's messages arrive milliseconds apart; a populated map's ordinary large messages are
    /// seconds apart. This only decides where the reported load starts, never whether a burst
    /// opens, so a load with an unusually slow middle is reported slightly late rather than lost.
    /// </summary>
    public static readonly TimeSpan LoadGap = TimeSpan.FromMilliseconds(500);

    /// <summary>
    /// How far before the first large message a burst reaches back for members. It matches
    /// <see cref="Window"/> on purpose: the ring ages entries out at exactly that age and counts
    /// them as having travelled outside a burst, so anything shorter declares part of the zone
    /// load to be "outside the load" - and a single occurrence outside is enough to rule a shape
    /// out as the zone marker for good.
    /// </summary>
    public static readonly TimeSpan PreRoll = Window;

    /// <summary>A burst closes after this long without a new large shape.</summary>
    public static readonly TimeSpan IdleClose = TimeSpan.FromSeconds(2);

    /// <summary>A burst never lasts longer than this.</summary>
    public static readonly TimeSpan MaxClusterDuration = TimeSpan.FromSeconds(15);

    private readonly CalibrationTemplate _template;
    private readonly Region _region;
    private readonly string _sessionId;
    private readonly HashSet<string> _sessions = new(StringComparer.Ordinal);
    private readonly DutyCatalog _duties;
    private readonly RouletteCatalog _roulettes;
    private readonly Func<CalibrationRejections> _rejections;
    private readonly Dictionary<string, Connection> _connections = new(StringComparer.Ordinal);
    private readonly Dictionary<string, string> _endedConnections = new(StringComparer.Ordinal);
    private readonly Queue<string> _endedOrder = new();
    private readonly List<FinderPairHit> _pairs = new();
    private readonly List<PopHit> _pops = new();
    private readonly List<ZoneCluster> _clusters = new();
    private readonly Dictionary<MessageKey, int> _outside = new();
    private readonly Dictionary<MessageKey, int> _retiredOnce = new();
    private readonly Dictionary<(PacketDirection, ushort), int> _opcodeCounts = new();

    /// <summary>
    /// Occurrences per direction and opcode in the capture session being observed, emptied when the
    /// next session is adopted. <see cref="_opcodeCounts"/> spans the evidence's whole life and feeds
    /// the report; the "seen more than <see cref="CalibrationDraft.MaxCandidateOccurrences"/> times"
    /// tests are of one session (docs/protocol-profile-format.md §11.3; audit 2026-11-03, C-4).
    /// </summary>
    private readonly Dictionary<(PacketDirection, ushort), int> _sessionOpcodeCounts = new();

    /// <summary>Shapes some single session saw more often than a queue request ever is; carried with the evidence.</summary>
    private readonly HashSet<(PacketDirection, ushort)> _frequent = new();
    private readonly Dictionary<ushort, int> _jobViolations = new();
    private readonly Dictionary<ushort, long> _latestJobValues = new();
    private readonly HashSet<ushort> _replyOpcodes = new();
    private readonly HashSet<(ushort Reply, ushort Request)> _pairedOpcodes = new();
    private readonly Dictionary<(ushort, string), int> _popRefusals = new();
    private readonly Dictionary<(ushort, int), int> _rouletteEchoes = new();
    private readonly List<RouletteEchoHit> _echoHits = new();
    private readonly Dictionary<(ushort, int), int> _finderLengths = new();
    private readonly Dictionary<(ushort, string, long), int> _finderSelectors = new();
    private readonly Dictionary<(ushort Opcode, int Length, int Offset), MarkerStat> _markers = new();
    private readonly Dictionary<(ushort Opcode, int Length), int> _markerShapes = new();
    private readonly Dictionary<string, CaptureSessionHealth> _health = new(StringComparer.Ordinal);
    private readonly Dictionary<ushort, PopTally> _popTallies = new();
    private readonly CandidateTallies _candidates = new();
    private int _markerOverflow;
    private int _adoptedSessions;
    private int _adoptedMessages;
    private DateTimeOffset? _firstAt;
    private DateTimeOffset? _lastAt;
    private int _popShapeSeen;
    private int _diagnosticsOverflow;
    private readonly Dictionary<string, int> _overflowSources = new(StringComparer.Ordinal);
    private readonly Dictionary<ushort, int> _popOverflow = new();
    private int _overflow;
    private int _seen;

    /// <summary>Index the next closed burst gets; bursts are let go oldest first, so their count is not one.</summary>
    private int _nextClusterIndex;

    /// <summary>Creates an observer for one capture session.</summary>
    /// <param name="template">Template lending the shapes.</param>
    /// <param name="region">Region of the running client, for the duty and roulette tables.</param>
    /// <param name="captureSessionId">Session whose messages are accepted; others are ignored.</param>
    /// <param name="duties">Duty table used to recognise a territory id.</param>
    /// <param name="roulettes">Roulette table used to reject implausible roulette ids.</param>
    /// <param name="rejections">
    /// What the player has rejected so far, as the draft is derived with it; none when null. A full sample bucket
    /// asks it whether another sample still chains as the draft would read it (<see cref="SpareSample"/>).
    /// </param>
    public CalibrationObserver(
        CalibrationTemplate template,
        Region region,
        string captureSessionId,
        DutyCatalog? duties = null,
        RouletteCatalog? roulettes = null,
        Func<CalibrationRejections>? rejections = null)
    {
        ArgumentNullException.ThrowIfNull(template);
        ArgumentException.ThrowIfNullOrEmpty(captureSessionId);
        _template = template;
        _region = region;
        _sessionId = captureSessionId;
        _sessions.Add(captureSessionId);
        _duties = duties ?? DutyCatalog.Default;
        _roulettes = roulettes ?? RouletteCatalog.Default;
        _rejections = rejections ?? (static () => CalibrationRejections.None);
    }

    /// <summary>Feeds one decoded message. Messages from other sessions are ignored.</summary>
    /// <param name="message">Decoded message; its payload is read now and never kept.</param>
    public void Accept(DecodedMessage message)
    {
        ArgumentNullException.ThrowIfNull(message);
        if (!_sessions.Contains(message.CaptureSessionId) || message.Mono < TimeSpan.Zero)
        {
            return;
        }

        _seen++;
        // When the evidence was collected, not just how much of it there is: "one queue, one
        // zone load" cannot be read without knowing whether the observer watched for twenty
        // minutes or went deaf after two.
        _firstAt ??= message.ObservedAtUtc;
        _lastAt = message.ObservedAtUtc;
        var t = (long)message.Mono.TotalMilliseconds;
        var direction = message.Direction == MessageDirection.Inbound
            ? PacketDirection.ServerToClient
            : PacketDirection.ClientToServer;
        var payload = message.Payload.Span;
        var key = new MessageKey(direction, message.Opcode, payload.Length);

        Count(_opcodeCounts, (direction, message.Opcode), MaxOpcodeCounts, CalibrationOverflowSource.Opcodes);
        CountInSession((direction, message.Opcode));

        if (!TryGetConnection(message.CaptureSessionId, message.ConnectionKey, out var connection))
        {
            return;
        }

        connection.LastTMs = t;

        var entry = new RingEntry(t, message.ObservedAtUtc, key, Territory(direction, payload, message.Opcode),
            Job(direction, payload, message.Opcode, out var jobViolation), jobViolation, TerritoryReadingOf(direction, payload));
        if (entry.JobValue is { } latestJob &&
            (_latestJobValues.Count < MaxOpcodeCounts || _latestJobValues.ContainsKey(message.Opcode)))
        {
            _latestJobValues[message.Opcode] = latestJob;
        }

        TrackClusters(connection, entry);
        TrackFinder(connection, direction, payload, message.Opcode, t, message.ObservedAtUtc);
        // After the pairing, so an opcode a request/echo pair has just vouched for is already
        // excluded, and after the bursts, so nothing that travelled inside a load is timed.
        TrackTiming(connection, direction, payload.Length, message.Opcode, t, message.ObservedAtUtc);
        if (_candidates.Count > 0)
        {
            _candidates.Observe(connection.SessionId, connection.Tag, direction, message.Opcode, payload,
                connection.Outstanding?.RouletteId, connection.RequestedRoulettes, message.ObservedAtUtc, _roulettes, _region);
        }
    }

    /// <summary>Closes every open burst and counts everything still waiting as outside.</summary>
    public void Flush()
    {
        foreach (var connection in _connections.Values)
        {
            if (connection.Open is not null)
            {
                CloseCluster(connection);
            }

            AgeRing(connection, long.MaxValue);
        }
    }

    /// <summary>A frozen copy of everything seen so far. Open bursts are not included.</summary>
    public CalibrationSnapshot Snapshot() => new(
        _sessionId,
        _pairs.ToArray(),
        _pops.ToArray(),
        _clusters.ToArray(),
        new Dictionary<MessageKey, int>(_outside),
        new Dictionary<(PacketDirection, ushort), int>(_opcodeCounts),
        new Dictionary<ushort, int>(_jobViolations),
        _overflow,
        _seen,
        _sessions.Count + _adoptedSessions)
    {
        PopShapeSeen = _popShapeSeen,
        FrequentOpcodes = new HashSet<(PacketDirection, ushort)>(_frequent),
        RetiredOnceCounts = new Dictionary<MessageKey, int>(_retiredOnce),
        LatestJobValues = new Dictionary<ushort, long>(_latestJobValues),
        PopRefusals = new Dictionary<(ushort, string), int>(_popRefusals),
        RouletteEchoes = new Dictionary<(ushort, int), int>(_rouletteEchoes),
        RouletteEchoHits = _echoHits.ToArray(),
        FinderLengths = new Dictionary<(ushort, int), int>(_finderLengths),
        FinderSelectors = new Dictionary<(ushort, string, long), int>(_finderSelectors),
        Markers = _markers
            .Select(entry => new MarkerCandidate(
                entry.Key.Opcode,
                entry.Key.Length,
                entry.Key.Offset,
                entry.Value.Hits,
                entry.Value.Ids.ToArray(),
                entry.Value.ConnectionTag,
                entry.Value.ManyConnections,
                entry.Value.Sightings.ToArray(),
                entry.Value.Hits <= MaxMarkerTimes))
            .ToArray(),
        MarkerShapeTotals = new Dictionary<(ushort, int), int>(_markerShapes),
        MarkerOverflow = _markerOverflow,
        FirstMessageAtUtc = _firstAt,
        LastMessageAtUtc = _lastAt,
        CarriedMessages = _adoptedMessages,
        DiagnosticsOverflow = _diagnosticsOverflow,
        OverflowSources = new Dictionary<string, int>(_overflowSources, StringComparer.Ordinal),
        PopOverflow = new Dictionary<ushort, int>(_popOverflow),
        ConnectionSessions = SessionsByConnection(),
        SessionHealth = new Dictionary<string, CaptureSessionHealth>(_health, StringComparer.Ordinal),
        Candidates = _candidates.Snapshot(),
        TimedShapes = TimedShapes(),
        TimedDead = _timingDead.ToArray(),
        TimingOverflow = _timingOverflow,
        PopTallies = new Dictionary<ushort, PopTally>(_popTallies),
    };

    private static string Tag(string sessionId, string connectionKey) =>
        Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(sessionId + "|" + connectionKey)))[..12]
            .ToLowerInvariant();

    /// <summary>
    /// Keeps the evidence when a new capture session starts on the same build: a player who
    /// re-logs on patch day should not have to start the roulette over. Connections are
    /// tagged per session, so nothing from one session pairs with another by accident.
    /// </summary>
    /// <param name="captureSessionId">Session whose messages are accepted from now on.</param>
    /// <param name="preservePlayerJob">False when changing clients; historical protocol evidence is still kept.</param>
    public void AdoptSession(string captureSessionId, bool preservePlayerJob = true)
    {
        ArgumentException.ThrowIfNullOrEmpty(captureSessionId);
        if (_sessions.Add(captureSessionId))
        {
            // The frequency gates are of one session; what an earlier one found frequent stays so.
            _sessionOpcodeCounts.Clear();
        }

        if (!preservePlayerJob)
        {
            _latestJobValues.Clear();
        }

        EndConnectionsBefore(captureSessionId);
    }

    /// <summary>
    /// A new capture session means the earlier ones are over and their connections carry nothing
    /// more. Each is closed exactly as <see cref="Flush"/> closes it - a load still open becomes a
    /// burst, whatever waited counts as outside - and only its tag and session are kept. Left in
    /// the table they counted toward <see cref="MaxConnections"/>, and twenty-odd game restarts in
    /// one run of the Collector overflowed it and blocked the draft over nothing in the traffic
    /// (audit 2026-10-03, OCal-6).
    /// </summary>
    /// <param name="captureSessionId">Session whose connections stay.</param>
    private void EndConnectionsBefore(string captureSessionId)
    {
        foreach (var connection in _connections.Values
                     .Where(connection => !string.Equals(connection.SessionId, captureSessionId, StringComparison.Ordinal))
                     .ToArray())
        {
            EndConnection(connection);
        }
    }

    /// <summary>
    /// Closes one connection as <see cref="Flush"/> would - a load still open becomes a burst, whatever
    /// waited counts as outside - and keeps only its tag and session.
    /// </summary>
    private void EndConnection(Connection connection)
    {
        if (connection.Open is not null)
        {
            CloseCluster(connection);
        }

        AgeRing(connection, long.MaxValue);
        _connections.Remove(connection.Tag);
        if (_endedConnections.Count >= MaxEndedConnections && _endedOrder.TryDequeue(out var oldest))
        {
            _endedConnections.Remove(oldest);
        }

        _endedConnections[connection.Tag] = connection.SessionId;
        _endedOrder.Enqueue(connection.Tag);
    }

    /// <summary>Every connection's session: the running session's and those of sessions that ended.</summary>
    private Dictionary<string, string> SessionsByConnection()
    {
        var sessions = new Dictionary<string, string>(_endedConnections, StringComparer.Ordinal);
        foreach (var connection in _connections.Values)
        {
            sessions[connection.Tag] = connection.SessionId;
        }

        return sessions;
    }

    /// <summary>
    /// Records how healthy a capture session's capture was.
    /// Readings of one session merge to the worst of them. Returns false for a session this
    /// observer does not accept, or when the health table is full; either way nothing is kept and
    /// the session simply counts as not healthy.
    /// </summary>
    /// <param name="health">Reading from the capture controller.</param>
    public bool RecordSessionHealth(CaptureSessionHealth health)
    {
        ArgumentNullException.ThrowIfNull(health);
        if (!_sessions.Contains(health.CaptureSessionId))
        {
            return false;
        }

        if (_health.TryGetValue(health.CaptureSessionId, out var known))
        {
            _health[health.CaptureSessionId] = known.Merge(health);
            return true;
        }

        if (_health.Count >= MaxSessionHealth)
        {
            return false;
        }

        _health.Add(health.CaptureSessionId, health);
        return true;
    }

    /// <summary>
    /// Starts counting a declared candidate from the next message on. False when
    /// <see cref="MaxCandidates"/> are already watched or this one already is.
    /// </summary>
    /// <param name="candidate">Candidate rebuilt from a share code.</param>
    public bool RegisterCandidate(DeclaredCandidate candidate)
    {
        ArgumentNullException.ThrowIfNull(candidate);
        return _candidates.Register(candidate);
    }

    /// <summary>Stops counting a candidate and drops its counts.</summary>
    /// <param name="candidateId">Identity it was registered under.</param>
    public bool UnregisterCandidate(string candidateId)
    {
        ArgumentException.ThrowIfNullOrEmpty(candidateId);
        return _candidates.Unregister(candidateId);
    }

    /// <summary>
    /// Takes on the evidence of an earlier run of the Collector, so a player who installed a new
    /// version - or simply restarted the software - does not start the evening over.
    ///
    /// Everything adopted is historical: closed bursts, pairs, pops and counts, all stamped with
    /// wall-clock times that the draft already relates across capture sessions. Nothing about a
    /// live connection is adopted, because none of it survives a process: the connection tags in
    /// the old evidence belong to sessions that ended, which is exactly how tags from two
    /// sessions of one run already behave.
    ///
    /// Call before the first message. Adopting into an observer that has already seen traffic
    /// would double-count it, so that is refused.
    /// </summary>
    /// <param name="carried">Evidence read back from disk.</param>
    public void AdoptEvidence(CalibrationSnapshot carried)
    {
        ArgumentNullException.ThrowIfNull(carried);
        if (_seen > 0 || _clusters.Count > 0 || _pairs.Count > 0)
        {
            throw new InvalidOperationException("calibration evidence can only be adopted before observing");
        }

        // A file never holds more than the tables keep; one that did is cut to the newest.
        _pairs.AddRange(carried.Pairs.Skip(Math.Max(0, carried.Pairs.Count - MaxPairs)));
        _pops.AddRange(carried.Pops);
        // The restored bursts come first and keep their indices; anything closed from here on
        // continues the sequence. Bursts cut off here are let go like any other, and still count as marked.
        Merge(_retiredOnce, carried.RetiredOnceCounts);
        foreach (var cut in carried.Clusters.Take(Math.Max(0, carried.Clusters.Count - MaxClusters)))
        {
            Retire(cut);
        }

        _clusters.AddRange(carried.Clusters.Skip(Math.Max(0, carried.Clusters.Count - MaxClusters)));
        _nextClusterIndex = carried.Clusters.Count == 0 ? 0 : carried.Clusters.Max(cluster => cluster.Index) + 1;
        Merge(_outside, carried.OutsideCounts);
        Merge(_opcodeCounts, carried.OpcodeCounts);
        _frequent.UnionWith(carried.FrequentOpcodes.Take(MaxOpcodeCounts));
        Merge(_jobViolations, carried.JobViolations);
        Merge(_popRefusals, carried.PopRefusals);
        Merge(_finderLengths, carried.FinderLengths);
        Merge(_rouletteEchoes, carried.RouletteEchoes);
        Merge(_finderSelectors, carried.FinderSelectors);
        Merge(_markerShapes, carried.MarkerShapeTotals);
        _echoHits.AddRange(carried.RouletteEchoHits);
        foreach (var (opcode, tally) in carried.PopTallies.Take(MaxPopTallies))
        {
            _popTallies[opcode] = tally;
        }

        AdoptTiming(carried);
        foreach (var marker in carried.Markers)
        {
            _markers[(marker.Opcode, marker.Length, marker.Offset)] = MarkerStat.Restored(marker);
        }

        foreach (var pair in carried.Pairs)
        {
            if (_replyOpcodes.Count < MaxReplyOpcodes)
            {
                _replyOpcodes.Add(pair.ReplyOpcode);
            }

            if (_pairedOpcodes.Count < MaxReplyOpcodes * 2)
            {
                _pairedOpcodes.Add((pair.ReplyOpcode, pair.RequestOpcode));
            }
        }

        AdoptOverflow(carried);
        _seen = carried.MessagesSeen;
        _popShapeSeen = carried.PopShapeSeen;
        _markerOverflow += carried.MarkerOverflow;
        _diagnosticsOverflow += carried.DiagnosticsOverflow;
        _adoptedSessions = Math.Max(0, carried.SessionCount);
        _adoptedMessages = carried.MessagesSeen;
        _firstAt = carried.FirstMessageAtUtc;
        _lastAt = carried.LastMessageAtUtc;
    }

    /// <summary>
    /// Takes on the carried overflow. Evidence that names its sources keeps them, pop samples by opcode
    /// included. Evidence written before the sources were recorded (owner 2026-12-03) says only how much
    /// was dropped, and its tables decide what that can have been (<see cref="LegacyOverflowSource"/>):
    /// nothing a draft reads, and it is kept as a diagnostic; the pop samples of one opcode, and it is
    /// filed there, where the draft weighs it as if it had been recorded so; or anything, and it stays an
    /// overflow under "unknown".
    /// </summary>
    /// <param name="carried">Evidence read back from disk.</param>
    private void AdoptOverflow(CalibrationSnapshot carried)
    {
        if (carried.OverflowCount <= 0)
        {
            return;
        }

        if (carried.OverflowSources.Count > 0)
        {
            _overflow += carried.OverflowCount;
            foreach (var (source, count) in carried.OverflowSources)
            {
                _overflowSources[source] = _overflowSources.GetValueOrDefault(source) + count;
            }

            foreach (var (opcode, count) in carried.PopOverflow)
            {
                _popOverflow[opcode] = _popOverflow.GetValueOrDefault(opcode) + count;
            }

            return;
        }

        switch (LegacyOverflowSource(carried, _template.SeparateReply))
        {
            case LegacyOverflow.Released:
                _diagnosticsOverflow += carried.OverflowCount;
                break;
            case LegacyOverflow.PopsOf:
                PopOverflowed(LegacyPopOpcode(carried, _template.SeparateReply)!.Value, carried.OverflowCount);
                break;
            default:
                Overflowed(CalibrationOverflowSource.Unknown, carried.OverflowCount);
                break;
        }
    }

    internal enum LegacyOverflow { Released, PopsOf, Unknown }

    /// <summary>
    /// What an overflow carried without sources can have come from, judged from the tables the evidence
    /// holds. Each table under its bound, no burst counting an overflow or let go (indices 0 to n-1 all
    /// kept, nothing retired), rules out every source but three: the connection table and the
    /// per-connection ring, which no longer void anything; the echo-confirmed requests of one second,
    /// which cannot reach their bound of <see cref="MaxPendingRequests"/>; and a full pop bucket of a kind
    /// the code that wrote the file could overflow (<see cref="FullPopBucketOpcodes"/>). No such bucket:
    /// <see cref="LegacyOverflow.Released"/>. Such buckets of one opcode only: <see cref="LegacyOverflow.PopsOf"/>
    /// that opcode, the worst case. Anything else is unknown.
    /// </summary>
    /// <param name="carried">Evidence written before overflow sources were recorded.</param>
    /// <param name="separateReply">Whether the template's reply and pop are two messages (<see cref="CalibrationTemplate.SeparateReply"/>).</param>
    internal static LegacyOverflow LegacyOverflowSource(CalibrationSnapshot carried, bool separateReply)
    {
        var tablesHeld = carried.RetiredOnceCounts.Count == 0 &&
            (carried.Clusters.Count == 0 || carried.Clusters.Max(cluster => cluster.Index) + 1 == carried.Clusters.Count) &&
            carried.Clusters.All(cluster => cluster.OverflowCount == 0 &&
                cluster.Members.Count < MaxClusterKeys && cluster.TerritoryHits.Count < MaxClusterKeys &&
                cluster.TerritoryReadings.Count < MaxClusterKeys && cluster.JobViolations.Count < MaxClusterKeys &&
                cluster.JobValues.Values.All(values => values.Count < MaxClusterKeys)) &&
            carried.OutsideCounts.Count < MaxOutsideKeys &&
            carried.OpcodeCounts.Count < MaxOpcodeCounts &&
            carried.JobViolations.Count < MaxOpcodeCounts &&
            // A two-message template lets its oldest sample go when the whole table is full, as a diagnostic.
            (separateReply || carried.Pops.Count < MaxPops);
        if (!tablesHeld)
        {
            return LegacyOverflow.Unknown;
        }

        return FullPopBucketOpcodes(carried, separateReply).Count switch
        {
            0 => LegacyOverflow.Released,
            1 => LegacyOverflow.PopsOf,
            _ => LegacyOverflow.Unknown,
        };
    }

    /// <summary>The one opcode of <see cref="FullPopBucketOpcodes"/>, when there is exactly one.</summary>
    private static ushort? LegacyPopOpcode(CalibrationSnapshot carried, bool separateReply) =>
        FullPopBucketOpcodes(carried, separateReply) is { Count: 1 } opcodes ? opcodes.First() : null;

    /// <summary>
    /// Opcodes whose pop bucket the carried evidence holds full in a way the code that wrote it could have
    /// overflowed (audit 2026-12-06, C1-1). That code counted an overflow only for a one-message template's
    /// samples outside every echo window whose state no reply inside one carried (<see cref="RememberPop"/>):
    /// a full bucket of replies inside the echo window, and the reply state of a queue that ticks over, went
    /// to the diagnostics, and a two-message template replaced its oldest sample (<see cref="RememberDeclaredPop"/>).
    /// A bucket counts as a reply state only when such a reply arrived before the bucket filled - before its
    /// newest sample, since a full bucket is not added to while a reply of its state is held - so a sample
    /// dropped before the reply came is still accounted for.
    /// </summary>
    /// <param name="carried">Evidence written before overflow sources were recorded.</param>
    /// <param name="separateReply">Whether the template's reply and pop are two messages.</param>
    private static HashSet<ushort> FullPopBucketOpcodes(CalibrationSnapshot carried, bool separateReply)
    {
        var opcodes = new HashSet<ushort>();
        if (separateReply)
        {
            return opcodes;
        }

        foreach (var pop in carried.Pops)
        {
            if (pop.WithinEcho || opcodes.Contains(pop.Opcode))
            {
                continue;
            }

            var bucket = carried.Pops.Where(other => SameBucket(pop, other)).ToArray();
            if (bucket.Length < MaxPopsPerBucket)
            {
                continue;
            }

            var filledAt = bucket.Max(sample => sample.AtUtc);
            var replyState = carried.Pops.Any(reply => reply.WithinEcho && reply.Opcode == pop.Opcode &&
                SameSelectors(reply.Selectors, pop.Selectors) && reply.AtUtc < filledAt);
            if (!replyState)
            {
                opcodes.Add(pop.Opcode);
            }
        }

        return opcodes;
    }

    private static void Merge<TKey>(Dictionary<TKey, int> table, IReadOnlyDictionary<TKey, int> carried)
        where TKey : notnull
    {
        foreach (var (key, count) in carried)
        {
            table[key] = table.TryGetValue(key, out var existing) ? existing + count : count;
        }
    }

    /// <summary>Sessions whose messages have been accepted.</summary>
    public int SessionCount => _sessions.Count;

    private bool TryGetConnection(string sessionId, string connectionKey, out Connection connection)
    {
        var tag = Tag(sessionId, connectionKey);
        if (_connections.TryGetValue(tag, out var existing))
        {
            connection = existing;
            return true;
        }

        if (_connections.Count >= MaxConnections)
        {
            // Owner 2026-12-03: a long capture session - logins open and close lobby connections, the
            // chat server reconnects on its own - filled the table with connections long over, and the
            // overflow, written to disk with the evidence, blocked the draft until 清空校准进度 over
            // nothing in the traffic (the same failure OCal-6 fixed across sessions). The connection
            // quiet the longest is ended instead, exactly as at the end of a session; one still waiting
            // on a queue or inside a load goes only when every connection is.
            EndConnection(_connections.Values
                .OrderBy(candidate => candidate.Open is not null || candidate.Outstanding is not null ||
                    candidate.DeclaredQueue is not null)
                .ThenBy(candidate => candidate.LastTMs)
                .First());
        }

        connection = new Connection(tag, sessionId);
        _connections.Add(tag, connection);
        return true;
    }

    /// <summary>
    /// Counts one message in <see cref="_sessionOpcodeCounts"/> and marks its shape frequent once this
    /// session alone has seen it more often than a queue request ever is. The frequency gates read that
    /// mark (<see cref="Chatty"/>, <see cref="CalibrationSnapshot.FrequentOpcodes"/>): they keep the client's
    /// movement messages, which have the queue request's shape, from pairing as requests. So a message the
    /// full table cannot count, or a frequent shape the full mark set cannot hold, is an overflow a draft
    /// reads (<see cref="CalibrationOverflowSource.SessionOpcodes"/>); the lifetime table's own overflow only
    /// feeds the report, and counted alone it let the gates fail open (audit 2026-12-06, C2-1).
    /// </summary>
    /// <param name="key">Direction and opcode of the message.</param>
    private void CountInSession((PacketDirection, ushort) key)
    {
        var count = _sessionOpcodeCounts.GetValueOrDefault(key);
        if (count == 0 && _sessionOpcodeCounts.Count >= MaxOpcodeCounts)
        {
            Overflowed(CalibrationOverflowSource.SessionOpcodes);
            return;
        }

        _sessionOpcodeCounts[key] = ++count;
        if (count > CalibrationDraft.MaxCandidateOccurrences && !_frequent.Contains(key))
        {
            if (_frequent.Count < MaxOpcodeCounts)
            {
                _frequent.Add(key);
            }
            else
            {
                Overflowed(CalibrationOverflowSource.SessionOpcodes);
            }
        }
    }

    private void Count<TKey>(Dictionary<TKey, int> table, TKey key, int capacity, string source)
        where TKey : notnull
    {
        if (table.TryGetValue(key, out var count))
        {
            table[key] = count + 1;
        }
        else if (table.Count < capacity)
        {
            table[key] = 1;
        }
        else
        {
            Overflowed(source);
        }
    }

    /// <summary>
    /// One thing dropped from a bounded table, counted in the total and under the table it fell out of, so
    /// a report names the table (owner 2026-12-03). Whether the loss voids one of the draft's claims is
    /// <see cref="CalibrationDraft.DecidingOverflow(CalibrationSnapshot, CalibrationTemplate)"/>'s call: the
    /// lifetime opcode counts and the evidence-wide job violations only feed the report.
    /// </summary>
    /// <param name="source">One of <see cref="CalibrationOverflowSource"/>.</param>
    private void Overflowed(string source, int count = 1)
    {
        _overflow += count;
        _overflowSources[source] = _overflowSources.GetValueOrDefault(source) + count;
    }

    /// <summary>Pop samples of <paramref name="opcode"/> dropped, kept by opcode as well (<see cref="CalibrationSnapshot.PopOverflow"/>).</summary>
    private void PopOverflowed(ushort opcode, int count)
    {
        Overflowed(CalibrationOverflowSource.Pops, count);
        _popOverflow[opcode] = _popOverflow.GetValueOrDefault(opcode) + count;
    }

    /// <summary>The overflow a draft reads now (<see cref="CalibrationDraft.DecidingOverflow(CalibrationSnapshot, CalibrationTemplate)"/>).</summary>
    private int DecidingOverflow() =>
        CalibrationDraft.DecidingOverflow(_overflow, _overflowSources, _popOverflow, _pairs, _template.SeparateReply);

    /// <summary>
    /// Counts into a table that only feeds the report. A full table here is a smaller sample,
    /// never a reason to distrust a claim, so it is deliberately kept away from
    /// <see cref="_overflow"/>: a diagnostic must not be able to block a calibration.
    /// </summary>
    private void CountDiagnostic<TKey>(Dictionary<TKey, int> table, TKey key, int capacity)
        where TKey : notnull
    {
        if (table.TryGetValue(key, out var count))
        {
            table[key] = count + 1;
        }
        else if (table.Count < capacity)
        {
            table[key] = 1;
        }
        else
        {
            _diagnosticsOverflow++;
        }
    }

    private TerritoryHit? Territory(PacketDirection direction, ReadOnlySpan<byte> payload, ushort opcode)
    {
        if (_template.TerritoryShape is not { } territory || direction != territory.Direction ||
            !territory.AcceptsLength(payload.Length) || territory.Field("territory_id") is not { } field ||
            !FieldReader.TryReadSatisfied(payload, field, out var value) || value > int.MaxValue ||
            _duties.FindByTerritory((int)value, _region) is not { } duty)
        {
            return null;
        }

        return new TerritoryHit(opcode, payload.Length, value, duty.LocalizedName);
    }

    /// <summary>
    /// Reads the template's territory field off any territory-shaped message, known duty or not.
    /// Only whether the value satisfied the constraints and whether the duty table knows it is
    /// kept; the value itself is not.
    /// </summary>
    /// <param name="direction">Direction of the message.</param>
    /// <param name="payload">Decoded payload; read now, never kept.</param>
    private TerritoryFlags? TerritoryReadingOf(PacketDirection direction, ReadOnlySpan<byte> payload)
    {
        if (_template.TerritoryShape is not { } territory || direction != territory.Direction ||
            !territory.AcceptsLength(payload.Length) || territory.Field("territory_id") is not { } field ||
            !FieldReader.TryRead(payload, field, out var value))
        {
            return null;
        }

        var valid = field.Constraints.IsSatisfiedBy(value);
        return new TerritoryFlags(valid,
            valid && value is >= 0 and <= int.MaxValue && _duties.FindByTerritory((int)value, _region) is not null);
    }

    private long? Job(PacketDirection direction, ReadOnlySpan<byte> payload, ushort opcode, out bool violation)
    {
        violation = false;
        if (_template.PlayerJob is not { } job || direction != job.Direction || !job.AcceptsLength(payload.Length) ||
            job.Field("job_id") is not { } field || !FieldReader.TryRead(payload, field, out var value) ||
            !SelectorsHold(payload, job))
        {
            return null;
        }

        if (field.Constraints.IsSatisfiedBy(value))
        {
            return value;
        }

        violation = true;
        Count(_jobViolations, opcode, MaxOpcodeCounts, CalibrationOverflowSource.JobViolations);
        return null;
    }

    /// <summary>
    /// True when every selector the message declares holds. A job message with a selector (GLOBAL: the queue
    /// reply, whose first byte is 1 when it carries the job) says nothing about the job in another state, so
    /// such a payload is not read at all - neither a value nor a violation. A message without selectors (the
    /// CN job message) always holds.
    /// </summary>
    /// <param name="payload">Decoded payload; read now, never kept.</param>
    /// <param name="message">Template structure.</param>
    private static bool SelectorsHold(ReadOnlySpan<byte> payload, ProfileMessage message)
    {
        foreach (var field in message.Fields)
        {
            if (field.Role == ProfileFieldRole.Selector && !FieldReader.TryReadSatisfied(payload, field, out _))
            {
                return false;
            }
        }

        return true;
    }

    // ------------------------------------------------------------------ zone-load bursts

    private void TrackClusters(Connection connection, RingEntry entry)
    {
        var t = entry.TMs;
        if (connection.Open is { } open)
        {
            if (t - open.StartTMs > (long)MaxClusterDuration.TotalMilliseconds ||
                t - open.LastExtendTMs > (long)IdleClose.TotalMilliseconds)
            {
                CloseCluster(connection);
            }
            else
            {
                AddMember(open, entry);
                return;
            }
        }

        AgeRing(connection, t - (long)Window.TotalMilliseconds);
        if (connection.Ring.Count >= MaxRingEntries)
        {
            // A flood - thousands of messages inside three seconds with no load opened, a crowded
            // area - files the oldest as outside before its time. That can only make a shape look
            // less confined to loads, the same misfiling a missed burst causes, which the draft's
            // bounded outside tolerance already absorbs; it is not evidence lost. Counted for the
            // report only: as an overflow it blocked the draft until 清空校准进度 (owner 2026-12-03).
            var oldest = connection.Ring[0];
            connection.Ring.RemoveAt(0);
            Count(_outside, oldest.Key, MaxOutsideKeys, CalibrationOverflowSource.OutsideShapes);
            _candidates.Outside(connection.SessionId, oldest.Key, oldest.AtUtc);
            _diagnosticsOverflow++;
        }

        connection.Ring.Add(entry);
        if (IsAnchor(entry.Key))
        {
            connection.AnchorTimes.Add(t);
            var horizon = t - (long)(PreQuiet + Window).TotalMilliseconds - 1000;
            connection.AnchorTimes.RemoveAll(time => time < horizon);
        }

        // The opening condition can only become true when a large server message arrives;
        // everything else merely ages the window, so the ring scan is skipped for it.
        if (IsLarge(entry.Key))
        {
            TryOpenCluster(connection, t);
        }
    }

    private static bool IsLarge(MessageKey key) =>
        key.Direction == PacketDirection.ServerToClient && key.Length >= LargeBytes;

    /// <summary>A server message large enough to help establish a load; ordinary traffic can also be this large.</summary>
    /// <param name="key">Shape to classify.</param>
    private static bool IsAnchor(MessageKey key) =>
        key.Direction == PacketDirection.ServerToClient && key.Length >= AnchorBytes;

    private void TryOpenCluster(Connection connection, long now)
    {
        var windowStart = now - (long)Window.TotalMilliseconds;
        var kinds = new HashSet<(ushort, int)>();
        var anchored = false;
        long? run = null;
        var previous = 0L;
        foreach (var entry in connection.Ring)
        {
            if (entry.TMs < windowStart || !IsLarge(entry.Key))
            {
                continue;
            }

            kinds.Add((entry.Key.Opcode, entry.Key.Length));
            anchored |= IsAnchor(entry.Key);
            if (run is null || entry.TMs - previous > (long)LoadGap.TotalMilliseconds)
            {
                run = entry.TMs;
            }

            previous = entry.TMs;
        }

        if (kinds.Count < MinDistinctLarge || !anchored || run is not { } first)
        {
            return;
        }

        // Size alone does not distinguish loading from background traffic - ordinary messages
        // of anchor size also travel outside loads - so requiring silence of all of them can
        // hide the exit even when its marker and territory both arrive. The quiet rule stands
        // for unknown shapes, but the same unique marker/territory pair seen once in two earlier
        // loads (including a known duty) corroborates this one. This still needs the full
        // large-message burst and never selects a profile by itself.
        var quietFrom = windowStart - (long)PreQuiet.TotalMilliseconds;
        if (connection.AnchorTimes.Any(time => time >= quietFrom && time < windowStart) &&
            !HasRepeatedZoneSignature(connection, windowStart))
        {
            return;
        }

        var start = Math.Max(0, first - (long)PreRoll.TotalMilliseconds);
        var firstLarge = connection.Ring.First(entry => entry.TMs == first && IsLarge(entry.Key));
        var open = new OpenCluster(connection.Tag, start, now)
        {
            LoadStartedAtUtc = firstLarge.AtUtc,
            LoadStartTMs = firstLarge.TMs,
        };
        var kept = new List<RingEntry>();
        foreach (var entry in connection.Ring)
        {
            if (entry.TMs >= start)
            {
                if (open.StartedAtUtc == default)
                {
                    open.StartedAtUtc = entry.AtUtc;
                }

                AddMember(open, entry);
            }
            else
            {
                kept.Add(entry);
            }
        }

        connection.Ring.Clear();
        connection.Ring.AddRange(kept);
        connection.Open = open;
        // A match is announced before the loading screen, never during or after it. Forgetting
        // the queue as the load opens keeps every message the player receives while inside a
        // duty out of the marker scan, which is most of a session's traffic.
        connection.Outstanding = null;
    }

    private bool HasRepeatedZoneSignature(Connection connection, long windowStart)
    {
        if (DecidingOverflow() != 0 || _template.TerritoryShape is not { ExpectedLength: { } territoryLength } ||
            _template.ZoneInitialization.ExpectedLength is not { } markerLength)
        {
            return false;
        }

        // On a template whose zone marker carries the territory (GLOBAL) the signature is that one shape
        // naming a duty; pairing it with some other shape of the same length would let an unrelated
        // message stand in for the territory.
        var territoryInMarker = _template.TerritoryInZone;

        var current = connection.Ring.Where(entry => entry.TMs >= windowStart).ToArray();
        if (!current.Any(entry => entry.Key.Direction == PacketDirection.ServerToClient &&
                                  entry.Key.Length == markerLength))
        {
            return false;
        }

        var prior = _clusters.Where(cluster => cluster.ConnectionTag == connection.Tag).ToArray();
        if (prior.Length < 2)
        {
            return false;
        }

        bool Once(ZoneCluster cluster, MessageKey key) => cluster.Members.GetValueOrDefault(key) == 1;
        bool Confined(MessageKey key)
        {
            // The outside count spans every load, so the loads let go still count as marked (RV1-1).
            var outside = _outside.GetValueOrDefault(key);
            return (outside <= CalibrationDraft.MaxZoneOutside ||
                    (long)outside * CalibrationDraft.ZoneOutsidePerBurst <=
                    prior.Count(cluster => Once(cluster, key)) + _retiredOnce.GetValueOrDefault(key)) &&
                !prior.Any(cluster => cluster.Members.GetValueOrDefault(key) > 1);
        }

        var markers = prior.SelectMany(cluster => cluster.Members.Keys).Distinct()
            .Where(key => key.Direction == PacketDirection.ServerToClient && key.Length == markerLength)
            .Where(Confined).ToArray();
        var territories = prior.SelectMany(cluster => cluster.TerritoryHits)
            .Where(hit => hit.Length == territoryLength)
            .Select(hit => new MessageKey(PacketDirection.ServerToClient, hit.Opcode, hit.Length))
            .Distinct().Where(Confined).ToArray();
        var signatures = (from marker in markers
                          from territory in territories
                          where !territoryInMarker || marker == territory
                          where prior.Count(cluster => Once(cluster, marker) && Once(cluster, territory)) >= 2
                          where prior.Any(cluster => Once(cluster, marker) && Once(cluster, territory) &&
                              cluster.TerritoryHits.Any(hit => hit.Opcode == territory.Opcode && hit.Length == territory.Length))
                          select (Marker: marker, Territory: territory)).Take(2).ToArray();

        // Resolve ambiguity from the earlier loads, not from whichever candidate happens to
        // arrive first in this window. The other candidate could still be on its way.
        return signatures.Length == 1 &&
            current.Count(entry => entry.Key == signatures[0].Marker) == 1 &&
            current.Count(entry => entry.Key == signatures[0].Territory) == 1;
    }

    private void AddMember(OpenCluster open, RingEntry entry)
    {
        open.EndTMs = entry.TMs;
        open.EndedAtUtc = entry.AtUtc;
        if (open.Members.TryGetValue(entry.Key, out var count))
        {
            open.Members[entry.Key] = count + 1;
        }
        else if (open.Members.Count < MaxClusterKeys)
        {
            open.Members[entry.Key] = 1;
        }
        else
        {
            open.OverflowCount++;
            Overflowed(CalibrationOverflowSource.ClusterMembers);
        }

        if (IsLarge(entry.Key) && open.LargeKinds.Add((entry.Key.Opcode, entry.Key.Length)))
        {
            open.LastExtendTMs = entry.TMs;
        }

        if (entry.Territory is { } territory)
        {
            // This load is going into a duty the duty table knows, which is what a sighting with
            // no queue request behind it has been waiting for.
            ResolveTimedPending(open.LoadStartedAtUtc);
            if (open.TerritoryHits.Count < MaxClusterKeys)
            {
                open.TerritoryHits.Add(territory);
            }
            else
            {
                open.OverflowCount++;
                Overflowed(CalibrationOverflowSource.ClusterTerritories);
            }
        }

        if (entry.TerritoryRead is { } read)
        {
            if (open.TerritoryReadings.TryGetValue(entry.Key.Opcode, out var tally) ||
                open.TerritoryReadings.Count < MaxClusterKeys)
            {
                open.TerritoryReadings[entry.Key.Opcode] = (
                    tally.Valid + (read.Valid ? 1 : 0),
                    tally.Invalid + (read.Valid ? 0 : 1),
                    tally.Known + (read.Known ? 1 : 0));
            }
            else
            {
                open.OverflowCount++;
                Overflowed(CalibrationOverflowSource.ClusterTerritoryReadings);
            }
        }

        // A template whose reply is the job message learns the job from the reply, never from the loads, so readings
        // inside a load are not kept there: kept, a chatty message of the job's shape could fill the per-load table
        // and block the draft over evidence it never uses (review 2026-11-22, L6).
        if (_template.ReplyCarriesJob)
        {
            return;
        }

        if (entry.JobValue is { } job)
        {
            if (!open.JobValues.TryGetValue(entry.Key.Opcode, out var values))
            {
                values = new List<long>();
                open.JobValues[entry.Key.Opcode] = values;
            }

            if (values.Count < MaxClusterKeys)
            {
                values.Add(job);
            }
            else
            {
                open.OverflowCount++;
                Overflowed(CalibrationOverflowSource.ClusterJobs);
            }
        }

        if (entry.JobViolation)
        {
            Count(open.JobViolations, entry.Key.Opcode, MaxClusterKeys, CalibrationOverflowSource.ClusterJobViolations);
        }
    }

    private void CloseCluster(Connection connection)
    {
        var open = connection.Open!;
        connection.Open = null;
        connection.AnchorTimes.Clear();
        connection.Clusters++;
        // The queue a two-message template's pop answers survives a teleport, as the game's does; a load into a
        // duty the table knows is where it ends, whether that duty came from the queue or not.
        if (open.TerritoryHits.Count > 0)
        {
            connection.DeclaredQueue = null;
            ExcuseLonePopups(connection, open.LoadStartTMs);
        }

        // The lobby opens one burst at login and never queues or enters a duty; the game
        // connection does all three. Only positive evidence moves a connection out of "lobby".
        if (connection.Clusters >= 2 || open.TerritoryHits.Count > 0)
        {
            ProveGameConnection(connection);
        }

        if (_clusters.Count >= MaxClusters)
        {
            // The oldest burst goes. Every draft rests on recent loads, and the messages inside the
            // one let go were never counted outside a load - but it did mark the shapes it held once,
            // and the outside counts those are weighed against span every load (re-review 2026-10-20,
            // RV1-1), so that much of it is kept.
            Retire(_clusters[0]);
            _clusters.RemoveAt(0);
        }

        _clusters.Add(new ZoneCluster(
            _nextClusterIndex++,
            open.ConnectionTag,
            open.StartTMs,
            open.EndTMs,
            open.StartedAtUtc,
            open.EndedAtUtc,
            new Dictionary<MessageKey, int>(open.Members),
            open.TerritoryHits.ToArray(),
            open.JobValues.ToDictionary(pair => pair.Key, pair => (IReadOnlyList<long>)pair.Value.ToArray()),
            open.OverflowCount)
        {
            LoadStartedAtUtc = open.LoadStartedAtUtc,
            LoadStartTMs = open.LoadStartTMs,
            TerritoryReadings = open.TerritoryReadings
                .OrderBy(pair => pair.Key)
                .Select(pair => new TerritoryReading(pair.Key, pair.Value.Valid, pair.Value.Invalid, pair.Value.Known))
                .ToArray(),
            Lobby = !connection.Game,
            JobViolations = new Dictionary<ushort, int>(open.JobViolations),
        });
    }

    /// <summary>
    /// Keeps what a burst being let go said about the shapes the zone claims weigh - the zone marker's and the territory's
    /// length, server to client - as a count of the loads each marked exactly once (<see cref="CalibrationSnapshot.RetiredOnceCounts"/>).
    /// A full table only leaves a shape's count smaller, which can only make it harder to admit, so it is not an overflow.
    /// </summary>
    /// <param name="cluster">The burst being let go.</param>
    private void Retire(ZoneCluster cluster)
    {
        foreach (var (key, count) in cluster.Members)
        {
            if (count != 1 || key.Direction != PacketDirection.ServerToClient ||
                (key.Length != _template.ZoneInitialization.ExpectedLength && key.Length != _template.ZoneTerritory?.ExpectedLength))
            {
                continue;
            }

            if (_retiredOnce.TryGetValue(key, out var marked))
            {
                _retiredOnce[key] = marked + 1;
            }
            else if (_retiredOnce.Count < MaxOutsideKeys)
            {
                _retiredOnce[key] = 1;
            }
        }
    }

    /// <summary>
    /// Marks a connection as the game connection and clears the lobby flag of every burst it
    /// already closed. Bursts are immutable records, so they are replaced; a draft only compares
    /// bursts within one snapshot, so no reader is holding the old instances against new ones.
    /// </summary>
    /// <param name="connection">Connection that just showed game traffic.</param>
    private void ProveGameConnection(Connection connection)
    {
        if (connection.Game)
        {
            return;
        }

        connection.Game = true;
        for (var index = 0; index < _clusters.Count; index++)
        {
            if (_clusters[index].Lobby == true &&
                string.Equals(_clusters[index].ConnectionTag, connection.Tag, StringComparison.Ordinal))
            {
                _clusters[index] = _clusters[index] with { Lobby = false };
            }
        }
    }

    private void AgeRing(Connection connection, long before)
    {
        var index = 0;
        while (index < connection.Ring.Count && connection.Ring[index].TMs < before)
        {
            Count(_outside, connection.Ring[index].Key, MaxOutsideKeys, CalibrationOverflowSource.OutsideShapes);
            _candidates.Outside(connection.SessionId, connection.Ring[index].Key, connection.Ring[index].AtUtc);
            index++;
        }

        if (index > 0)
        {
            connection.Ring.RemoveRange(0, index);
        }
    }

    // ------------------------------------------------------------------ finder pairs and pops

    private void TrackFinder(
        Connection connection, PacketDirection direction, ReadOnlySpan<byte> payload, ushort opcode, long t, DateTimeOffset at)
    {
        // Recent requests only matter inside the echo window, so they are trimmed on every
        // message and capped like every other table; nothing here may grow with the session.
        var echoMax = (long)_template.Calibration.FinderReplyMax.TotalMilliseconds;
        connection.RecentRequests.RemoveAll(pending => t - pending.TMs > echoMax);
        // Nothing outside the echo window can answer anything, and a request is no longer
        // removed when it is answered, so the window is what keeps this queue bounded.
        while (connection.Requests.Count > 0 && t - connection.Requests.Peek().TMs > echoMax)
        {
            connection.Requests.Dequeue();
        }
        if (connection.RecentRequests.Count >= MaxPendingRequests)
        {
            connection.RecentRequests.RemoveAt(0);
            Overflowed(CalibrationOverflowSource.PendingRequests);
        }

        var request = _template.Calibration.FinderRequest;
        if (direction == request.Direction && payload.Length == request.ExpectedLength &&
            FieldReader.TryReadSatisfied(payload, request.RouletteField, out var requested) &&
            requested is > 0 and <= int.MaxValue && _roulettes.IsKnown((int)requested, _region))
        {
            if (connection.Requests.Count >= MaxPendingRequests)
            {
                connection.Requests.Dequeue();
            }

            // Only a candidate. The client's movement packet has this exact shape and is sent
            // about fifty times a second, and its first byte - the low byte of a rotation - lands
            // on a roulette id about once in twenty-five. Such a message stands as the player's
            // queue only once a server echo answered it (Stand); until then it neither opens the
            // marker scan, nor makes the town "seen while queueing", nor turns the real match into
            // a reply (audit 2026-10-03, OCal-1).
            connection.Requests.Enqueue(new PendingRequest(t, opcode, requested));
        }

        // Decided before the scans below read the queue, so the echo that confirms a request is
        // inside its own echo window exactly as it was when the request itself set the queue.
        var echo = FindEcho(connection, direction, payload, opcode, t, echoMax);
        if (echo is not null)
        {
            Stand(connection, echo);
        }

        TrackRouletteEcho(connection, direction, payload, opcode, t, at, echoMax);
        TrackMarkers(connection, direction, payload, opcode, t, at, echoMax);

        if (_template.SeparateReply)
        {
            TrackSeparateReply(connection, direction, payload, opcode, t, at, echo, echoMax);
            return;
        }

        var pop = _template.Pop;
        if (direction != pop.Direction || !pop.AcceptsLength(payload.Length))
        {
            // An opcode a pair already vouched for that no longer carries the template's length
            // is the single most useful thing a stuck calibration can say, so its lengths are
            // counted even though such a message cannot be a pop under the template's shape.
            if (direction == pop.Direction && _replyOpcodes.Contains(opcode))
            {
                CountDiagnostic(_finderLengths, (opcode, payload.Length), MaxFinderLengths);
            }

            return;
        }

        _popShapeSeen++;
        if (_replyOpcodes.Contains(opcode))
        {
            CountDiagnostic(_finderLengths, (opcode, payload.Length), MaxFinderLengths);
        }

        if (pop.Field("roulette_id") is not { } rouletteField ||
            !FieldReader.TryRead(payload, rouletteField, out var echoed))
        {
            CountDiagnostic(_popRefusals, (opcode, "roulette_id"), MaxPopRefusals);
            return;
        }

        // "Within an echo window" is about the request this message could be answering, so
        // only requests carrying the same roulette id count, whether or not one already paired.
        // Only requests a server echo confirmed stand here (Stand), this one's included.
        var withinEcho = connection.RecentRequests.Any(pending =>
            pending.RouletteId == echoed && t - pending.TMs >= 0 && t - pending.TMs <= echoMax);
        var match = echo;
        if (match is not null)
        {
            RecordPair(new FinderPairHit(connection.Tag, match.Opcode, opcode, echoed, match.TMs, t, at));
        }

        // The template's selector fields are read, not required. Their values mean what they mean
        // on the build the template came from; on this one the draft has to work out which value
        // means "matched" from where the message sits in time. Value fields keep the template's
        // constraints; changing a selector does not make an invalid payload valid.
        var selectors = ReadSelectors(payload, pop, rouletteField.Name);
        if (_replyOpcodes.Contains(opcode))
        {
            foreach (var reading in selectors)
            {
                CountDiagnostic(_finderSelectors, (opcode, reading.Field, reading.Value), MaxFinderSelectors);
            }
        }

        if (!rouletteField.Constraints.IsSatisfiedBy(echoed))
        {
            CountDiagnostic(_popRefusals, (opcode, rouletteField.Name), MaxPopRefusals);
            return;
        }

        var invalidValue = FirstUnsatisfied(payload, pop, rouletteField.Name, ProfileFieldRole.Value);
        if (invalidValue is not null)
        {
            CountDiagnostic(_popRefusals, (opcode, invalidValue), MaxPopRefusals);
            return;
        }

        var refused = FirstUnsatisfied(payload, pop, rouletteField.Name, ProfileFieldRole.Selector);
        if (refused is not null)
        {
            CountDiagnostic(_popRefusals, (opcode, refused), MaxPopRefusals);
        }

        // Kept when the template would have taken it outright - so a build whose structure did
        // not move behaves exactly as it did before - or when a request/echo pair already
        // vouched for the opcode. Anything else is ordinary traffic that happened to carry a
        // plausible byte at one offset, and letting that into the table is how the table fills.
        // Qualification uses the bounded evidence table: the smaller diagnostic opcode set
        // may omit later pairs, but must not hide changed or competing selector states.
        // The pairs kept are the most recent (MaxPairs), and an opcode still answering the player's
        // queues is among them.
        if (refused is not null && !_pairs.Any(pair => pair.ReplyOpcode == opcode))
        {
            return;
        }

        RememberPop(new PopHit(connection.Tag, opcode, echoed, t, at, withinEcho, selectors));
    }

    /// <summary>Keeps one request/echo pair and remembers its reply opcode for the diagnostic tables.</summary>
    /// <param name="pair">The pair to keep.</param>
    private void RecordPair(FinderPairHit pair)
    {
        if (_pairs.Count >= MaxPairs)
        {
            // The oldest pair goes, as the oldest burst does (MaxClusters).
            _pairs.RemoveAt(0);
        }

        _pairs.Add(pair);
        if (_replyOpcodes.Count < MaxReplyOpcodes)
        {
            _replyOpcodes.Add(pair.ReplyOpcode);
        }

        if (_pairedOpcodes.Count < MaxReplyOpcodes * 2)
        {
            _pairedOpcodes.Add((pair.ReplyOpcode, pair.RequestOpcode));
        }
    }

    /// <summary>
    /// The pending request a pop-shaped server message echoes, or null.
    ///
    /// The 2026-09-01 client answers one request with TWO messages on the same opcode, so a
    /// matched request must not be consumed: the second message would then pair with whatever
    /// else the client sent in the same second carrying the same small number, and because the
    /// evidence is kept on disk that one coincidence would poison every later session. The echo
    /// window is what bounds the queue instead.
    ///
    /// Two kinds of client message are never the request, because the movement packet has the
    /// request's shape and is sent all the time (audit 2026-10-03, OCal-1): one of an opcode seen
    /// more often than <see cref="CalibrationDraft.MaxCandidateOccurrences"/>, the frequency at
    /// which the draft stops believing in a request opcode too; and, once this reply opcode has a
    /// dominant request opcode, one of any other opcode. A real match that arrives a moment after
    /// a movement packet carrying the queued id is therefore not taken for a reply to it.
    /// </summary>
    /// <param name="connection">Connection the message arrived on.</param>
    /// <param name="direction">Direction of the message.</param>
    /// <param name="payload">Decoded payload; read now, never kept.</param>
    /// <param name="opcode">Opcode of the message.</param>
    /// <param name="t">Session-relative arrival time.</param>
    /// <param name="echoMax">Echo window from the template.</param>
    private PendingRequest? FindEcho(
        Connection connection, PacketDirection direction, ReadOnlySpan<byte> payload, ushort opcode, long t, long echoMax)
    {
        // The template's pop on a template whose pop answers the request (CN); its finder_reply otherwise.
        var reply = _template.Reply;
        if (direction != reply.Direction || !reply.AcceptsLength(payload.Length) ||
            _template.ReplyRoulette is not { } rouletteField ||
            !FieldReader.TryRead(payload, rouletteField, out var echoed))
        {
            return null;
        }

        var candidates = connection.Requests
            .Where(pending => pending.RouletteId == echoed && t - pending.TMs >= 0 && t - pending.TMs <= echoMax)
            .Where(pending => !Chatty(pending.Opcode))
            .ToArray();
        if (candidates.Length == 0)
        {
            return null;
        }

        if (CalibrationDraft.DominantRequest(_pairs.Where(pair => pair.ReplyOpcode == opcode && !Chatty(pair.RequestOpcode)))
            is { } dominant)
        {
            candidates = candidates.Where(pending => pending.Opcode == dominant).ToArray();
        }

        // An opcode pair already seen wins over one that has not; the most recent request
        // otherwise wins, because the echo follows its request by tens of milliseconds.
        return candidates.LastOrDefault(pending => _pairedOpcodes.Contains((opcode, pending.Opcode)))
            ?? candidates.LastOrDefault();
    }

    /// <summary>
    /// A request a server echo just answered becomes the player's queue: it opens the echo window,
    /// names a roulette the player asked for, and is the queue the marker and timing scans wait
    /// on until the next load. The second echo of the same request changes nothing, so a load
    /// that opened between the two is not undone.
    /// </summary>
    /// <param name="connection">Connection the request was sent on.</param>
    /// <param name="request">The request the echo answered.</param>
    private void Stand(Connection connection, PendingRequest request)
    {
        if (connection.RecentRequests.Contains(request))
        {
            return;
        }

        connection.RecentRequests.Add(request);
        if (connection.Outstanding is not { } standing || standing.TMs <= request.TMs)
        {
            connection.Outstanding = request;
        }

        if (connection.DeclaredQueue is not { } declared || declared.TMs <= request.TMs)
        {
            connection.DeclaredQueue = request;
        }

        ProveGameConnection(connection);
        if (connection.RequestedRoulettes.Count < MaxRequestedRoulettes)
        {
            connection.RequestedRoulettes.Add(request.RouletteId);
        }
    }

    /// <summary>True for a client opcode some single capture session saw more often than a queue request ever is.</summary>
    /// <param name="opcode">Client opcode.</param>
    private bool Chatty(ushort opcode) => _frequent.Contains((PacketDirection.ClientToServer, opcode));

    /// <summary>
    /// Counts server messages of ANY length that carry, at the template's roulette offset, an id
    /// the player actually asked for, outside the echo window that follows the request.
    ///
    /// The pop search proper requires the template's exact length, which is right only while a
    /// build merely renumbers its opcodes. A build that also moves the match out of the queue
    /// reply puts it somewhere the length rule cannot look. This scan is deliberately not an
    /// acceptance rule: it names shapes for a maintainer to read, and requiring an id the player
    /// requested keeps it from counting every message with a small byte in the right place.
    /// </summary>
    /// <param name="connection">Connection the message arrived on.</param>
    /// <param name="direction">Direction of the message.</param>
    /// <param name="payload">Decoded payload; read now, never kept.</param>
    /// <param name="opcode">Opcode of the message.</param>
    /// <param name="t">Session-relative arrival time.</param>
    /// <param name="echoMax">Echo window from the template.</param>
    private void TrackRouletteEcho(
        Connection connection, PacketDirection direction, ReadOnlySpan<byte> payload, ushort opcode, long t,
        DateTimeOffset at, long echoMax)
    {
        if (direction != _template.Pop.Direction || _template.Pop.Field("roulette_id") is not { } field ||
            !FieldReader.TryReadSatisfied(payload, field, out var value) ||
            !connection.RequestedRoulettes.Contains(value))
        {
            return;
        }

        // An echo is the reply to the request; the scan is looking for what comes later.
        if (connection.RecentRequests.Any(pending =>
                pending.RouletteId == value && t - pending.TMs >= 0 && t - pending.TMs <= echoMax))
        {
            return;
        }

        CountDiagnostic(_rouletteEchoes, (opcode, payload.Length), MaxRouletteEchoes);

        // Kept with its time so the summary can ask the one question that separates the message
        // announcing a match from a shape that merely happened to carry a small byte: did it
        // come in the couple of minutes before the player entered a duty, and every time they
        // did? A roulette id is a number between 1 and 17, so roughly one server message in a
        // hundred carries one by accident. Per-shape compression is not counted as a drop: the
        // count above already says how often the shape did this, and the times are only ever
        // asked a yes/no question.
        var held = 0;
        foreach (var existing in _echoHits)
        {
            if (existing.Opcode == opcode && existing.Length == payload.Length)
            {
                held++;
            }
        }

        if (held >= MaxEchoHitsPerShape)
        {
            return;
        }

        if (_echoHits.Count < MaxEchoHits)
        {
            _echoHits.Add(new RouletteEchoHit(connection.Tag, opcode, payload.Length, value, t, at));
        }
        else
        {
            _diagnosticsOverflow++;
        }
    }

    /// <summary>
    /// Looks for the message that announces a match anywhere in the payload, instead of at the
    /// one offset the template's pop declares.
    ///
    /// A fixed-offset scan can only be answered by a message built like the old build's queue
    /// reply. A client that sends the reply and the match separately gives the announcement a
    /// structure the template has never seen, whose roulette id may sit at any offset - the one
    /// case a fixed offset cannot report, because the result looks identical to "the message
    /// never arrived". So every byte of every server message is compared against the roulette
    /// the player has queued at that moment, and each hit is tallied per
    /// (opcode, length, offset); <see cref="MarkerCandidate"/> says what later makes one of
    /// those positions the announcement.
    ///
    /// Scanning is confined to the gap between a queue request and the loading screen that
    /// ends it, which is a small part of a session and the only part an announcement can be in.
    /// </summary>
    /// <param name="connection">Connection the message arrived on.</param>
    /// <param name="direction">Direction of the message.</param>
    /// <param name="payload">Decoded payload; read now, never kept.</param>
    /// <param name="opcode">Opcode of the message.</param>
    /// <param name="t">Session-relative arrival time.</param>
    /// <param name="at">Wall-clock arrival time.</param>
    /// <param name="echoMax">Echo window from the template.</param>
    private void TrackMarkers(
        Connection connection, PacketDirection direction, ReadOnlySpan<byte> payload, ushort opcode, long t,
        DateTimeOffset at, long echoMax)
    {
        if (direction != PacketDirection.ServerToClient || connection.Open is not null ||
            connection.Outstanding is not { } outstanding || payload.Length == 0)
        {
            return;
        }

        // Inside the echo window the server is answering the request; that answer is the reply
        // opcode the pairing already knows about, not an announcement.
        if (t - outstanding.TMs <= echoMax || outstanding.RouletteId is < 1 or > 255)
        {
            return;
        }

        var shape = (opcode, payload.Length);
        if (_markerShapes.TryGetValue(shape, out var total))
        {
            _markerShapes[shape] = total + 1;
        }
        else if (_markerShapes.Count < MaxMarkerShapes)
        {
            _markerShapes[shape] = 1;
        }
        else
        {
            // Without a denominator a position cannot be judged, so a shape the table could not
            // take is not scanned at all rather than scanned and misread.
            _markerOverflow++;
            return;
        }

        var wanted = (byte)outstanding.RouletteId;
        for (var offset = 0; offset < payload.Length; offset++)
        {
            if (payload[offset] != wanted)
            {
                continue;
            }

            var key = (opcode, payload.Length, offset);
            if (_markers.TryGetValue(key, out var stat))
            {
                stat.Record(connection.Tag, outstanding.RouletteId, at, t);
            }
            else if (_markers.Count < MaxMarkerKeys)
            {
                stat = new MarkerStat(connection.Tag);
                stat.Record(connection.Tag, outstanding.RouletteId, at, t);
                _markers[key] = stat;
            }
            else
            {
                _markerOverflow++;
            }
        }
    }

    /// <summary>Running tally for one scanned position. Holds ids and times, never a payload.</summary>
    private sealed class MarkerStat
    {
        public MarkerStat(string connectionTag)
        {
            ConnectionTag = connectionTag;
        }

        /// <summary>Rebuilds a tally from evidence read back off disk.</summary>
        /// <param name="carried">Position as it was written.</param>
        public static MarkerStat Restored(MarkerCandidate carried)
        {
            var stat = new MarkerStat(carried.ConnectionTag);
            stat.Hits = carried.Hits;
            stat.ManyConnections = carried.ManyConnections;
            stat.Ids.AddRange(carried.RouletteIds);
            stat.Sightings.AddRange(carried.Sightings);
            return stat;
        }

        public string ConnectionTag { get; }

        public bool ManyConnections { get; private set; }

        public int Hits { get; private set; }

        public List<long> Ids { get; } = new();

        public List<MarkerSighting> Sightings { get; } = new();

        public void Record(string connectionTag, long rouletteId, DateTimeOffset at, long tMs)
        {
            Hits++;
            if (!string.Equals(connectionTag, ConnectionTag, StringComparison.Ordinal))
            {
                ManyConnections = true;
            }

            if (!Ids.Contains(rouletteId) && Ids.Count < MaxMarkerIds)
            {
                Ids.Add(rouletteId);
            }

            if (Sightings.Count < MaxMarkerTimes)
            {
                Sightings.Add(new MarkerSighting(at, rouletteId, connectionTag, tMs));
            }
        }
    }

    /// <summary>Reads only declared selector fields, excluding the roulette field used for pairing.</summary>
    /// <param name="payload">Decoded payload.</param>
    /// <param name="pop">Pop structure from the template.</param>
    /// <param name="rouletteFieldName">Field the pairing agreed on; skipped.</param>
    private static IReadOnlyList<CalibrationSelectorReading> ReadSelectors(
        ReadOnlySpan<byte> payload, ProfileMessage pop, string rouletteFieldName)
    {
        List<CalibrationSelectorReading>? readings = null;
        foreach (var field in pop.Fields)
        {
            if (field.Role != ProfileFieldRole.Selector || field.Type == ProfileFieldType.Bytes ||
                string.Equals(field.Name, rouletteFieldName, StringComparison.Ordinal) ||
                !FieldReader.TryRead(payload, field, out var value))
            {
                continue;
            }

            readings ??= new List<CalibrationSelectorReading>();
            readings.Add(new CalibrationSelectorReading(field.Name, value));
        }

        return readings is null ? Array.Empty<CalibrationSelectorReading>() : readings;
    }

    /// <summary>Names the first template field of the given role this payload fails, or null.</summary>
    /// <param name="payload">Decoded payload.</param>
    /// <param name="pop">Pop structure from the template.</param>
    /// <param name="skip">Field already checked by the caller.</param>
    /// <param name="role">Value constraints are required; selector constraints may be relearned.</param>
    private static string? FirstUnsatisfied(
        ReadOnlySpan<byte> payload, ProfileMessage pop, string skip, ProfileFieldRole role)
    {
        foreach (var field in pop.Fields)
        {
            if (field.Role != role || field.Type == ProfileFieldType.Bytes ||
                string.Equals(field.Name, skip, StringComparison.Ordinal))
            {
                continue;
            }

            if (!FieldReader.TryReadSatisfied(payload, field, out _))
            {
                return field.Name;
            }
        }

        return null;
    }

    /// <summary>
    /// Keeps a timed pop candidate. Duplicate reply states cannot become matches and may be
    /// compressed, but other samples are not interchangeable: their roulette and their time
    /// relative to requests and bursts affect derivation. When a bucket is full, the newest
    /// sample replaces a held one only if that one adds nothing the draft could still use
    /// (<see cref="SpareSample"/>): it can never chain to a duty, or it chained cleanly and
    /// another settled sample of the same bucket is a chain the draft itself counts. Otherwise
    /// losing a sample, or filling the whole table, invalidates the evidence through <see cref="_overflow"/>.
    /// Without the replacement, the fifth genuine match of one roulette on one connection -
    /// a player who keeps playing while the card waits - would block the draft for good, as
    /// the two-message path (<see cref="RememberDeclaredPop"/>) already avoids.
    /// </summary>
    /// <param name="hit">Sample to keep.</param>
    private void RememberPop(PopHit hit)
    {
        var held = _pops.Count(existing => SameBucket(existing, hit));
        if (held >= MaxPopsPerBucket)
        {
            if (hit.WithinEcho || _pops.Any(existing =>
                    existing.Opcode == hit.Opcode && existing.WithinEcho &&
                    SameSelectors(existing.Selectors, hit.Selectors)))
            {
                _diagnosticsOverflow++;
            }
            else if (SpareSample(hit) is var spare && spare >= 0)
            {
                _pops.RemoveAt(spare);
                _pops.Add(hit);
                _diagnosticsOverflow++;
            }
            else
            {
                PopOverflowed(hit.Opcode, 1);
            }

            return;
        }

        if (_pops.Count >= MaxPops)
        {
            PopOverflowed(hit.Opcode, 1);
            return;
        }

        _pops.Add(hit);
    }

    /// <summary>True when two one-message samples share a bucket: connection, opcode, roulette, echo side and state.</summary>
    /// <param name="left">One sample.</param>
    /// <param name="right">The other sample.</param>
    private static bool SameBucket(PopHit left, PopHit right) =>
        left.ConnectionTag == right.ConnectionTag && left.Opcode == right.Opcode &&
        left.RouletteId == right.RouletteId && left.WithinEcho == right.WithinEcho &&
        SameSelectors(left.Selectors, right.Selectors);

    /// <summary>
    /// Index of the oldest held sample of <paramref name="hit"/>'s full bucket that the draft can do
    /// without, or -1. It reads each sample by the draft's own matched-state rule
    /// (<see cref="CalibrationDraft.EntriesAfter"/>) and errs towards keeping:
    /// <list type="bullet">
    /// <item>a sample no request of its connection, opcode and roulette preceded can never chain;</item>
    /// <item>otherwise the sample must be settled - its match window over and no load that could still
    /// name a duty inside it - and then it is spare when, read with every pair and every load, it leads to
    /// no duty load: it sits inside a load, follows a duty load since its request, or has none in its window;</item>
    /// <item>a settled clean chain (exactly one duty load in its window, naming one territory) is spare when
    /// another settled sample of the bucket is one the draft itself would count, read with the player's
    /// rejections and only the dominant request (<see cref="CalibrationDraft.ChainsToOneDuty"/>), so the state
    /// stays supported; a sample with two or more duty loads in its window is never spare, since dropping it
    /// would hide the ambiguity.</item>
    /// </list>
    /// </summary>
    /// <param name="hit">The sample that found its bucket full.</param>
    private int SpareSample(PopHit hit)
    {
        var bucket = Enumerable.Range(0, _pops.Count).Where(index => SameBucket(_pops[index], hit)).ToArray();
        var rejections = _rejections();
        foreach (var index in bucket)
        {
            var sample = _pops[index];
            if (CalibrationDraft.RequestBefore(sample, _pairs) is null)
            {
                return index;
            }

            if (!Settled(sample, hit.AtUtc))
            {
                continue;
            }

            if (CalibrationDraft.EntriesAfter(sample, _clusters, _pairs, _template.MatchWindow, NoEntries)
                is not { Length: > 0 } entries)
            {
                return index;
            }

            if (!CalibrationDraft.OneDuty(entries))
            {
                continue;
            }

            if (bucket.Any(other => other != index && Settled(_pops[other], hit.AtUtc) &&
                    CalibrationDraft.ChainsToOneDuty(_pops[other], _clusters, _pairs, _template.MatchWindow, rejections)))
            {
                return index;
            }
        }

        return -1;
    }

    /// <summary>No entry rejected: a held sample's own reading keeps every load it could lead to.</summary>
    private static readonly IReadOnlySet<DateTimeOffset> NoEntries = new HashSet<DateTimeOffset>();

    /// <summary>
    /// True once nothing still to come can change how the sample reads: its match window ended a load
    /// window ago (a load opens at most <see cref="Window"/> after its first large message) and no load
    /// still open began inside that window, since an open load may yet name its territory.
    /// </summary>
    /// <param name="sample">Held sample.</param>
    /// <param name="now">Arrival time of the newest sample.</param>
    private bool Settled(PopHit sample, DateTimeOffset now)
    {
        var windowEnd = sample.AtUtc + _template.MatchWindow;
        return now - windowEnd > Window && !_connections.Values.Any(connection =>
            connection.Open is { } open && open.LoadStartedAtUtc <= windowEnd);
    }

    /// <summary>True when two samples carry the same template fields with the same values.</summary>
    /// <param name="left">One sample's readings.</param>
    /// <param name="right">The other sample's readings.</param>
    internal static bool SameSelectors(
        IReadOnlyList<CalibrationSelectorReading> left, IReadOnlyList<CalibrationSelectorReading> right)
    {
        if (left.Count != right.Count)
        {
            return false;
        }

        for (var index = 0; index < left.Count; index++)
        {
            if (!string.Equals(left[index].Field, right[index].Field, StringComparison.Ordinal) ||
                left[index].Value != right[index].Value)
            {
                return false;
            }
        }

        return true;
    }

    private sealed record PendingRequest(long TMs, ushort Opcode, long RouletteId);

    private readonly record struct RingEntry(
        long TMs,
        DateTimeOffset AtUtc,
        MessageKey Key,
        TerritoryHit? Territory,
        long? JobValue,
        bool JobViolation,
        TerritoryFlags? TerritoryRead);

    /// <summary>How one territory-shaped message read: within the template's constraints, and known to the duty table.</summary>
    private readonly record struct TerritoryFlags(bool Valid, bool Known);

    private sealed class Connection
    {
        public Connection(string tag, string sessionId)
        {
            Tag = tag;
            SessionId = sessionId;
        }

        public string Tag { get; }

        public string SessionId { get; }

        /// <summary>When this connection last delivered a message, on the session clock; the fullest table ends the oldest.</summary>
        public long LastTMs { get; set; }

        /// <summary>Bursts this connection closed, including any the burst table had no room for.</summary>
        public int Clusters { get; set; }

        /// <summary>True once the connection showed it is the game connection rather than the lobby.</summary>
        public bool Game { get; set; }

        public Queue<PendingRequest> Requests { get; set; } = new();

        public List<PendingRequest> RecentRequests { get; } = new();

        public List<RingEntry> Ring { get; } = new();

        public List<long> AnchorTimes { get; } = new();

        public HashSet<long> RequestedRoulettes { get; } = new();

        /// <summary>The queue the player is waiting on, or null between a load and the next request.</summary>
        public PendingRequest? Outstanding { get; set; }

        /// <summary>
        /// The queue the pop of a two-message template is looked for against (<see cref="CalibrationTemplate.SeparateReply"/>).
        /// Unlike <see cref="Outstanding"/> it outlives a teleport, as the game's queue does, and ends only at a load into a
        /// known duty, at a newer confirmed request, or after <see cref="CalibrationDraft.QueueWindow"/>.
        /// </summary>
        public PendingRequest? DeclaredQueue { get; set; }

        /// <summary>Disagreeing pop sightings of the last match window, until a known-duty load decides them (<c>ExcuseLonePopups</c>).</summary>
        public List<(ushort Opcode, long TMs)> PendingDisagreements { get; } = new();

        public OpenCluster? Open { get; set; }
    }

    private sealed class OpenCluster
    {
        public OpenCluster(string connectionTag, long startTMs, long lastExtendTMs)
        {
            ConnectionTag = connectionTag;
            StartTMs = startTMs;
            EndTMs = startTMs;
            LastExtendTMs = lastExtendTMs;
        }

        public string ConnectionTag { get; }

        public long StartTMs { get; }

        public long EndTMs { get; set; }

        public long LastExtendTMs { get; set; }

        public DateTimeOffset StartedAtUtc { get; set; }

        public DateTimeOffset LoadStartedAtUtc { get; init; }

        public long LoadStartTMs { get; init; }

        public DateTimeOffset EndedAtUtc { get; set; }

        public Dictionary<MessageKey, int> Members { get; } = new();

        public HashSet<(ushort, int)> LargeKinds { get; } = new();

        public List<TerritoryHit> TerritoryHits { get; } = new();

        public Dictionary<ushort, List<long>> JobValues { get; } = new();

        public Dictionary<ushort, (int Valid, int Invalid, int Known)> TerritoryReadings { get; } = new();

        public Dictionary<ushort, int> JobViolations { get; } = new();

        public int OverflowCount { get; set; }
    }
}
