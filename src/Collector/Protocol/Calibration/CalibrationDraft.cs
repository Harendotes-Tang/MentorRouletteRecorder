using System.Globalization;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Events;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Reference;

namespace MentorRecorder.Collector.Protocol.Calibration;

/// <summary>Where a draft stands.</summary>
public enum CalibrationDraftStatus
{
    /// <summary>Evidence is still missing; keep playing.</summary>
    Observing,

    /// <summary>Every message is identified and every self-check passed; ask the user.</summary>
    Ready,

    /// <summary>The evidence contradicts the template or itself; more play will not help.</summary>
    Blocked,
}

/// <summary>Which kind of evidence named the message a run starts from.</summary>
public enum CalibrationMatchSource
{
    /// <summary>The queue reply carries a state that means "matched", as the template describes.</summary>
    ReplyState,

    /// <summary>A message of its own, found at the roulette offset the template declares.</summary>
    Announcement,

    /// <summary>A message of its own, found at an offset the traffic named.</summary>
    MarkerOffset,

    /// <summary>
    /// No announcement could be identified, so the queue request stands in for it: the run
    /// is created only when the duty they enter confirms the pending request.
    /// </summary>
    QueueRequest,
}

/// <summary>Candidates the user already rejected; excluded for the rest of the session.</summary>
/// <param name="PopOpcodes">Server opcodes rejected as the pop.</param>
/// <param name="ZoneKeys">Shapes rejected as the zone-change marker.</param>
public sealed record CalibrationRejections(IReadOnlySet<ushort> PopOpcodes, IReadOnlySet<MessageKey> ZoneKeys)
{
    /// <summary>Nothing rejected yet.</summary>
    public static CalibrationRejections None { get; } = new(new HashSet<ushort>(), new HashSet<MessageKey>());

    /// <summary>
    /// Server opcodes rejected as the timed announcement, kept apart from
    /// <see cref="PopOpcodes"/> on purpose. On a queue-inferred profile the pop is the player's
    /// own request and the announcement is an add-on beside it, so a popup line the player marks
    /// wrong must cost the draft its announcement and nothing else: the recording they already
    /// have rests on the request.
    /// </summary>
    public IReadOnlySet<ushort> TimedOpcodes { get; init; } = new HashSet<ushort>();

    /// <summary>
    /// States of a queue reply rejected as "matched": a popup line of a draft that read the match
    /// off the reply. The reply opcode itself keeps pairing with the request - it still answers
    /// every queue - so another roulette can still lead somewhere (audit 2026-10-03, OCal-2).
    /// </summary>
    public IReadOnlyList<(ushort Opcode, IReadOnlyList<CalibrationSelectorReading> Selectors)> MatchStates { get; init; } =
        Array.Empty<(ushort, IReadOnlyList<CalibrationSelectorReading>)>();

    /// <summary>
    /// Times of 排本 lines the player rejected. The request/echo pairs such a line stood for are not
    /// queue requests, and the pairs of every other request still are.
    /// </summary>
    public IReadOnlySet<DateTimeOffset> Requests { get; init; } = new HashSet<DateTimeOffset>();

    /// <summary>
    /// Load starts of bursts rejected as the duty a match led to (a 进入副本 line). The burst is still
    /// a zone load for everything else - the zone marker included, which a duty line says nothing
    /// about.
    /// </summary>
    public IReadOnlySet<DateTimeOffset> Entries { get; init; } = new HashSet<DateTimeOffset>();

    /// <summary>Load starts of bursts rejected as the exit of that duty (a 离开副本 line).</summary>
    public IReadOnlySet<DateTimeOffset> Exits { get; init; } = new HashSet<DateTimeOffset>();

    /// <summary>
    /// The opcodes of <see cref="PopOpcodes"/> the traffic itself disproved rather than the player
    /// (<see cref="CalibrationCoordinator.RejectPopOpcode"/>). The draft reads only
    /// <see cref="PopOpcodes"/>; this set travels with the evidence so 清空校准进度 after a restart
    /// still keeps them refused (audit 2026-11-03, C-2).
    /// </summary>
    public IReadOnlySet<ushort> DisprovedPopOpcodes { get; init; } = new HashSet<ushort>();
}

/// <summary>One line of the timeline the user is asked to confirm.</summary>
/// <param name="EventId">Stable id within the session.</param>
/// <param name="Kind">login, finder_request, pop, duty_enter, duty_exit or zone.</param>
/// <param name="TMs">Session-relative time.</param>
/// <param name="AtUtc">Wall-clock time.</param>
/// <param name="Label">Plain-language description, no opcodes.</param>
/// <param name="RouletteId">Roulette id the line carries, when any.</param>
/// <param name="TerritoryId">Territory id the line carries, when any.</param>
/// <param name="DutyName">Duty name the line carries, when any.</param>
/// <param name="RequiresConfirmation">Whether the user must mark it correct before the draft can be used.</param>
public sealed record CalibrationEvent(
    string EventId,
    string Kind,
    long TMs,
    DateTimeOffset AtUtc,
    UserText Label,
    long? RouletteId,
    long? TerritoryId,
    string? DutyName,
    bool RequiresConfirmation);

/// <summary>The four things the capture page shows as progress.</summary>
/// <param name="FinderRequestSeen">A roulette request was echoed by the server.</param>
/// <param name="PopSeen">A candidate has an earlier paired request and a unique subsequent known-duty entry.</param>
/// <param name="PopShapeSeen">A message of the pop's shape arrived at all, whatever it carried.</param>
/// <param name="ZoneClusters">Zone-load bursts closed so far.</param>
/// <param name="DutyEntrySeen">A known-duty burst uniquely supports the match within the template window.</param>
/// <param name="DutyExitSeen">A later burst followed the entry burst.</param>
/// <param name="DutyZoneSeen">A burst named a territory the duty table knows, whether or not it supports a match.</param>
/// <param name="JobSeen">The job message was identified; until then records carry no job.</param>
public sealed record CalibrationProgress(
    bool FinderRequestSeen,
    bool PopSeen,
    int ZoneClusters,
    bool DutyEntrySeen,
    bool DutyExitSeen,
    bool PopShapeSeen = false,
    bool DutyZoneSeen = false,
    bool JobSeen = false);

/// <summary>
/// What calibration proposes: the messages it identified, the timeline for the user to
/// confirm, and why it cannot propose more. A pure function of a snapshot and a template, so
/// it can be re-derived at any time and unit-tested without traffic.
/// </summary>
/// <param name="Status">Where the draft stands.</param>
/// <param name="Blockers">Plain-language reasons the draft is not ready, in display order.</param>
/// <param name="Progress">Progress indicators.</param>
/// <param name="Events">Timeline for the user.</param>
/// <param name="Messages">Identified messages with the template's fields and the new opcodes.</param>
/// <param name="FinderRequestOpcode">Client opcode of the roulette request, when identified.</param>
/// <param name="SampleCounts">Observation counts per evidence key, for the provenance section.</param>
/// <param name="ConfirmedRouletteIds">Roulette ids seen in the echoes and pops, for the provenance note.</param>
/// <param name="TemplateProfileId">Profile the shapes came from.</param>
public sealed partial record CalibrationDraft(
    CalibrationDraftStatus Status,
    IReadOnlyList<UserText> Blockers,
    CalibrationProgress Progress,
    IReadOnlyList<CalibrationEvent> Events,
    IReadOnlyList<ProfileMessage> Messages,
    ushort? FinderRequestOpcode,
    IReadOnlyDictionary<string, int> SampleCounts,
    IReadOnlyList<long> ConfirmedRouletteIds,
    string TemplateProfileId)
{
    /// <summary>
    /// What named the match. Everything but <see cref="CalibrationMatchSource.QueueRequest"/>
    /// identifies the server's own announcement; that one infers the match from the player's
    /// own request and the duty that followed it, and says so everywhere it is shown.
    /// </summary>
    public CalibrationMatchSource MatchSource { get; init; } = CalibrationMatchSource.ReplyState;

    /// <summary>
    /// The reply state that means "matched" on a draft that read the match off the queue reply
    /// (<see cref="CalibrationMatchSource.ReplyState"/>); empty on every other draft. A 匹配弹窗 line
    /// of such a draft is about this state, and that is what marking it wrong rejects.
    /// </summary>
    public IReadOnlyList<CalibrationSelectorReading> MatchSelectors { get; init; } =
        Array.Empty<CalibrationSelectorReading>();

    /// <summary>
    /// True when the pop was found by the template's own pop shape on a template whose reply and pop are two
    /// messages (<see cref="CalibrationTemplate.SeparateReply"/>): <see cref="MatchSource"/> is then
    /// <see cref="CalibrationMatchSource.Announcement"/>, decided by the rule of section 11.3 rather than by the
    /// announcement search that stands behind a one-message template.
    /// </summary>
    public bool DeclaredPop { get; init; }

    /// <summary>
    /// How close two queue requests are shown as one 排本 line, and so how far around a rejected
    /// line its request/echo pairs are left out.
    /// </summary>
    internal static readonly TimeSpan RequestLineSpan = TimeSpan.FromSeconds(2);

    /// <summary>
    /// Bursts that must contain the zone marker exactly once before it may be declared, and the
    /// number of bursts that must exist before the question is asked at all.
    ///
    /// Counted over bursts that contain the marker, not over every burst seen: logging in opens
    /// a burst of its own on the lobby connection, and the zone marker comes from the game
    /// server, so it is never in there. The template's exact length and no outside occurrence
    /// are still required. The count is necessary but not sufficient: the selected duty entry
    /// and exit must each contain it exactly once, so three lobby bursts cannot supply an
    /// unrelated marker.
    /// </summary>
    public const int MinClusters = 3;

    /// <summary>
    /// Occurrences per session above which an uncorroborated shape cannot be the request or
    /// the pop. A duty finder status opcode can legitimately repeat while a long queue ticks
    /// over, so the ceiling only ever removes candidates that nothing else supports
    /// (review finding M-4).
    /// </summary>
    public const int MaxCandidateOccurrences = 2000;

    /// <summary>
    /// How many zone loads a shape must mark for each sighting outside one before it can still
    /// be the zone marker.
    ///
    /// "Never outside a load" is too sharp for a boundary the software draws itself: a burst
    /// reaches back three seconds from its first large message, so a load whose marker arrives
    /// earlier has that marker filed as an outsider. The longer the player plays, the likelier
    /// one slow load is, so a single outsider must not rule out the true marker.
    ///
    /// The length still comes from the template and the shape must still appear exactly once in
    /// the duty it opened and the duty it closed, so this only forgives the boundary, never the
    /// behaviour: a message that genuinely travels on its own is outside far too often to pass.
    /// </summary>
    public const int ZoneOutsidePerBurst = 3;

    /// <summary>
    /// Sightings outside a load a zone marker may have before the ratio is even consulted.
    ///
    /// A floor, not a ceiling: as an absolute cap it would undo the tolerance above, throwing
    /// out a marker seen inside eighteen of twenty-eight zone loads and outside three. The
    /// ratio scales; this only stops a shape seen twice in total from qualifying on a
    /// technicality.
    /// </summary>
    public const int MaxZoneOutside = 2;

    /// <summary>Two echoes must be at least this far apart to count as two.</summary>
    public static readonly TimeSpan PairSeparation = TimeSpan.FromSeconds(1);

    /// <summary>The exit burst must follow the entry burst by at least this much.</summary>
    public static readonly TimeSpan MinDutyDuration = TimeSpan.FromSeconds(60);

    /// <summary>
    /// The client opcode that paired with one server opcode often enough to be its request,
    /// or null when nothing has a strict majority.
    ///
    /// A strict majority is the whole test. One request opcode against a single stray is
    /// decided; two opcodes with two pairs each is a genuine ambiguity, and calibration says
    /// so rather than tossing a coin.
    /// </summary>
    /// <param name="pairs">Pairs that share a reply opcode.</param>
    internal static ushort? DominantRequest(IEnumerable<FinderPairHit> pairs)
    {
        var counts = pairs.GroupBy(pair => pair.RequestOpcode)
            .Select(group => (Opcode: group.Key, Count: group.Count()))
            .OrderByDescending(entry => entry.Count)
            .ToArray();
        if (counts.Length == 0)
        {
            return null;
        }

        var total = counts.Sum(entry => entry.Count);
        return counts[0].Count * 2 > total ? counts[0].Opcode : null;
    }

    /// <summary>
    /// How long a queue may stand before the duty that follows it stops being explained by it.
    /// The match window measures announcement to loading screen and is counted in seconds; a
    /// queue is counted in minutes, and a mentor roulette queued as a damage dealer in tens of
    /// them. One hour is the profile format's ceiling and comfortably covers the worst wait.
    /// </summary>
    public static readonly TimeSpan QueueWindow = TimeSpan.FromMinutes(60);

    /// <summary>
    /// Distinct roulettes a scanned position must have tracked before it can be the
    /// announcement. One is worth nothing: a byte that happens to equal the id the player
    /// queued stays equal to it for as long as that queue stands. Two means the position
    /// followed a number that changed, which ordinary traffic cannot do.
    /// </summary>
    public const int MinMarkerRoulettes = 2;

    /// <summary>Derives the draft for a snapshot.</summary>
    /// <param name="snapshot">Frozen observations.</param>
    /// <param name="template">Template lending the shapes.</param>
    /// <param name="rejections">Candidates the user already rejected.</param>
    /// <param name="roulettes">Roulette names for the timeline.</param>
    public static CalibrationDraft Derive(
        CalibrationSnapshot snapshot,
        CalibrationTemplate template,
        CalibrationRejections? rejections = null,
        RouletteCatalog? roulettes = null)
    {
        ArgumentNullException.ThrowIfNull(snapshot);
        ArgumentNullException.ThrowIfNull(template);
        rejections ??= CalibrationRejections.None;
        roulettes ??= RouletteCatalog.Default;

        var blockers = new List<UserText>();
        var blocked = false;
        var messages = new List<ProfileMessage>();
        var samples = new Dictionary<string, int>(StringComparer.Ordinal);
        var region = template.Region;

        // 1. The pop: a request/echo pair locked on one opcode pair. A rejected 排本 line takes the
        // pairs it stood for with it, and a rejected reply state can no longer be the match.
        var pairs = UsablePairs(snapshot.Pairs, rejections);
        // On a template whose reply and pop are two messages (GLOBAL) the reply only confirms the request;
        // the pop is a message of its own and is read off the samples of other opcodes. A pop corroborates
        // only the reply opcode that answered its request most often.
        Dictionary<ushort, MatchedState> matches;
        Dictionary<ushort, MatchedState> corroborating;
        if (template.SeparateReply)
        {
            var declaredMatches = DeclaredMatches(snapshot, pairs, template.MatchWindow, rejections);
            matches = declaredMatches.ToDictionary(entry => entry.Key, entry => entry.Value.State);
            corroborating = declaredMatches.ToDictionary(entry => entry.Key,
                entry => entry.Value.Corroborates ? entry.Value.State : MatchedState.None);
        }
        else
        {
            matches = pairs.GroupBy(pair => pair.ReplyOpcode).ToDictionary(group => group.Key,
                group => MatchedState.From(
                    snapshot.Pops.Where(pop => pop.Opcode == group.Key && !RejectedState(pop, rejections)).ToArray(),
                    snapshot.Clusters, group.ToArray(), template.MatchWindow, rejections.Entries, rejections.Exits));
            corroborating = matches;
        }

        var lockedReply = LockPop(snapshot, pairs, corroborating, out var lockReason, out var ambiguous);
        var matched = lockedReply is { } reply ? matches[reply] : MatchedState.None;
        // Contradictory positive duty evidence must remain visible even when it cannot
        // corroborate an opcode or grant a frequency exemption.
        if (lockedReply is null && matches.Values.Any(match => match.Contradicted))
        {
            matched = MatchedState.None with { Contradicted = true };
        }
        // The template was written on a build where the queue reply and the match announcement
        // were two states of one message; later builds send them separately, the reply opcode
        // emitting only the echoes each request earns. So when the reply carries no match, the
        // announcement is looked for as a message of its own. The reply path answers first, so
        // a build that kept the old structure is untouched.
        var searchable = matched.Pops.Length == 0 && !matched.Ambiguous && !matched.Contradicted;
        var announcement = searchable ? LockAnnouncement(snapshot, template, pairs, matches.Keys, rejections) : null;
        // Both paths above read the one byte offset the template's pop declares. A build that
        // splits the reply and the announcement gives the announcement a structure the template
        // has never seen, and nothing says its roulette id sits where the old one's did. The
        // marker scan lets the traffic name the offset instead.
        var marker = searchable && announcement is null
            ? LockMarker(snapshot, template, pairs, matches.Keys, rejections)
            : null;
        // Last of all, the match can be inferred rather than read: the player asked for a
        // roulette and then entered a duty, which is the same chain the announcement would have
        // corroborated, minus the server saying so. It is weaker on purpose and labelled
        // everywhere it appears, and it exists so that a build whose announcement nobody can
        // find still records mentor roulettes instead of recording nothing at all.
        var queued = searchable && announcement is null && marker is null && lockedReply is not null
            ? InferFromQueue(snapshot, pairs, lockedReply.Value, rejections.Entries, rejections.Exits)
            : null;
        // Last of all, and only on top of the inferred match: the server's announcement
        // recognised by when it arrives rather than by anything it carries. It adds the moment
        // the popup appeared; the roulette still comes from the request above.
        var timed = queued is null
            ? null
            : LockTimedAnnouncement(snapshot, template, queued.Chains, new HashSet<ushort>(matches.Keys), rejections);
        var genuinePops = announcement?.Pops ?? marker?.Pops ?? queued?.Pops ?? matched.Pops;
        // The pop of a two-message template, found by the template's own pop shape: a message of its own
        // at the template's offset, which is what an announcement is.
        var declared = template.SeparateReply && matched.Pops.Length > 0;
        var source = announcement is not null || declared
            ? CalibrationMatchSource.Announcement
            : marker is not null
                ? CalibrationMatchSource.MarkerOffset
                : queued is not null
                    ? CalibrationMatchSource.QueueRequest
                    : CalibrationMatchSource.ReplyState;
        ushort? requestOpcode = null;
        if (ambiguous)
        {
            blocked = true;
            blockers.Add(CollectorTexts.CalibrationBlockerQueuePopAmbiguous());
        }
        else if (matched.Ambiguous)
        {
            // More than one state or duty entry can explain the chain. Neither frequency
            // nor connection preference establishes which interpretation is correct.
            blocked = true;
            blockers.Add(CollectorTexts.CalibrationBlockerMatchTimeUnknown());
        }
        else if (matched.Contradicted)
        {
            // Every duty-supported candidate carried a state the server also sends as a
            // plain reply to the request. Nothing in the traffic separates "queued" from
            // "matched", so there is no honest constant to write.
            blocked = true;
            blockers.Add(CollectorTexts.CalibrationBlockerQueueVsMatch());
        }
        else if (lockedReply is null)
        {
            blockers.Add(lockReason ?? CollectorTexts.CalibrationBlockerNoRequest());
        }
        else if (genuinePops.Length == 0)
        {
            // The request/echo pair already names the opcode; what is still missing is one
            // real match, which is the only thing that proves what "matched" looks like on
            // this build. Nothing else the player can do substitutes for it.
            blockers.Add(CollectorTexts.CalibrationBlockerNoMatch());
        }
        else
        {
            var lockedPairs = pairs.Where(pair => pair.ReplyOpcode == lockedReply.Value).ToArray();
            // LockPop only ever returns a reply opcode whose pairs have a dominant request
            // opcode, so this cannot be null; the stray pairs are dropped with it.
            var request = DominantRequest(lockedPairs)!.Value;
            requestOpcode = request;
            lockedPairs = lockedPairs.Where(pair => pair.RequestOpcode == request).ToArray();
            messages.Add(CalibratedShape.Pop(template, announcement is { } found
                ? new CalibratedPop(CalibrationMatchSource.Announcement, found.Shape.Opcode, Length: found.Shape.Length)
                : marker is { } located
                    ? new CalibratedPop(CalibrationMatchSource.MarkerOffset, located.Shape.Opcode,
                        Length: located.Shape.Length, RouletteOffset: located.Offset)
                    : queued is not null
                        ? new CalibratedPop(CalibrationMatchSource.QueueRequest, request)
                        : declared
                            ? new CalibratedPop(CalibrationMatchSource.Announcement, matched.Pops[0].Opcode,
                                Length: template.Pop.ExpectedLength)
                            : new CalibratedPop(CalibrationMatchSource.ReplyState, lockedReply.Value,
                                Selectors: matched.Selectors)));
            samples["messages.CONTENT_FINDER_POP.opcode"] = lockedPairs.Length + genuinePops.Length;
            samples[ProfileLoader.CalibrationEvidenceKey] = lockedPairs.Length;
            if (timed is { } announced)
            {
                messages.Add(CalibratedShape.Announced(announced.Shape.Opcode, announced.Shape.Length));
                samples["messages." + CalibratedShape.AnnouncedName + ".opcode"] = announced.Samples.Count;
            }
        }

        // 2. Zone-load bursts, and which of them is the duty.
        var clusters = snapshot.Clusters;
        ZoneCluster? entry = announcement?.Entry ?? marker?.Entry ?? queued?.Entry ?? matched.Entry;
        var exit = entry is null
            ? null
            : FindExit(entry, clusters, rejections.Exits);

        if (clusters.Count == 0)
        {
            blockers.Add(CollectorTexts.CalibrationBlockerNoLogin());
        }

        if (entry is not null && exit is null)
        {
            blockers.Add(CollectorTexts.CalibrationBlockerFinishDuty());
        }

        // "换区次数不够" would only restate the two lines above once a duty is in play; it is
        // worth saying only when the player has finished a duty and the bursts still do not
        // add up, which means something was missed rather than not done yet.
        if (exit is not null && clusters.Count < MinClusters)
        {
            blockers.Add(CollectorTexts.CalibrationBlockerDutyCheckPending());
        }

        var decidingOverflow = DecidingOverflow(snapshot, template);
        if (decidingOverflow > 0)
        {
            blocked = true;
            // Re-logging keeps the evidence on purpose, so it keeps the overflow too; only
            // 重新观察 builds a new observer (review finding H-2).
            blockers.Add(CollectorTexts.CalibrationBlockerOverflow());
        }

        // 3. The zone marker: the template's length, once per burst, never outside one.
        var zoneLength = template.ZoneInitialization.ExpectedLength!.Value;
        if (clusters.Count >= MinClusters && decidingOverflow == 0 && entry is not null && exit is not null)
        {
            var zoneCandidates = ZoneShapes(snapshot, zoneLength)
                .Where(key => !rejections.ZoneKeys.Contains(key))
                .Where(key => MarksEnough(snapshot, key))
                .Where(key => OnceIn(entry, key) && OnceIn(exit, key))
                // A marker that carries the territory (GLOBAL) is the message that named the duty: another
                // shape of its length in the same bursts names nothing, and written as the marker it would
                // leave every record without a duty.
                .Where(key => !template.TerritoryInZone || NamesDuty(entry, key))
                .ToArray();
            if (zoneCandidates.Length == 1)
            {
                messages.Add(CalibratedShape.Zone(template, zoneCandidates[0].Opcode));
                samples["messages.ZONE_INITIALIZATION.opcode"] = ExactlyOnceCount(clusters, zoneCandidates[0]);
            }
            else if (zoneCandidates.Length > 1)
            {
                blocked = true;
                blockers.Add(CollectorTexts.CalibrationBlockerDutyTimeAmbiguous());
            }
            else if (NearlyZone(snapshot, template, zoneLength, rejections, entry, exit))
            {
                // The shape is there and behaves, it has just not been through enough zone
                // changes yet. Logging in only proves one of them; entering and leaving a duty
                // proves the other two, and one of the bursts on record is the lobby handshake,
                // which the game server's marker is never part of.
                blockers.Add(CollectorTexts.CalibrationBlockerDutyCheckPending());
            }
            else if (Contaminated(snapshot, zoneLength, rejections))
            {
                // The shape is in a burst but has also been seen on its own. On a clean capture
                // that disqualifies a zone marker; on a lossy one it is a trap, because a zone
                // load whose packets went missing never opens a burst, so the marker inside it
                // is filed as "travelled outside a load". The message must therefore not say
                // the build changed: that would send the player away to wait for a new version
                // of software that already works.
                blockers.Add(CollectorTexts.CalibrationBlockerDutyTimeChecking());
            }
            else
            {
                blocked = true;
                blockers.Add(CollectorTexts.CalibrationBlockerDutyUnsupported());
            }

            if (template.ZoneTerritory is { ExpectedLength: { } territoryLength } && entry is not null)
            {
                var territoryCandidates = OncePerCluster(snapshot, territoryLength)
                    .Where(key => entry.TerritoryHits.Any(hit => hit.Opcode == key.Opcode && hit.Length == key.Length))
                    .Where(key => OnceIn(entry, key) && OnceIn(exit, key))
                    .ToArray();
                if (territoryCandidates.Length == 1)
                {
                    messages.Add(CalibratedShape.Territory(template, territoryCandidates[0].Opcode));
                    samples["messages.ZONE_TERRITORY.opcode"] =
                        clusters.Count(cluster => cluster.TerritoryHits.Any(hit => hit.Opcode == territoryCandidates[0].Opcode));
                }
            }

            if (template.ReplyCarriesJob)
            {
                // The reply is the job message (GLOBAL): it is sent once per queue and never inside a load, so
                // the bursts cannot vouch for it. The replies of the locked pairing do.
                if (lockedReply is { } replyOpcode && requestOpcode is { } jobRequest &&
                    ReplyJobSamples(pairs, replyOpcode, jobRequest) is { } jobSamples)
                {
                    messages.Add(CalibratedShape.Job(template, replyOpcode));
                    samples["messages.PLAYER_JOB.opcode"] = jobSamples;
                }
            }
            else if (template.PlayerJob is { ExpectedLength: { } jobLength } jobTemplate &&
                entry is not null && exit is not null)
            {
                // A record only ever needs the job that was current on entry and on exit, so
                // those two bursts must vouch for the shape and the rest need only agree by
                // majority: the lobby handshake does not announce the job on every build, and
                // requiring it in every burst records every run on such a build as 职业未知.
                // A burst that contradicts the shape -- a reading outside the constraints, or
                // two readings that disagree -- still rules it out; a stray reading outside
                // every burst does not, and is counted for the report only.
                var jobDirection = jobTemplate.Direction;
                var jobCandidates = clusters
                    .SelectMany(cluster => cluster.JobValues.Keys)
                    .Distinct()
                    .Where(opcode => VouchesForJob(entry, opcode, jobDirection, jobLength) &&
                                     VouchesForJob(exit, opcode, jobDirection, jobLength))
                    .Where(opcode => !clusters.Any(cluster => ContradictsJob(cluster, opcode)))
                    .Where(opcode => clusters.Count(cluster => VouchesForJob(cluster, opcode, jobDirection, jobLength)) * 2 >= clusters.Count)
                    .OrderBy(opcode => opcode)
                    .ToArray();
                // Some builds announce the job on two messages at once (CN 2026.09.15: two opcodes,
                // the same bursts, the same value through four class changes). Candidates that never
                // read a different job in any burst are one answer, and demanding a single opcode
                // left every record on such a build 职业未知. The lowest opcode is taken so that
                // every machine on the build writes the same profile and the same share code.
                if (jobCandidates.Length > 1 && JobReadingsAgree(clusters, jobCandidates))
                {
                    jobCandidates = jobCandidates[..1];
                }

                if (jobCandidates.Length == 1)
                {
                    messages.Add(CalibratedShape.Job(template, jobCandidates[0]));
                    samples["messages.PLAYER_JOB.opcode"] =
                        clusters.Count(cluster => VouchesForJob(cluster, jobCandidates[0], jobDirection, jobLength));
                }
            }
        }

        // 4. Timeline.
        var events = BuildEvents(
            snapshot, template, roulettes, region, lockedReply, pairs, genuinePops, entry, exit, messages, source,
            timed);
        // Entry and exit say whether a burst corroborated the match, so on their own they read
        // as "this software never noticed you were in a duty". DutyZoneSeen is the plainer fact
        // underneath, so the card can separate "we did not see you enter" from "we saw it and
        // could not tie it to the roulette".
        var progress = new CalibrationProgress(
            pairs.Length > 0,
            genuinePops.Length > 0,
            clusters.Count,
            entry is not null,
            exit is not null,
            snapshot.PopShapeSeen > 0,
            clusters.Any(cluster => cluster.TerritoryHits.Count > 0),
            messages.Any(message => message.Name == "PLAYER_JOB"));
        var confirmed = pairs.Where(pair => pair.ReplyOpcode == lockedReply)
            .Select(pair => pair.RouletteId)
            .Concat(genuinePops.Select(pop => pop.RouletteId))
            .Distinct()
            .OrderBy(id => id)
            .ToArray();

        // A profile that infers the match from the queue can only tell a duty from a teleport
        // by the territory it lands in, so without ZONE_TERRITORY it can never enter one: the
        // run starts when the player queues and then sits at "matched" for ever, whatever they
        // play. Such a profile is worse than none, so it is not offered; calibration keeps
        // looking instead.
        //
        // The same line for any other draft that is not ready and has no reason to give: a popup found
        // by the roulette it carries with no duty the table knows after it - a patch-day duty missing
        // from the table, matches the player declined - waited with an empty list, and the card hid its
        // hint (audit 2026-10-20, C-8). Entering a duty is what such a draft waits for, too.
        var ready = blockers.Count == 0 && CalibratedShape.IsComplete(source, messages);
        if (!blocked && !ready && blockers.Count == 0)
        {
            blockers.Add(CollectorTexts.CalibrationBlockerNoDuty());
        }

        var status = blocked
            ? CalibrationDraftStatus.Blocked
            : ready
                ? CalibrationDraftStatus.Ready
                : CalibrationDraftStatus.Observing;
        return new CalibrationDraft(
            status,
            blockers,
            progress,
            events,
            status == CalibrationDraftStatus.Ready ? messages : Array.Empty<ProfileMessage>(),
            status == CalibrationDraftStatus.Ready ? requestOpcode : null,
            samples,
            confirmed,
            template.Source.ProfileId)
        {
            MatchSource = source,
            TimedAnnouncement = status == CalibrationDraftStatus.Ready ? timed : null,
            MatchSelectors = source == CalibrationMatchSource.ReplyState
                ? matched.Selectors
                : Array.Empty<CalibrationSelectorReading>(),
            DeclaredPop = declared,
        };
    }

    /// <summary>True for a pop carrying a reply state the player rejected as "matched" on its opcode.</summary>
    /// <param name="pop">Pop-shaped sample.</param>
    /// <param name="rejections">Candidates the user already rejected.</param>
    private static bool RejectedState(PopHit pop, CalibrationRejections rejections) =>
        !pop.WithinEcho && rejections.MatchStates.Any(state =>
            state.Opcode == pop.Opcode && CalibrationObserver.SameSelectors(state.Selectors, pop.Selectors));

    private static ushort? LockPop(
        CalibrationSnapshot snapshot,
        FinderPairHit[] pairs,
        IReadOnlyDictionary<ushort, MatchedState> matches,
        out UserText? reason,
        out bool ambiguous)
    {
        reason = null;
        ambiguous = false;
        if (pairs.Length == 0)
        {
            reason = CollectorTexts.CalibrationBlockerNoRequest();
            return null;
        }

        var qualifying = new List<ushort>();
        foreach (var group in pairs.GroupBy(pair => pair.ReplyOpcode))
        {
            var reply = group.Key;
            // Two client opcodes pairing with one reply opcode is not by itself an ambiguity:
            // on the 2026-09-01 client one request earns two replies, so a client message that
            // happens to carry the same small number in the same second can pair with the spare
            // one. A dominant request opcode decides; a single stray sighting does not.
            if (DominantRequest(group) is not { } dominant)
            {
                continue;
            }

            var ordered = group.Where(pair => pair.RequestOpcode == dominant)
                .OrderBy(pair => pair.ReplyAtUtc).ToArray();
            var distinctValues = ordered.Select(pair => pair.RouletteId).Distinct().Count();
            var separated = ordered.Length >= 2 && ordered[^1].ReplyAtUtc - ordered[0].ReplyAtUtc >= PairSeparation;
            var corroborated = matches[reply].Pops.Length > 0 || matches[reply].Ambiguous;
            var supported = (distinctValues >= 2 && separated) || corroborated;
            if (!supported)
            {
                continue;
            }

            // A shape that travels hundreds of times a session is ordinary traffic that
            // happened to echo a byte; one that is also a genuine pop is not. The request asked
            // about is the one the pairs agree on: the first pair can be a stray, and pairs are
            // kept for the life of the build (audit 2026-10-03, OCal-4).
            if (!corroborated &&
                (TooFrequent(snapshot, PacketDirection.ServerToClient, reply) ||
                 TooFrequent(snapshot, PacketDirection.ClientToServer, dominant)))
            {
                continue;
            }

            qualifying.Add(reply);
        }

        if (qualifying.Count == 1)
        {
            return qualifying[0];
        }

        if (qualifying.Count > 1)
        {
            ambiguous = true;
            return null;
        }

        // "等这次匹配成功" is wrong advice for a player who already matched, entered and left.
        // When a burst has already named a duty, the thing that did not arrive is the match
        // message itself, and the only move left is another roulette.
        reason = snapshot.Clusters.Any(cluster => cluster.TerritoryHits.Count > 0)
            ? CollectorTexts.CalibrationBlockerPopAfterDuty()
            : CollectorTexts.CalibrationBlockerTryOtherRoulette();
        return null;
    }

    /// <summary>The announcement learned as a message of its own, with the samples that named it.</summary>
    /// <param name="Shape">Opcode and length of the announcement.</param>
    /// <param name="Pops">One sample per duty entry, in order.</param>
    /// <param name="Entry">The entry the first sample supports.</param>
    private sealed record AnnouncedMatch(MessageKey Shape, PopHit[] Pops, ZoneCluster Entry);

    /// <summary>
    /// Finds the message that announces a match when the queue reply never carries one.
    ///
    /// The rule is the same one the reply path uses, applied to a shape the template does not
    /// name: it answers a request the player made on the connection they made it on, it arrives
    /// outside any load, and it precedes EVERY known-duty entry inside the match window. That
    /// last clause is necessary and, on a real machine, not sufficient - a duty load is escorted
    /// by traffic, and any of it may carry a small id at the right offset.
    ///
    /// What separates them, without asking anything of the player, is where the shape lives: a
    /// message belonging to a zone load travels in every load - duty entries, teleports, logins
    /// - while the announcement of a match is never inside one. So a shape that is a member of
    /// any burst is not a candidate, whatever a particular sample of it did.
    ///
    /// Only if that still leaves a tie does the last test apply: the announcement arrives when
    /// the player refuses the match, leaving no duty behind it at all, which an escort cannot do.
    /// It is deliberately last, because refusing a match costs the player a duty-finder penalty
    /// and a calibration must not require one.
    ///
    /// Before any of that, the shape must not have contradicted itself. Every test above looks
    /// only at the sightings that carried a requested roulette, and a list that counts through
    /// the small numbers - the retainer bell's rows carry their slot, 0 to 9, at this very byte
    /// on the CN 2026.09.15 client - always has one row that does. An announcement carries the
    /// queued roulette every time it is sent while the queue stands; the marker scan counted
    /// exactly that, so a shape it saw carrying anything else is refused (<see cref="Disagrees"/>).
    /// </summary>
    /// <param name="snapshot">Frozen observations.</param>
    /// <param name="template">Template lending the match window and the roulette field.</param>
    /// <param name="pairs">Request/echo pairs, for the requests an announcement can answer.</param>
    /// <param name="replyOpcodes">Opcodes a pair vouched for; the queue reply is not the pop.</param>
    /// <param name="rejections">Candidates the user, or the traffic, already rejected.</param>
    private static AnnouncedMatch? LockAnnouncement(
        CalibrationSnapshot snapshot, CalibrationTemplate template, FinderPairHit[] pairs,
        IEnumerable<ushort> replyOpcodes, CalibrationRejections rejections)
    {
        var entries = snapshot.Clusters
            .Where(cluster => cluster.TerritoryHits.Count > 0 && !rejections.Entries.Contains(cluster.LoadStartedAtUtc))
            .ToArray();
        if (entries.Length == 0 || pairs.Length == 0)
        {
            return null;
        }

        var replies = new HashSet<ushort>(replyOpcodes);
        var hits = snapshot.RouletteEchoHits
            .Where(hit => !replies.Contains(hit.Opcode) && !rejections.PopOpcodes.Contains(hit.Opcode))
            .Where(hit => !snapshot.Clusters.Any(cluster =>
                hit.AtUtc >= cluster.LoadStartedAtUtc && hit.AtUtc <= cluster.EndedAtUtc))
            .Where(hit => pairs.Any(pair => pair.ConnectionTag == hit.ConnectionTag &&
                pair.RouletteId == hit.RouletteId && pair.ReplyAtUtc < hit.AtUtc))
            .ToArray();
        var candidates = hits
            .GroupBy(hit => new MessageKey(PacketDirection.ServerToClient, hit.Opcode, hit.Length))
            .Select(group => (Shape: group.Key, Hits: group.ToArray()))
            .Where(candidate => !Disagrees(snapshot, template, candidate.Shape))
            .Where(candidate => !snapshot.Clusters.Any(cluster => cluster.Members.ContainsKey(candidate.Shape)))
            .Where(candidate => entries.All(entry => candidate.Hits.Any(hit => Precedes(hit, entry, template))))
            .ToArray();
        if (candidates.Length > 1)
        {
            candidates = candidates
                .Where(candidate => candidate.Hits.Any(hit => !entries.Any(entry => Precedes(hit, entry, template))))
                .ToArray();
        }

        if (candidates.Length != 1)
        {
            return null;
        }

        var chosen = candidates[0];
        var supporting = entries
            .Select(entry => (Entry: entry, Hit: chosen.Hits
                .Where(hit => Precedes(hit, entry, template))
                .OrderByDescending(hit => hit.AtUtc)
                .First()))
            .OrderBy(support => support.Hit.AtUtc)
            .ToArray();
        var pops = supporting
            .Select(support => new PopHit(
                support.Hit.ConnectionTag, support.Hit.Opcode, support.Hit.RouletteId, support.Hit.TMs,
                support.Hit.AtUtc, false, Array.Empty<CalibrationSelectorReading>()))
            .ToArray();
        return new AnnouncedMatch(chosen.Shape, pops,
            PreferredEntry(supporting.Select(item => item.Entry), snapshot.Clusters, rejections.Exits)!);
    }

    /// <summary>
    /// True when this shape may not be locked as the announcement: the marker scan saw it,
    /// while a queue stood, carry something other than the queued roulette at the template's
    /// roulette offset -- or the scan cannot answer for it at all. A shape the scan simply
    /// never looked at has contradicted nothing and is left to the other tests.
    ///
    /// One stray sighting is not a contradiction: the evidence is carried from run to run, so a
    /// single odd message would bar the true announcement for good, while a list disagrees on
    /// every row but one each time it is sent.
    ///
    /// But a position that never got a row while the marker tables were overflowing is not
    /// silence from the traffic, it is silence from the tables, and that is an unknown rather
    /// than an agreement. This test is the only guard this path has against a multiplexed
    /// opcode -- the 1.2.1 accident, where the learned pop also fired at the retainer bell and
    /// produced a false 匹配成功 while the real run was lost -- so an unknown is refused. Reading
    /// it as agreement let one overflow anywhere in the session wave through every later
    /// candidate the scan happened not to record, on RouletteEchoHits alone, without the
    /// stronger tests LockMarker applies (2026-09-21 full-audit finding 8). Refusing costs
    /// the player nothing they cannot get back: LockMarker and then the queue inference
    /// still stand behind this path.
    /// </summary>
    /// <param name="snapshot">Frozen observations.</param>
    /// <param name="template">Template lending the roulette offset.</param>
    /// <param name="shape">Candidate announcement.</param>
    private static bool Disagrees(CalibrationSnapshot snapshot, CalibrationTemplate template, MessageKey shape)
    {
        if (template.Pop.Field("roulette_id") is not { } field)
        {
            return false;
        }

        var agreed = snapshot.Markers.FirstOrDefault(marker =>
            marker.Opcode == shape.Opcode && marker.Length == shape.Length && marker.Offset == field.Offset)?.Hits ?? 0;
        if (agreed == 0 && snapshot.MarkerOverflow > 0)
        {
            return true;
        }

        // Checked after the overflow test on purpose: with a table that overflowed, a shape
        // missing from the totals is one more position the scan could not take, not one it
        // looked at and found nothing against.
        if (!snapshot.MarkerShapeTotals.TryGetValue((shape.Opcode, shape.Length), out var total))
        {
            return false;
        }

        return total - agreed >= MinDisagreements;
    }

    /// <summary>How close two sightings of one roulette must be to read as one popup on the timeline.</summary>
    internal static readonly TimeSpan PopRunGap = TimeSpan.FromSeconds(60);

    /// <summary>Groups time-ordered pops into runs: the same roulette, each within <see cref="PopRunGap"/> of the last.</summary>
    /// <param name="ordered">Pops in time order.</param>
    private static IEnumerable<IReadOnlyList<PopHit>> PopRuns(IEnumerable<PopHit> ordered)
    {
        List<PopHit>? run = null;
        foreach (var pop in ordered)
        {
            if (run is not null && run[^1].RouletteId == pop.RouletteId && pop.AtUtc - run[^1].AtUtc <= PopRunGap)
            {
                run.Add(pop);
                continue;
            }

            if (run is not null)
            {
                yield return run;
            }

            run = new List<PopHit> { pop };
        }

        if (run is not null)
        {
            yield return run;
        }
    }

    /// <summary>Sightings that must disagree before <see cref="Disagrees"/> refuses a shape.</summary>
    internal const int MinDisagreements = 2;

    /// <summary>True when the hit sits inside the match window before a burst's load.</summary>
    /// <param name="hit">Timed roulette-echo hit.</param>
    /// <param name="entry">Burst that named a duty.</param>
    /// <param name="template">Template lending the match window.</param>
    private static bool Precedes(RouletteEchoHit hit, ZoneCluster entry, CalibrationTemplate template) =>
        hit.AtUtc < entry.LoadStartedAtUtc && entry.LoadStartedAtUtc - hit.AtUtc <= template.MatchWindow;

    /// <summary>The announcement found at an offset the traffic named, with what named it.</summary>
    /// <param name="Shape">Opcode and length of the announcement.</param>
    /// <param name="Offset">Byte offset the roulette id sits at.</param>
    /// <param name="Pops">One sample per sighting, in order.</param>
    /// <param name="Entry">The first known-duty entry a sighting precedes, when there is one.</param>
    private sealed record MarkedMatch(MessageKey Shape, int Offset, PopHit[] Pops, ZoneCluster? Entry);

    /// <summary>
    /// Finds the announcement without assuming where its roulette id sits.
    ///
    /// The reply and the offset-16 announcement paths both read the byte the template's pop
    /// declares. On a build that splits the queue reply from the match announcement that byte
    /// is a guess, and a wrong guess is indistinguishable from silence. This path reads the
    /// observer's scanned positions instead (<see cref="MarkerCandidate"/>): a position
    /// qualifies when it carried the queued roulette on every occurrence of its shape the scan
    /// looked at, for at least <see cref="MinMarkerRoulettes"/> different roulettes.
    ///
    /// Shapes that travel inside zone loads are dropped only to break a tie, the same way the
    /// offset-16 path does it: a message belonging to a load appears in every load, and the
    /// announcement of a match appears in none.
    /// </summary>
    /// <param name="snapshot">Frozen observations.</param>
    /// <param name="template">Template lending the match window.</param>
    /// <param name="pairs">Request/echo pairs; without one there is no request to answer.</param>
    /// <param name="replyOpcodes">Opcodes a pair vouched for; the queue reply is not the pop.</param>
    /// <param name="rejections">Candidates the user already rejected.</param>
    private static MarkedMatch? LockMarker(
        CalibrationSnapshot snapshot, CalibrationTemplate template, FinderPairHit[] pairs,
        IEnumerable<ushort> replyOpcodes, CalibrationRejections rejections)
    {
        if (pairs.Length == 0 || snapshot.Markers.Count == 0)
        {
            return null;
        }

        var replies = new HashSet<ushort>(replyOpcodes);
        var candidates = snapshot.Markers
            .Where(candidate => !replies.Contains(candidate.Opcode) &&
                !rejections.PopOpcodes.Contains(candidate.Opcode))
            .Where(candidate => candidate.RouletteIds.Count >= MinMarkerRoulettes)
            // Every message of this shape the scan looked at carried the queued roulette. A
            // position that hit on some of them is a byte that happens to land on a small
            // number, which roughly one message in 256 does.
            .Where(candidate => snapshot.MarkerShapeTotals.TryGetValue(
                (candidate.Opcode, candidate.Length), out var total) && total == candidate.Hits)
            // An announcement can carry the queued roulette at more than one offset. Positions of
            // one shape that agree on every sighting are one answer rather than an ambiguity, and
            // the lowest offset is taken so that every machine on the build writes the same
            // profile and share code, as with the job's twins (audit 2026-10-03, OCal-7).
            .GroupBy(candidate => candidate.Shape)
            .SelectMany(Twins)
            .ToArray();
        if (candidates.Length > 1)
        {
            candidates = candidates
                .Where(candidate => !snapshot.Clusters.Any(cluster => cluster.Members.ContainsKey(candidate.Shape)))
                .ToArray();
        }

        if (candidates.Length != 1)
        {
            return null;
        }

        var chosen = candidates[0];
        var pops = chosen.Sightings
            .OrderBy(sighting => sighting.AtUtc)
            .Select(sighting => new PopHit(
                sighting.ConnectionTag, chosen.Opcode, sighting.RouletteId, sighting.TMs, sighting.AtUtc,
                false, Array.Empty<CalibrationSelectorReading>()))
            .ToArray();
        if (pops.Length == 0)
        {
            return null;
        }

        var entries = snapshot.Clusters
            .Where(cluster => cluster.TerritoryHits.Count > 0 && !rejections.Entries.Contains(cluster.LoadStartedAtUtc))
            .Where(cluster => pops.Any(pop => pop.AtUtc < cluster.LoadStartedAtUtc &&
                cluster.LoadStartedAtUtc - pop.AtUtc <= template.MatchWindow));
        return new MarkedMatch(chosen.Shape, chosen.Offset, pops, PreferredEntry(entries, snapshot.Clusters, rejections.Exits));
    }

    /// <summary>
    /// The positions of one shape that qualified, collapsed to the lowest when they all agree on
    /// every sighting; left as they are, and so ambiguous, when any two of them part company.
    /// </summary>
    /// <param name="shape">Qualifying positions of one opcode and length.</param>
    private static IEnumerable<MarkerCandidate> Twins(IGrouping<MessageKey, MarkerCandidate> shape)
    {
        var ordered = shape.OrderBy(candidate => candidate.Offset).ToArray();
        return ordered.All(candidate => candidate.Sightings.SequenceEqual(ordered[0].Sightings))
            ? ordered[..1]
            : ordered;
    }

    /// <summary>A match taken from the player's own request, with the duty that confirms it.</summary>
    /// <param name="Pops">One sample per request that a duty entry followed.</param>
    /// <param name="Entry">The first such duty entry.</param>
    private sealed record QueuedMatch(PopHit[] Pops, ZoneCluster Entry)
    {
        /// <summary>
        /// Every request with the duty entry it explains, in time order. The pop above keeps only
        /// the requests, and the timing rule has to ask what happened between each request and
        /// its own entry.
        /// </summary>
        public IReadOnlyList<(PopHit Pop, ZoneCluster Entry)> Chains { get; init; } =
            Array.Empty<(PopHit, ZoneCluster)>();
    }

    /// <summary>
    /// Reads the match from the player's own request instead of from the server's announcement.
    ///
    /// This is the weakest path and the last one tried. It exists because a build can put the
    /// announcement somewhere no scan finds, and the alternative is recording nothing at all.
    /// The chain it accepts is the one the announcement would have corroborated, minus the
    /// corroboration: the player asked the finder for a roulette, and the next thing that
    /// happened to them was entering a duty the duty table recognises.
    ///
    /// What it can get wrong is bounded and worth saying plainly: a player who queues, cancels,
    /// and then enters a duty some other way within the hour has that duty recorded against the
    /// roulette they cancelled. Nothing here can tell those apart, so everything downstream is
    /// labelled as inferred rather than observed.
    /// </summary>
    /// <param name="snapshot">Frozen observations.</param>
    /// <param name="pairs">Request/echo pairs; the request is the message that stands in.</param>
    /// <param name="lockedReply">The reply opcode, so only vouched-for requests are used.</param>
    /// <param name="rejectedEntries">
    /// Load starts of entries the player said no request of theirs led to. Such an entry explains
    /// nothing, and it still stands between an older request and any later entry.
    /// </param>
    /// <param name="rejectedExits">Load starts of bursts the player said were not a duty's exit.</param>
    private static QueuedMatch? InferFromQueue(
        CalibrationSnapshot snapshot, FinderPairHit[] pairs, ushort lockedReply, IReadOnlySet<DateTimeOffset> rejectedEntries,
        IReadOnlySet<DateTimeOffset> rejectedExits)
    {
        var entries = snapshot.Clusters
            .Where(cluster => cluster.TerritoryHits.Count > 0)
            .OrderBy(cluster => cluster.LoadStartedAtUtc)
            .ToArray();
        var requests = pairs
            .Where(pair => pair.ReplyOpcode == lockedReply)
            .Select(pair => (Pair: pair, At: RequestAt(pair)))
            .OrderBy(request => request.At)
            .ToArray();
        if (entries.Length == 0 || requests.Length == 0)
        {
            return null;
        }

        var chains = new List<(PopHit Pop, ZoneCluster Entry)>();
        foreach (var entry in entries.Where(entry => !rejectedEntries.Contains(entry.LoadStartedAtUtc)))
        {
            // The request that explains an entry is the last one before it, and only when no
            // other duty stands between them: an older queue has already been spent.
            var request = requests
                .Where(candidate => candidate.At < entry.LoadStartedAtUtc &&
                    entry.LoadStartedAtUtc - candidate.At <= QueueWindow)
                .OrderByDescending(candidate => candidate.At)
                .Select(candidate => (Pair: candidate.Pair, At: (DateTimeOffset?)candidate.At))
                .FirstOrDefault();
            if (request.At is not { } requestedAt ||
                entries.Any(other => other.LoadStartedAtUtc > requestedAt &&
                    other.LoadStartedAtUtc < entry.LoadStartedAtUtc))
            {
                continue;
            }

            chains.Add((new PopHit(
                request.Pair.ConnectionTag, request.Pair.RequestOpcode, request.Pair.RouletteId,
                request.Pair.RequestTMs, requestedAt, false, Array.Empty<CalibrationSelectorReading>()), entry));
        }

        if (chains.Count == 0)
        {
            return null;
        }

        var ordered = chains.OrderBy(chain => chain.Pop.AtUtc).ToArray();
        return new QueuedMatch(ordered.Select(chain => chain.Pop).ToArray(),
            PreferredEntry(ordered.Select(chain => chain.Entry), snapshot.Clusters, rejectedExits)!)
        {
            Chains = ordered,
        };
    }

    // A missed exit on an old connection can never arrive after a relogin. Prefer a
    // complete, already corroborated duty chain so retained evidence does not pin progress
    // to that old entry forever. Do not manufacture an exit across connections. "Complete" is
    // judged as Derive finds the exit, without the bursts the player rejected as one: judged over
    // every burst, an entry whose only exit was rejected stayed preferred and the draft asked the
    // player to finish that duty for good (review 2026-12-16).
    private static ZoneCluster? PreferredEntry(
        IEnumerable<ZoneCluster> entries, IReadOnlyList<ZoneCluster> clusters, IReadOnlySet<DateTimeOffset> rejectedExits) =>
        entries.OrderBy(entry => FindExit(entry, clusters, rejectedExits) is null)
            .ThenBy(entry => entry.LoadStartedAtUtc).FirstOrDefault();

    /// <summary>The first burst on the entry's connection at least <see cref="MinDutyDuration"/> later that was not rejected as an exit.</summary>
    private static ZoneCluster? FindExit(
        ZoneCluster entry, IReadOnlyList<ZoneCluster> clusters, IReadOnlySet<DateTimeOffset> rejectedExits) =>
        clusters.Where(cluster => cluster.ConnectionTag == entry.ConnectionTag &&
                !rejectedExits.Contains(cluster.LoadStartedAtUtc) &&
                cluster.LoadStartedAtUtc - entry.LoadStartedAtUtc >= MinDutyDuration)
            .OrderBy(cluster => cluster.LoadStartedAtUtc).FirstOrDefault();

    /// <summary>Wall-clock time the client sent a paired request.</summary>
    /// <param name="pair">Request/echo pair.</param>
    private static DateTimeOffset RequestAt(FinderPairHit pair) =>
        pair.ReplyAtUtc - TimeSpan.FromMilliseconds(pair.ReplyTMs - pair.RequestTMs);

    /// <summary>The part of the snapshot's overflow that a draft on <paramref name="template"/> reads (<see cref="DecidingOverflow(int, IReadOnlyDictionary{string, int}, IReadOnlyDictionary{ushort, int}, IEnumerable{FinderPairHit}, bool)"/>).</summary>
    internal static int DecidingOverflow(CalibrationSnapshot snapshot, CalibrationTemplate template) =>
        DecidingOverflow(snapshot.OverflowCount, snapshot.OverflowSources, snapshot.PopOverflow, snapshot.Pairs,
            template.SeparateReply);

    /// <summary>
    /// Owner 2026-12-04. The overflow that voids the draft's claims: the total less what fell out of tables
    /// no decision here reads. The lifetime opcode counts and the evidence-wide job violations only feed the
    /// report; the per-session counts behind the frequency gates do not, and count
    /// (<see cref="CalibrationOverflowSource.SessionOpcodes"/>, audit 2026-12-06, C2-1).
    /// On a template whose reply is the pop, the draft reads pop samples only of an opcode some request pair
    /// has as its reply; samples another opcode lost - ordinary traffic in the pop's shape, refused thousands
    /// of times - change nothing it decides, until a pair names that opcode as a reply, when they count
    /// again. A template whose pop is a message of its own (<see cref="CalibrationTemplate.SeparateReply"/>)
    /// reads every opcode's samples, so there they all count. The shared-calibration checks read the total.
    /// </summary>
    internal static int DecidingOverflow(int total, IReadOnlyDictionary<string, int> sources,
        IReadOnlyDictionary<ushort, int> popOverflow, IEnumerable<FinderPairHit> pairs, bool separateReply)
    {
        var reportOnly = sources.GetValueOrDefault(CalibrationOverflowSource.Opcodes) +
            sources.GetValueOrDefault(CalibrationOverflowSource.JobViolations);
        var replies = pairs.Select(pair => pair.ReplyOpcode).ToHashSet();
        var unreadPops = separateReply ? 0
            : popOverflow.Where(entry => !replies.Contains(entry.Key)).Sum(entry => entry.Value);
        return Math.Max(0, total - reportOnly - unreadPops);
    }

    /// <summary>True for a shape some single capture session saw more than <see cref="MaxCandidateOccurrences"/> times (C-4).</summary>
    private static bool TooFrequent(CalibrationSnapshot snapshot, PacketDirection direction, ushort opcode) =>
        snapshot.FrequentOpcodes.Contains((direction, opcode));

    internal static IReadOnlyList<MessageKey> OncePerCluster(CalibrationSnapshot snapshot, int length)
    {
        var clusters = snapshot.Clusters;
        var result = new List<MessageKey>();
        // A missed burst files both the marker and territory as outside. Apply the same
        // bounded tolerance to both, so one missed exit cannot poison all future calibration.
        foreach (var key in ZoneShapes(snapshot, length).Where(key => Behaves(snapshot, key)))
        {
            if (ExactlyOnceCount(clusters, key) >= MinClusters)
            {
                result.Add(key);
            }
        }

        return result;
    }

    /// <summary>Bursts in which a shape appeared exactly once.</summary>
    /// <param name="clusters">Bursts to count over.</param>
    /// <param name="key">Shape to count.</param>
    internal static int ExactlyOnceCount(IReadOnlyList<ZoneCluster> clusters, MessageKey key) =>
        clusters.Count(cluster => cluster.Members.TryGetValue(key, out var count) && count == 1);

    /// <summary>
    /// True when a shape of the template's length lives inside a burst and has also been seen
    /// outside one. That combination is what a lossy capture looks like from in here: the shape
    /// did not change, some of the loads it belongs to were never assembled.
    /// </summary>
    /// <param name="snapshot">Frozen observations.</param>
    /// <param name="length">Template's zone-marker length.</param>
    /// <param name="rejections">Shapes the user already rejected.</param>
    private static bool Contaminated(
        CalibrationSnapshot snapshot, int length, CalibrationRejections rejections) =>
        ContaminatedShapes(snapshot, length).Any(key => !rejections.ZoneKeys.Contains(key));

    /// <summary>Template-length shapes a burst holds that were also seen outside one.</summary>
    /// <param name="snapshot">Frozen observations.</param>
    /// <param name="length">Template's zone-marker length.</param>
    internal static IEnumerable<MessageKey> ContaminatedShapes(CalibrationSnapshot snapshot, int length) =>
        snapshot.Clusters
            .SelectMany(cluster => cluster.Members.Keys)
            .Where(key => key.Direction == PacketDirection.ServerToClient && key.Length == length)
            .Distinct()
            .Where(snapshot.OutsideCounts.ContainsKey);

    /// <summary>
    /// True when a shape of the template's length is behaving like the marker but has not been
    /// through enough zone changes yet. This separates "keep playing" from "this build's zone
    /// message is a different size", which the 2026-09-10 session could not tell apart. On a template
    /// whose marker carries the territory (GLOBAL) the shape must also have named the duty, as a
    /// candidate must: the load's other shape of that length is in every burst and never becomes one,
    /// so it kept the card on "keep playing" for good (review 2026-12-16).
    /// </summary>
    /// <param name="snapshot">Frozen observations.</param>
    /// <param name="template">Template lending the shapes.</param>
    /// <param name="length">The template's zone-marker length.</param>
    /// <param name="rejections">Shapes the user already rejected.</param>
    /// <param name="entry">Duty entry supported by the chosen match.</param>
    /// <param name="exit">Exit following that same entry.</param>
    private static bool NearlyZone(CalibrationSnapshot snapshot, CalibrationTemplate template, int length,
        CalibrationRejections rejections, ZoneCluster entry, ZoneCluster exit) =>
        ZoneShapes(snapshot, length)
            .Where(key => !rejections.ZoneKeys.Contains(key))
            .Where(key => Outside(snapshot, key) <= MaxZoneOutside)
            .Where(key => !template.TerritoryInZone || NamesDuty(entry, key))
            .Any(key => OnceIn(entry, key) && OnceIn(exit, key));

    /// <summary>Server shapes of one length that a zone load holds, whatever they do elsewhere.</summary>
    /// <param name="snapshot">Frozen observations.</param>
    /// <param name="length">Payload length to look for.</param>
    internal static IEnumerable<MessageKey> ZoneShapes(CalibrationSnapshot snapshot, int length) =>
        snapshot.Clusters
            .SelectMany(cluster => cluster.Members.Keys)
            .Where(key => key.Direction == PacketDirection.ServerToClient && key.Length == length)
            .Distinct();

    /// <summary>Occurrences of a shape outside every burst.</summary>
    /// <param name="snapshot">Frozen observations.</param>
    /// <param name="key">Shape to count.</param>
    internal static int Outside(CalibrationSnapshot snapshot, MessageKey key) =>
        snapshot.OutsideCounts.TryGetValue(key, out var count) ? count : 0;

    /// <summary>
    /// True when a shape marks enough zone loads, exactly once each, to carry the sightings it
    /// has outside one. Both halves matter: the count alone would admit a shape that travels
    /// constantly on a long evening, and the ratio alone would admit one seen twice in total.
    /// </summary>
    /// <param name="snapshot">Frozen observations.</param>
    /// <param name="key">Shape to judge.</param>
    internal static bool MarksEnough(CalibrationSnapshot snapshot, MessageKey key) =>
        ExactlyOnceCount(snapshot.Clusters, key) >= MinClusters && Behaves(snapshot, key);

    /// <summary>
    /// True when a shape's sightings outside a load are few enough to be the burst boundary
    /// rather than the shape's own behaviour. Asked without the "enough loads yet" half, so the
    /// report can say "no shape fits" rather than "not enough zone changes yet".
    /// </summary>
    /// <param name="snapshot">Frozen observations.</param>
    /// <param name="key">Shape to judge.</param>
    internal static bool Behaves(CalibrationSnapshot snapshot, MessageKey key)
    {
        var marked = ExactlyOnceCount(snapshot.Clusters, key);
        var outside = Outside(snapshot, key);
        // The outside sightings are counted over the evidence's whole life, while the bursts kept are only the newest
        // (C-4); the loads let go still count as marked, so both sides of the ratio cover the same span (re-review
        // 2026-10-20, RV1-1).
        var markedEver = (long)marked + snapshot.RetiredOnceCounts.GetValueOrDefault(key);
        return marked > 0 && (outside <= MaxZoneOutside || (long)outside * ZoneOutsidePerBurst <= markedEver);
    }

    private static bool OnceIn(ZoneCluster cluster, MessageKey key) =>
        cluster.Members.TryGetValue(key, out var count) && count == 1;

    /// <summary>
    /// A burst vouches for a job shape when it carried the shape at the template's length,
    /// every reading satisfied the constraints, and every reading agreed.
    /// </summary>
    internal static bool VouchesForJob(ZoneCluster cluster, ushort opcode, PacketDirection direction, int length) =>
        cluster.Members.ContainsKey(new MessageKey(direction, opcode, length)) &&
        !ContradictsJob(cluster, opcode) &&
        cluster.JobValues.TryGetValue(opcode, out var values) && values.Count > 0;

    /// <summary>
    /// True when, in every burst, all the candidates that spoke read the same job. A burst one of
    /// them is absent from says nothing; one where two of them name different jobs means at least
    /// one is not the job message.
    /// </summary>
    /// <param name="clusters">Every burst observed.</param>
    /// <param name="opcodes">Candidates that each passed the job rule on their own.</param>
    private static bool JobReadingsAgree(IReadOnlyList<ZoneCluster> clusters, IReadOnlyList<ushort> opcodes) =>
        clusters.All(cluster => opcodes
            .SelectMany(opcode => cluster.JobValues.TryGetValue(opcode, out var values) ? values : Array.Empty<long>())
            .Distinct()
            .Count() <= 1);

    /// <summary>A burst contradicts a job shape when a reading broke the constraints or two readings disagreed.</summary>
    internal static bool ContradictsJob(ZoneCluster cluster, ushort opcode) =>
        cluster.JobViolations.ContainsKey(opcode) ||
        (cluster.JobValues.TryGetValue(opcode, out var values) && values.Distinct().Count() > 1);

    /// <summary>
    /// The pairs <see cref="Derive"/> reads: none of a reply opcode the player rejected, and none a rejected
    /// 排本 line stood for.
    /// </summary>
    /// <param name="pairs">Request/echo pairs observed.</param>
    /// <param name="rejections">Candidates the user already rejected.</param>
    internal static FinderPairHit[] UsablePairs(IEnumerable<FinderPairHit> pairs, CalibrationRejections rejections) =>
        pairs.Where(pair => !rejections.PopOpcodes.Contains(pair.ReplyOpcode))
            .Where(pair => !rejections.Requests.Any(line => (RequestAt(pair) - line).Duration() < RequestLineSpan))
            .ToArray();

    /// <summary>
    /// The request a one-message sample can answer: the latest pair of its opcode, connection and roulette whose
    /// request and echo both came before it, or null. Only that opcode pair and that connection can supply it;
    /// wall-clock times keep the order across retained capture sessions.
    /// </summary>
    /// <param name="pop">One-message sample.</param>
    /// <param name="pairs">Pairs to look in.</param>
    internal static FinderPairHit? RequestBefore(PopHit pop, IEnumerable<FinderPairHit> pairs) =>
        pairs.Where(pair => pair.ReplyOpcode == pop.Opcode && pair.ConnectionTag == pop.ConnectionTag &&
                pair.RouletteId == pop.RouletteId && pair.ReplyAtUtc < pop.AtUtc && RequestAt(pair) < pop.AtUtc)
            .OrderByDescending(RequestAt).FirstOrDefault();

    /// <summary>
    /// The duty loads a one-message sample leads to as <see cref="MatchedState"/> reads it, or null when it can lead
    /// to none: it arrived inside a load, no request preceded it (<see cref="RequestBefore"/>), or a duty load began
    /// between that request and it - a request already followed by a duty entry cannot authenticate a late in-duty
    /// or post-exit status, even if another load later follows it. An entry the player said no match led to
    /// supports nothing. The observer reads its held samples the same way before it lets one go
    /// (CalibrationObserver.SpareSample).
    /// </summary>
    /// <param name="pop">One-message sample.</param>
    /// <param name="clusters">Zone-load bursts.</param>
    /// <param name="pairs">Pairs that may supply its request.</param>
    /// <param name="matchWindow">Maximum candidate-to-entry interval from the template.</param>
    /// <param name="rejectedEntries">Load starts of entries the player said no match led to.</param>
    internal static ZoneCluster[]? EntriesAfter(
        PopHit pop, IReadOnlyList<ZoneCluster> clusters, IEnumerable<FinderPairHit> pairs, TimeSpan matchWindow,
        IReadOnlySet<DateTimeOffset> rejectedEntries)
    {
        if (clusters.Any(cluster => pop.AtUtc >= cluster.LoadStartedAtUtc && pop.AtUtc <= cluster.EndedAtUtc) ||
            RequestBefore(pop, pairs) is not { } request ||
            clusters.Any(cluster => cluster.TerritoryHits.Count > 0 &&
                cluster.LoadStartedAtUtc > RequestAt(request) && cluster.LoadStartedAtUtc <= pop.AtUtc))
        {
            return null;
        }

        return clusters.Where(cluster => cluster.TerritoryHits.Count > 0 &&
            !rejectedEntries.Contains(cluster.LoadStartedAtUtc) &&
            cluster.LoadStartedAtUtc > pop.AtUtc &&
            cluster.LoadStartedAtUtc - pop.AtUtc <= matchWindow).ToArray();
    }

    /// <summary>True when the loads are one duty entry naming one territory: an unambiguous chain.</summary>
    /// <param name="entries">Duty loads a sample leads to (<see cref="EntriesAfter"/>).</param>
    internal static bool OneDuty(IReadOnlyList<ZoneCluster> entries) =>
        entries.Count == 1 && entries[0].TerritoryHits.Select(hit => hit.TerritoryId).Distinct().Count() == 1;

    /// <summary>
    /// True when <see cref="Derive"/>, reading the evidence as it stands, would count <paramref name="pop"/> as an
    /// unambiguous chain to one duty: from the pairs it keeps after the player's rejections (<see cref="UsablePairs"/>)
    /// only those of the dominant request of the sample's opcode, a state the player did not reject, and an entry
    /// the player did not reject.
    /// </summary>
    /// <param name="pop">One-message sample.</param>
    /// <param name="clusters">Zone-load bursts.</param>
    /// <param name="pairs">Every pair observed.</param>
    /// <param name="matchWindow">Maximum candidate-to-entry interval from the template.</param>
    /// <param name="rejections">Candidates the user already rejected.</param>
    internal static bool ChainsToOneDuty(
        PopHit pop, IReadOnlyList<ZoneCluster> clusters, IEnumerable<FinderPairHit> pairs, TimeSpan matchWindow,
        CalibrationRejections rejections)
    {
        var usable = UsablePairs(pairs.Where(pair => pair.ReplyOpcode == pop.Opcode), rejections);
        return !pop.WithinEcho && !RejectedState(pop, rejections) && DominantRequest(usable) is { } dominant &&
            EntriesAfter(pop, clusters, usable.Where(pair => pair.RequestOpcode == dominant), matchWindow,
                rejections.Entries) is { } entries &&
            OneDuty(entries);
    }

    /// <summary>
    /// Which state value means "matched" on this build, worked out from where messages of the
    /// locked opcode sit in time rather than from the value the template happens to carry.
    ///
    /// The template's value is only true of the build the template came from. The shipped CN
    /// profile's own provenance records three different values on one opcode - a reply to the
    /// request, the match itself, and a state update after leaving a duty - so a value cannot
    /// be assumed and cannot be ranked into place either. What the traffic does say is that a
    /// candidate follows a paired request for the same roulette, outside the echo and actual
    /// load, and precedes a unique known-duty entry within the template window. No reply state
    /// can become a match and no frequency or connection preference resolves an ambiguity.
    /// </summary>
    /// <param name="Selectors">The state that means "matched", as the template names its fields.</param>
    /// <param name="Pops">Samples carrying it, in order.</param>
    /// <param name="Ambiguous">Several states could be the match.</param>
    /// <param name="Contradicted">Everything that arrived on its own also arrives as a reply.</param>
    private sealed record MatchedState(
        IReadOnlyList<CalibrationSelectorReading> Selectors,
        PopHit[] Pops,
        bool Ambiguous,
        bool Contradicted)
    {
        /// <summary>The first uniquely supported entry; null while evidence is absent or ambiguous.</summary>
        public ZoneCluster? Entry { get; init; }

        /// <summary>Nothing decided yet.</summary>
        public static MatchedState None { get; } =
            new(Array.Empty<CalibrationSelectorReading>(), Array.Empty<PopHit>(), false, false);

        /// <summary>Works the state out from the samples on one opcode.</summary>
        /// <param name="pops">Samples on the locked opcode.</param>
        /// <param name="clusters">Zone-load bursts, to exclude anything that arrived inside one.</param>
        /// <param name="pairs">Pairs, for the roulette ids the player actually asked for.</param>
        /// <param name="matchWindow">Maximum candidate-to-entry interval from the template.</param>
        /// <param name="rejectedEntries">Load starts of entries the player said no match led to; they support nothing.</param>
        /// <param name="rejectedExits">Load starts of bursts the player said were not a duty's exit.</param>
        public static MatchedState From(
            IReadOnlyList<PopHit> pops, IReadOnlyList<ZoneCluster> clusters, IReadOnlyList<FinderPairHit> pairs,
            TimeSpan matchWindow, IReadOnlySet<DateTimeOffset> rejectedEntries, IReadOnlySet<DateTimeOffset> rejectedExits)
        {
            if (pops.Count == 0 || DominantRequest(pairs) is not { } dominant)
            {
                return None;
            }

            pairs = pairs.Where(pair => pair.RequestOpcode == dominant).ToArray();

            var replies = pops.Where(pop => pop.WithinEcho).ToArray();
            var chains = new List<(PopHit Pop, ZoneCluster Entry)>();
            var ambiguousEntry = false;
            foreach (var pop in pops.Where(pop => !pop.WithinEcho))
            {
                if (EntriesAfter(pop, clusters, pairs, matchWindow, rejectedEntries) is not { Length: > 0 } entries)
                {
                    continue;
                }

                if (replies.Any(reply => CalibrationObserver.SameSelectors(reply.Selectors, pop.Selectors)))
                {
                    // Retain contradiction only with a duty chain; an ordinary late echo
                    // without any entry is still observation, not version incompatibility.
                    chains.Add((pop, entries[0]));
                    continue;
                }

                if (!OneDuty(entries))
                {
                    ambiguousEntry = true;
                    continue;
                }

                chains.Add((pop, entries[0]));
            }

            if (ambiguousEntry)
            {
                return None with { Ambiguous = true };
            }

            if (chains.Count == 0)
            {
                return None;
            }

            var states = new List<IReadOnlyList<CalibrationSelectorReading>>();
            foreach (var (pop, _) in chains)
            {
                if (replies.Any(reply => CalibrationObserver.SameSelectors(reply.Selectors, pop.Selectors)) ||
                    states.Any(state => CalibrationObserver.SameSelectors(state, pop.Selectors)))
                {
                    continue;
                }

                states.Add(pop.Selectors);
            }

            if (states.Count == 0)
            {
                return None with { Contradicted = true };
            }

            if (states.Count > 1)
            {
                return None with { Ambiguous = true };
            }

            var chosen = states[0];
            var supported = chains.Where(chain => CalibrationObserver.SameSelectors(chain.Pop.Selectors, chosen))
                .OrderBy(chain => chain.Pop.AtUtc).ToArray();
            return new MatchedState(
                chosen,
                supported.Select(chain => chain.Pop).ToArray(),
                false,
                false)
            {
                Entry = PreferredEntry(supported.Select(chain => chain.Entry), clusters, rejectedExits),
            };
        }
    }

    /// <summary>Wall-clock HH:mm in the 显示时区, the clock the player reads the Desktop in.</summary>
    /// <param name="at">Instant to render.</param>
    private static string Local(DateTimeOffset at) =>
        DisplayTimeZone.ClockOf(at);

    private static IReadOnlyList<CalibrationEvent> BuildEvents(
        CalibrationSnapshot snapshot,
        CalibrationTemplate template,
        RouletteCatalog roulettes,
        Region region,
        ushort? lockedReply,
        FinderPairHit[] pairs,
        PopHit[] genuinePops,
        ZoneCluster? entry,
        ZoneCluster? exit,
        IReadOnlyList<ProfileMessage> messages,
        CalibrationMatchSource source,
        TimedAnnouncement? timed)
    {
        var events = new List<CalibrationEvent>();
        events.AddRange(TimedEvents(timed, roulettes, region));
        var territoryOpcode = messages.FirstOrDefault(message => message.Name == "ZONE_TERRITORY")?.Opcode ??
            (template.TerritoryInZone
                ? messages.FirstOrDefault(message => message.Name == "ZONE_INITIALIZATION")?.Opcode
                : null);
        var requests = new List<CalibrationEvent>();
        DateTimeOffset? lastRequest = null;
        foreach (var pair in pairs.Where(pair => pair.ReplyOpcode == lockedReply).OrderBy(pair => pair.ReplyAtUtc))
        {
            var requestedAt = pair.ReplyAtUtc - TimeSpan.FromMilliseconds(pair.ReplyTMs - pair.RequestTMs);
            if (lastRequest is { } last && requestedAt - last < RequestLineSpan)
            {
                continue;
            }

            lastRequest = requestedAt;
            requests.Add(new CalibrationEvent(
                Id("finder_request", pair.ReplyAtUtc - TimeSpan.FromMilliseconds(pair.ReplyTMs - pair.RequestTMs)),
                "finder_request", pair.RequestTMs,
                pair.ReplyAtUtc - TimeSpan.FromMilliseconds(pair.ReplyTMs - pair.RequestTMs),
                CollectorTexts.CalibrationEventFinderRequest(
                    roulettes.DisplayName((int)Math.Min(pair.RouletteId, int.MaxValue), region)),
                pair.RouletteId, null, null, true));
        }

        // When the match is inferred from the queue, the samples ARE the requests already
        // listed above. Printing them again as "匹配弹窗" would put two lines on the same
        // millisecond and claim the software saw a popup it never identified.
        //
        // Some builds send the announcement several times for one match (four times for one
        // alliance-raid match on the CN 2026.09.15 client). That is one popup on the player's
        // screen and one thing to confirm, so a run of the same roulette is one line.
        var shown = source == CalibrationMatchSource.QueueRequest ? Array.Empty<PopHit>() : genuinePops;
        foreach (var run in PopRuns(shown.OrderBy(pop => pop.AtUtc)))
        {
            var pop = run[0];
            events.Add(new CalibrationEvent(
                Id("pop", pop.AtUtc), "pop", pop.TMs, pop.AtUtc,
                run.Count > 1
                    ? CollectorTexts.CalibrationEventPopRepeated(
                        roulettes.DisplayName((int)Math.Min(pop.RouletteId, int.MaxValue), region), run.Count)
                    : CollectorTexts.CalibrationEventPop(
                        roulettes.DisplayName((int)Math.Min(pop.RouletteId, int.MaxValue), region)),
                pop.RouletteId, null, null, true));
        }

        var firstOnConnection = new HashSet<string>(StringComparer.Ordinal);
        foreach (var cluster in snapshot.Clusters)
        {
            string kind;
            UserText label;
            long? territoryId = null;
            string? dutyName = null;
            var required = false;
            if (ReferenceEquals(cluster, entry))
            {
                kind = "duty_enter";
                required = true;
                var hit = cluster.TerritoryHits.FirstOrDefault(hit => territoryOpcode is null || hit.Opcode == territoryOpcode);
                territoryId = hit?.TerritoryId;
                dutyName = hit?.DutyName;
                var queueOnly = source == CalibrationMatchSource.QueueRequest;
                label = dutyName is null
                    ? queueOnly ? CollectorTexts.CalibrationEventDutyEnterQueue() : CollectorTexts.CalibrationEventDutyEnter()
                    : queueOnly
                        ? CollectorTexts.CalibrationEventDutyEnterNamedQueue(dutyName)
                        : CollectorTexts.CalibrationEventDutyEnterNamed(dutyName);
            }
            else if (ReferenceEquals(cluster, exit))
            {
                kind = "duty_exit";
                required = true;
                // Which entry it closes. Without that the row reads as the end of whatever line
                // sits above it, which may be a queue made during the duty rather than the
                // entry, making the run look far shorter than it was.
                label = entry is null
                    ? CollectorTexts.CalibrationEventDutyExit()
                    : CollectorTexts.CalibrationEventDutyExitFor(entry.LoadStartedAtUtc);
            }
            else if (firstOnConnection.Add(cluster.ConnectionTag))
            {
                // Keep the wire kind for older clients. A load observed on this
                // connection does not establish a login or a relogin.
                kind = "login";
                label = CollectorTexts.CalibrationEventZoneLoad();
            }
            else if (cluster.TerritoryHits.FirstOrDefault(hit => territoryOpcode is null || hit.Opcode == territoryOpcode)
                     is { DutyName: not null } other)
            {
                // Only the entry the draft rests on is asked about, but every duty of the evening
                // was recognised the same way, and a bare "换区" reads as "the name is missing".
                kind = "zone";
                label = CollectorTexts.CalibrationEventZoneDuty(other.DutyName);
                territoryId = other.TerritoryId;
                dutyName = other.DutyName;
            }
            else
            {
                kind = "zone";
                label = CollectorTexts.CalibrationEventZone();
            }

            events.Add(new CalibrationEvent(
                Id(kind, cluster.LoadStartedAtUtc), kind, cluster.LoadStartTMs, cluster.LoadStartedAtUtc, label,
                null, territoryId, dutyName, required));
        }

        events.AddRange(RequestLines(requests, events));
        var ordered = events.OrderBy(item => item.AtUtc)
            .ThenBy(item => item.Kind, StringComparer.Ordinal)
            .ToArray();
        // Two events of one kind can land on the same millisecond (two connections opening
        // their first burst in one tick); the verdicts are keyed by this id, so it has to be
        // unique whatever the clock says.
        var used = new HashSet<string>(StringComparer.Ordinal);
        for (var index = 0; index < ordered.Length; index++)
        {
            var id = ordered[index].EventId;
            if (!used.Add(id))
            {
                var suffix = 2;
                while (!used.Add(id + "-" + suffix.ToString(CultureInfo.InvariantCulture)))
                {
                    suffix++;
                }

                ordered[index] = ordered[index] with
                {
                    EventId = id + "-" + suffix.ToString(CultureInfo.InvariantCulture),
                };
            }
        }

        return ordered;
    }

    /// <summary>
    /// The 开始排队 lines of the timeline (audit 2026-11-03, C-6). The requests are kept for the life of a
    /// build's evidence, and listing every one as a line to answer asked the player, after weeks of
    /// evidence, about a hundred queues shown by time of day alone - nobody can check those, and a check
    /// nobody can make is clicked through. The queues asked about are those of the local days the
    /// popup and duty-entry lines fall on - the evenings the draft rests on, which the player can
    /// remember - plus, for each such line, the latest request before it even when that was the day
    /// before. Queues of other days are not listed.
    /// </summary>
    /// <param name="requests">One line per request, each marked to be answered.</param>
    /// <param name="others">Every other line of the timeline.</param>
    private static IEnumerable<CalibrationEvent> RequestLines(
        IReadOnlyList<CalibrationEvent> requests, IReadOnlyList<CalibrationEvent> others)
    {
        var anchors = others.Where(item => item.RequiresConfirmation && item.Kind is "pop" or "duty_enter").ToArray();
        var days = anchors.Select(item => LocalDay(item.AtUtc)).ToHashSet();
        if (days.Count == 0 && requests.Count > 0)
        {
            // Nothing to confirm yet: the latest evening's queues show what has been seen so far.
            days.Add(LocalDay(requests.Max(item => item.AtUtc)));
        }

        var asked = new HashSet<int>();
        foreach (var anchor in anchors)
        {
            var latest = -1;
            for (var index = 0; index < requests.Count; index++)
            {
                if (requests[index].AtUtc <= anchor.AtUtc && (latest < 0 || requests[index].AtUtc >= requests[latest].AtUtc))
                {
                    latest = index;
                }
            }

            if (latest >= 0)
            {
                asked.Add(latest);
            }
        }

        return requests.Where((item, index) => asked.Contains(index) || days.Contains(LocalDay(item.AtUtc)));
    }

    /// <summary>The calendar day of an instant in the 显示时区: the day the player played on.</summary>
    /// <param name="at">Instant to place.</param>
    private static DateTime LocalDay(DateTimeOffset at) => DisplayTimeZone.Convert(at).Date;

    private static string Id(string kind, DateTimeOffset at) =>
        string.Create(CultureInfo.InvariantCulture, $"{kind}-{at.ToUnixTimeMilliseconds()}");
}
