using MentorRecorder.Collector.Domain;

namespace MentorRecorder.Collector.Protocol.Sharing;

/// <summary>
/// Where downloaded share codes and the bookkeeping around them are kept. Codes are candidates,
/// never profiles: no profile directory reads this store.
/// Implementations never throw for anything found on disk;
/// arguments that cannot name a region, build, template or code throw <see cref="ArgumentException"/>.
/// </summary>
public interface ISharedCalibrationStore
{
    /// <summary>Fingerprint of a readable but corrupt state file. Never exposed to the Desktop.</summary>
    string? RecoveryFingerprint(Region region, string gameBuild) => null;

    /// <summary>Keep this exact damaged file, then replace it with a local-only state. Returns the backup name only on success.</summary>
    string? RecoverState(Region region, string gameBuild, string fingerprint, DateTimeOffset nowUtc) => null;

    /// <summary>
    /// Records what a fetch produced: writes every candidate that decodes and hashes to its claim and
    /// describes this region and build, and remembers the attempt. A fetch that sent nothing records
    /// nothing. Never deletes a valid stored code, and overwrites one only when the index has revoked it and a
    /// new code is published under the same file name.
    /// </summary>
    /// <param name="region">Region the fetch was for.</param>
    /// <param name="gameBuild">Build the fetch was for.</param>
    /// <param name="templateSha256">Template in force; the attempt is remembered per template.</param>
    /// <param name="result">What the fetch produced.</param>
    /// <param name="nowUtc">When it finished.</param>
    SharedStoreWriteResult RecordFetch(
        Region region, string gameBuild, string templateSha256, SharedCalibrationFetchResult result, DateTimeOffset nowUtc);

    /// <summary>
    /// Stored codes for this region, build and template that are neither revoked by an index this machine
    /// read nor rejected, best first, at most <see cref="SharedCalibrationIndex.MaxCandidates"/>. None while
    /// the bookkeeping cannot be read.
    /// </summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    /// <param name="templateSha256">Hash of the template the codes must have been made under.</param>
    IReadOnlyList<SharedStoredCandidate> LoadCandidates(Region region, string gameBuild, string templateSha256);

    /// <summary>
    /// The stored code with this hash, judged as <see cref="LoadCandidates"/> judges every code but not limited to the
    /// best <see cref="SharedCalibrationIndex.MaxCandidates"/>; null when it is not stored, not for this template, revoked or
    /// rejected, or the bookkeeping cannot be read. A pasted code reads what the index said about it here (review
    /// 2026-12-14, item 42).
    /// </summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    /// <param name="templateSha256">Hash of the template the code must have been made under.</param>
    /// <param name="codeSha256">Hash of the code.</param>
    SharedStoredCandidate? LoadCandidate(Region region, string gameBuild, string templateSha256, string codeSha256) =>
        LoadCandidates(region, gameBuild, templateSha256)
            .FirstOrDefault(item => string.Equals(item.CodeSha256, codeSha256, StringComparison.Ordinal));

    /// <summary>Restrictions on an already identified code. Disarmed recovery may have no template or cached payload.</summary>
    internal SharedCodeHints? CodeHints(Region region, string gameBuild, string? templateSha256, string codeSha256) =>
        templateSha256 is not null && LoadCandidate(region, gameBuild, templateSha256, codeSha256) is { } code
            ? new SharedCodeHints(codeSha256, code.Submitters, code.FirstPublishedAtUtc, null, code.Conflicting,
                code.ShapePrior, code.Quarantined, code.QuarantineEpoch)
            : null;

    /// <summary>The last fetch attempt for this region, build and template, or null when there was none.</summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    /// <param name="templateSha256">Template in force.</param>
    SharedFetchRecord? LastFetch(Region region, string gameBuild, string templateSha256);

    /// <summary>
    /// Counts one capture session whose traffic contradicted a code. Idempotent per session id. The
    /// caller only reports healthy sessions (plan §4.2).
    /// </summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    /// <param name="templateSha256">Template in force.</param>
    /// <param name="codeSha256">The contradicted code.</param>
    /// <param name="sessionId">Capture session that contradicted it.</param>
    /// <param name="nowUtc">When.</param>
    SharedContradictionResult RecordContradiction(
        Region region, string gameBuild, string templateSha256, string codeSha256, string sessionId, DateTimeOffset nowUtc);

    /// <summary>
    /// True once enough distinct sessions contradicted this code under this template; null when the bookkeeping exists but
    /// cannot be read right now, so the answer is unknown. A caller that offers or admits a code treats unknown as
    /// rejected; one that would withdraw the profile in use acts only on a known rejection (re-review 2026-10-20, RV2-1).
    /// </summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    /// <param name="templateSha256">Template in force.</param>
    /// <param name="codeSha256">The code.</param>
    bool? IsRejected(Region region, string gameBuild, string templateSha256, string codeSha256);

    /// <summary>
    /// Remembers that the player chose not to use shared calibrations for this region and build
    /// (不用共享的，我自己校准). Kept apart from the contradiction records, whatever the template; cleared only
    /// by <see cref="ClearRejections"/>. True when it reached the disk.
    /// </summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    /// <param name="nowUtc">When the player said so.</param>
    bool RecordUserRejection(Region region, string gameBuild, DateTimeOffset nowUtc);

    /// <summary>
    /// True while the player's refusal of shared calibrations stands for this region and build; null when the bookkeeping
    /// exists but cannot be read right now (another process holds it), so the answer is unknown. A caller treats unknown
    /// as refused and does not keep it (audit 2026-10-20, E-2).
    /// </summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    bool? IsUserRejected(Region region, string gameBuild);

    /// <summary>
    /// Forgets every rejection for a build (重新观察), the player's own refusal included. Codes and fetch records stay.
    /// True when no rejection of the build is on record afterwards, also when there was none to forget; false when
    /// the records could not be read or rewritten, and they then stand.
    /// </summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    bool ClearRejections(Region region, string gameBuild);

    /// <summary>
    /// What the indexes this machine read for the build said about a code (plan §18.5): listed, revoked by any of
    /// them, or never seen - and never seen while the bookkeeping cannot be read. Reads the bookkeeping only;
    /// nothing is sent to answer it.
    /// </summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    /// <param name="codeSha256">The code.</param>
    SharedPublication Publication(Region region, string gameBuild, string codeSha256);

    /// <summary>
    /// Every code an index this machine read for the build has revoked, sorted. The publisher never takes a revocation back,
    /// so the list only grows (bounded); empty when nothing was revoked or the bookkeeping cannot be read. Reads the
    /// bookkeeping only; nothing is sent to answer it.
    /// </summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    IReadOnlyList<string> RevokedCodes(Region region, string gameBuild);

    /// <summary>
    /// Remembers that the shared profile with this document hash finished its watch (plan §18.4): a complete
    /// duty recorded and every audited criterion passed. Read back after a restart, so a profile that only
    /// recorded a duty while its audit was still waiting is watched again instead of trusted. True when written.
    /// </summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    /// <param name="profileSha256">Canonical hash of the written profile document.</param>
    /// <param name="nowUtc">When.</param>
    bool RecordSettled(Region region, string gameBuild, string profileSha256, DateTimeOffset nowUtc);

    /// <summary>True when <see cref="RecordSettled"/> was called for exactly this profile document.</summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    /// <param name="profileSha256">Canonical hash of the profile document in use.</param>
    bool IsSettled(Region region, string gameBuild, string profileSha256);

    /// <summary>
    /// Remembers when the shared profile document written from a code began recording (audit 2026-10-03, OE-2/OE-4).
    /// Every code of a build writes the same profile id, so after a restart this is what tells the runs this document
    /// recorded from those of the code before it. One record per region and build, like the profile path it describes.
    /// True when written.
    /// </summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    /// <param name="profileSha256">Canonical hash of the written profile document.</param>
    /// <param name="codeSha256">The code it was written from.</param>
    /// <param name="recordsFromUtc">Earliest creation time a run recorded under it can have.</param>
    bool RecordBound(Region region, string gameBuild, string profileSha256, string codeSha256, DateTimeOffset recordsFromUtc);

    /// <summary>What <see cref="RecordBound"/> kept for exactly this profile document, or null when nothing was.</summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    /// <param name="profileSha256">Canonical hash of the profile document in use.</param>
    DateTimeOffset? BoundSince(Region region, string gameBuild, string profileSha256);

    /// <summary>
    /// The code <see cref="RecordBound"/> kept for exactly this profile document, or null when nothing was. What the code
    /// behind a profile in use is, as it was bound: preferred to reading it back through the template, which gives another
    /// identity once a software update brings another template (review 2026-10-15).
    /// </summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    /// <param name="profileSha256">Canonical hash of the profile document in use.</param>
    string? BoundCode(Region region, string gameBuild, string profileSha256);

    /// <summary>
    /// The text of the stored code with exactly this identity, as it was downloaded (plan §20.5): what a player whose
    /// machine proved another player's calibration hands back to the repository. Null when no file holds that code - a
    /// code pasted and never downloaded included - when the file no longer decodes to it, or when an index this machine
    /// read revoked it. Reads the files only; nothing is sent to answer it.
    /// </summary>
    /// <param name="region">Region of the running client.</param>
    /// <param name="gameBuild">Build of the running client.</param>
    /// <param name="codeSha256">The code.</param>
    string? CodeText(Region region, string gameBuild, string codeSha256);
}

/// <summary>What the index last read says about a code.</summary>
public enum SharedPublication
{
    /// <summary>No index this machine has read lists it - or none was ever read.</summary>
    Unknown,

    /// <summary>An index listed it, whether or not its file could be obtained.</summary>
    Published,

    /// <summary>An index this machine read revoked it; a revocation is never taken back.</summary>
    Revoked,
}

/// <summary>What recording a fetch did.</summary>
/// <param name="Recorded">True when the attempt reached the state file.</param>
/// <param name="CodesWritten">Code files written; a code already stored intact is not rewritten.</param>
/// <param name="Refused">
/// Candidates not written, as <c>&lt;first 12 hex digits&gt;:&lt;reason&gt;</c> (HASH_MISMATCH, UNDECODABLE:..., PAYLOAD_MISMATCH:...,
/// NAME_TAKEN, UNREADABLE, UNWRITABLE).
/// </param>
public sealed record SharedStoreWriteResult(bool Recorded, int CodesWritten, IReadOnlyList<string> Refused)
{
    /// <summary>
    /// Name of the backup of an unreadable state, or null if none was made. The replacement can still fail
    /// after the backup succeeds; only <see cref="Recorded"/> confirms a completed rebuild.
    /// </summary>
    public string? PreservedUnreadableState { get; init; }
}

/// <summary>A stored code offered for verification against local traffic.</summary>
/// <param name="CodeSha256">Identity of the code.</param>
/// <param name="Code">Code text.</param>
/// <param name="Payload">What it says.</param>
/// <param name="Submitters">Submitters according to the index it was fetched from; 0 when unknown.</param>
/// <param name="FirstPublishedAtUtc">First publication according to that index, when known.</param>
/// <param name="Conflicting">
/// That index marked it as one of several differing codes for the same thing: offered after an equally attested code
/// without the mark. Whether it may bind on the login burst is the local consensus's call (<see cref="SharedCandidateConsensus"/>).
/// </param>
/// <param name="ShapePrior">That index's shape prior (plan §20.3); null when it gave none or nothing was recorded.</param>
/// <param name="Quarantined">Last downloaded restriction on the login shortcut; full observation remains available.</param>
/// <param name="QuarantineEpoch">Last downloaded quarantine generation, including after recovery.</param>
public sealed record SharedStoredCandidate(
    string CodeSha256, string Code, ShareCodePayload Payload, int Submitters, DateTimeOffset? FirstPublishedAtUtc, bool Conflicting = false,
    bool? ShapePrior = null, bool Quarantined = false, int QuarantineEpoch = 0);

/// <summary>The last fetch attempt for one region, build and template.</summary>
/// <param name="TemplateSha256">Template in force.</param>
/// <param name="LastAttemptAtUtc">When the last attempt that sent anything finished; what the six-hour throttle reads.</param>
/// <param name="LastSuccessAtUtc">When a fetch last got a complete answer (OK or NONE_FOR_BUILD).</param>
/// <param name="Status">How the last attempt ended.</param>
/// <param name="IndexAttempts">Its index requests, per source.</param>
/// <param name="Discards">Its codes not obtained, with per-source attempts.</param>
public sealed record SharedFetchRecord(
    string TemplateSha256,
    DateTimeOffset LastAttemptAtUtc,
    DateTimeOffset? LastSuccessAtUtc,
    SharedFetchStatus Status,
    IReadOnlyList<SharedSourceAttempt> IndexAttempts,
    IReadOnlyList<SharedCodeDiscard> Discards);

/// <summary>What counting a contradiction came to.</summary>
/// <param name="Sessions">Distinct contradicting sessions now on record.</param>
/// <param name="Rejected">True when that reaches <see cref="SharedCalibrationStore.RejectionThreshold"/>.</param>
/// <param name="Persisted">True when the record is on disk.</param>
public sealed record SharedContradictionResult(int Sessions, bool Rejected, bool Persisted);

/// <summary>The default store: remembers nothing and never touches the disk.</summary>
internal sealed class InertSharedCalibrationStore : ISharedCalibrationStore
{
    internal static readonly InertSharedCalibrationStore Instance = new();

    private InertSharedCalibrationStore()
    {
    }

    /// <inheritdoc />
    public SharedStoreWriteResult RecordFetch(
        Region region, string gameBuild, string templateSha256, SharedCalibrationFetchResult result, DateTimeOffset nowUtc) =>
        new(false, 0, Array.Empty<string>());

    /// <inheritdoc />
    public IReadOnlyList<SharedStoredCandidate> LoadCandidates(Region region, string gameBuild, string templateSha256) =>
        Array.Empty<SharedStoredCandidate>();

    /// <inheritdoc />
    public SharedFetchRecord? LastFetch(Region region, string gameBuild, string templateSha256) => null;

    /// <inheritdoc />
    public SharedContradictionResult RecordContradiction(
        Region region, string gameBuild, string templateSha256, string codeSha256, string sessionId, DateTimeOffset nowUtc) =>
        new(0, false, false);

    /// <inheritdoc />
    public bool? IsRejected(Region region, string gameBuild, string templateSha256, string codeSha256) => false;

    /// <inheritdoc />
    public bool RecordUserRejection(Region region, string gameBuild, DateTimeOffset nowUtc) => false;

    /// <inheritdoc />
    public bool? IsUserRejected(Region region, string gameBuild) => false;

    /// <inheritdoc />
    /// <remarks>True: this store never holds a rejection, so there is never one left on record to refuse with.</remarks>
    public bool ClearRejections(Region region, string gameBuild) => true;

    /// <inheritdoc />
    public SharedPublication Publication(Region region, string gameBuild, string codeSha256) => SharedPublication.Unknown;

    /// <inheritdoc />
    public IReadOnlyList<string> RevokedCodes(Region region, string gameBuild) => Array.Empty<string>();

    /// <inheritdoc />
    public bool RecordSettled(Region region, string gameBuild, string profileSha256, DateTimeOffset nowUtc) => false;

    /// <inheritdoc />
    public bool IsSettled(Region region, string gameBuild, string profileSha256) => false;

    /// <inheritdoc />
    public bool RecordBound(Region region, string gameBuild, string profileSha256, string codeSha256, DateTimeOffset recordsFromUtc) =>
        false;

    /// <inheritdoc />
    public DateTimeOffset? BoundSince(Region region, string gameBuild, string profileSha256) => null;

    /// <inheritdoc />
    public string? CodeText(Region region, string gameBuild, string codeSha256) => null;

    /// <inheritdoc />
    public string? BoundCode(Region region, string gameBuild, string profileSha256) => null;
}
