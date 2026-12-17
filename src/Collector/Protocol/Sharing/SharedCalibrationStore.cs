using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Storage;

namespace MentorRecorder.Collector.Protocol.Sharing;

/// <summary>
/// Keeps downloaded share codes and the bookkeeping around them on disk:
/// <c>&lt;root&gt;/&lt;cn|global&gt;/&lt;build&gt;/</c> holds one <c>&lt;first 12 hex digits&gt;.mrc</c> per code and a
/// <c>state.json</c> (docs/privacy-boundary.md §9).
///
/// Monotonic about codes. A code file is written only when the code decodes, hashes to the identity it
/// was downloaded under and describes this region and build. Nothing a fetch reports - a failure, an
/// empty index, an index that no longer lists a code - deletes or overwrites a valid code file; a
/// revoked or rejected code is hidden from <see cref="LoadCandidates"/>, never deleted. The one file that
/// is overwritten is one holding a revoked code, by a new code the index publishes under the same name.
///
/// Careful about state. <c>state.json</c> is bookkeeping, but it holds what must not be lost: revocations,
/// rejections and the player's refusal. A file that cannot be opened (locked, denied) or cannot be understood
/// (corrupt, not UTF-8, too large, another schema - a newer version's after a downgrade) reads as unknown rather
/// than empty and is left alone (audit 2026-10-20, E-2; review 2026-12-14, item 4): no stored code is offered,
/// every code reads as rejected and the refusal as unknown, and nothing is written over it - until a fetch has read an
/// index, the one answer that says again what is revoked. Then a file that could be opened but not understood is
/// copied aside (<c>state.json.unreadable-&lt;UTC&gt;</c>) and the state rebuilt from what the file still says this
/// machine decided (revocations, contradictions, the player's refusal, the settled profile, the binding) and that
/// index, its revocations first; one that cannot be opened, or that another build sharing the directory wrote, is
/// still left alone. An empty or blank file says nothing and reads as missing.
/// A confirmed local reset instead retains the original during replacement and blocks cached codes pending an index.
/// Every write stages a temporary file for atomic replacement, and nothing here throws for
/// anything found on disk. Every file operation goes through <see cref="DataRootFile"/>: elevated, a build directory,
/// state file or code that is a link is refused, never followed, and reads as a state that cannot be opened
/// (docs/privacy-boundary.md §4.4).
///
/// Revocations only accumulate (audit 2026-10-20, E-1): the publisher never takes one back, so an index that
/// no longer revokes a code - a mirror serving an older index - leaves it revoked.
///
/// Throttling is keyed by region, build and template hash: a software update that brings a new
/// template may fetch at once instead of waiting out the previous template's six hours.
/// </summary>
public sealed class SharedCalibrationStore : ISharedCalibrationStore
{
    /// <summary>Directory under the managed data root.</summary>
    public const string DirectoryName = "shared-calibrations";

    /// <summary>Bookkeeping file in each region/build directory.</summary>
    public const string StateFileName = "state.json";

    /// <summary>Distinct healthy sessions that must contradict a code before it stops being tried (plan §4.1 step 6).</summary>
    public const int RejectionThreshold = 2;

    /// <summary>At most one automatic fetch per region, build and template in this interval (plan §2.1).</summary>
    public static readonly TimeSpan AutoFetchInterval = TimeSpan.FromHours(6);

    private static readonly object Gate = new();
    private static readonly Regex CodeFileName = new(@"^[0-9a-f]{12}\.mrc\z", RegexOptions.CultureInvariant);
    private static readonly UTF8Encoding StrictUtf8 = new(encoderShouldEmitUTF8Identifier: false, throwOnInvalidBytes: true);

    /// <summary>A store rooted at a directory; nothing is created until something is written.</summary>
    /// <param name="root">Directory holding the region directories; production uses <see cref="RootPath"/>.</param>
    public SharedCalibrationStore(string root)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(root);
        Root = Path.GetFullPath(root);
    }

    /// <summary>The directory this store keeps its files under.</summary>
    public string Root { get; }

    /// <summary>Production root: <c>shared-calibrations</c> under the managed data root.</summary>
    public static string RootPath => Path.Combine(DatabasePaths.RootDirectory, DirectoryName);

    /// <summary>A store that remembers nothing and never touches the disk; the default seam.</summary>
    public static ISharedCalibrationStore Inert => InertSharedCalibrationStore.Instance;

    /// <summary>
    /// Directory of a region and build: the build lowercased, characters other than letters, digits,
    /// <c>.</c> and <c>-</c> replaced by <c>-</c>, and trailing dots replaced too (Windows drops them).
    /// Codes carry their own build, so two builds sharing a directory name cannot be confused; nor can their
    /// <c>state.json</c>, which names its region and build and is read by no other (review 2026-12-16).
    /// </summary>
    /// <param name="root">Store root.</param>
    /// <param name="region">CN or GLOBAL.</param>
    /// <param name="gameBuild">Client build (<see cref="SharedCalibrationIndex.IsBuild"/>).</param>
    public static string DirectoryFor(string root, Region region, string gameBuild)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(root);
        var regionDirectory = SharedCalibrationIndex.RegionDirectory(region);
        if (!SharedCalibrationIndex.IsBuild(gameBuild))
        {
            throw new ArgumentException("not a client build", nameof(gameBuild));
        }

        var name = new StringBuilder(gameBuild.Length);
        foreach (var c in gameBuild.ToLowerInvariant())
        {
            name.Append(char.IsAsciiLetterOrDigit(c) || c is '.' or '-' ? c : '-');
        }

        for (var i = name.Length - 1; i >= 0 && name[i] == '.'; i--)
        {
            name[i] = '-';
        }

        return Path.Combine(root, regionDirectory, name.ToString());
    }

    /// <summary>
    /// Whether an automatic fetch is due: always for a manual check, when there was no attempt, when
    /// the last one is <see cref="AutoFetchInterval"/> or more ago, or when its stamp lies in the future
    /// (the clock moved back, which must not silence fetching for as long as it moved).
    /// </summary>
    /// <param name="lastAttemptUtc">From <see cref="LastFetch"/>, or null.</param>
    /// <param name="nowUtc">Now.</param>
    /// <param name="manual">True for 立即检查.</param>
    public static bool ShouldAutoFetch(DateTimeOffset? lastAttemptUtc, DateTimeOffset nowUtc, bool manual) =>
        manual || lastAttemptUtc is not { } last || last > nowUtc || nowUtc - last >= AutoFetchInterval;

    /// <inheritdoc />
    public SharedStoreWriteResult RecordFetch(
        Region region, string gameBuild, string templateSha256, SharedCalibrationFetchResult result, DateTimeOffset nowUtc)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        RequireSha256(templateSha256, nameof(templateSha256));
        ArgumentNullException.ThrowIfNull(result);
        if (result.IndexAttempts.Count == 0)
        {
            return new SharedStoreWriteResult(false, 0, Array.Empty<string>());
        }

        lock (Gate)
        {
            var written = 0;
            var refused = new List<string>();
            var hints = new List<SharedCodeHints>();
            // What the index these codes came from revokes: a stored file holding one of those may make way for them.
            var revoked = result.RevokedCodeSha256s.ToHashSet(StringComparer.Ordinal);
            foreach (var candidate in result.Candidates)
            {
                var write = WriteCode(directory, region, gameBuild, candidate, revoked);
                written += write.Written ? 1 : 0;
                if (write.Refusal is { } refusal)
                {
                    refused.Add(refusal);
                    continue;
                }

                hints.Add(new SharedCodeHints(
                    candidate.CodeSha256, candidate.Submitters, candidate.FirstPublishedAtUtc, candidate.Commit, candidate.Conflicting,
                    candidate.ShapePrior, candidate.Quarantined, candidate.QuarantineEpoch));
            }

            var recorded = Mutate(directory, region, gameBuild, state =>
            {
                if (result.IndexWasRead)
                {
                    var indexedHints = result.IndexEntries
                        .Where(entry => entry.Region == region && entry.GameBuild == gameBuild && !entry.Revoked)
                        .DistinctBy(entry => entry.CodeSha256, StringComparer.Ordinal)
                        .ToDictionary(entry => entry.CodeSha256, entry => new SharedCodeHints(
                            entry.CodeSha256, entry.Submitters, entry.FirstPublishedAtUtc, entry.Commit, entry.Conflicting,
                            entry.ShapePrior, entry.Quarantined, entry.QuarantineEpoch), StringComparer.Ordinal);
                    // Refresh existing bookkeeping first, so the bounded hint list keeps cached codes
                    // even when the index lists more codes than can be downloaded or retained.
                    hints.AddRange(state.Codes.Select(previous => indexedHints.GetValueOrDefault(previous.CodeSha256, previous)));
                    hints.AddRange(indexedHints.Values);
                }

                var complete = result.Status is SharedFetchStatus.Ok or SharedFetchStatus.NoneForBuild;
                var record = new SharedFetchRecord(
                    templateSha256,
                    nowUtc,
                    complete ? nowUtc : state.FetchFor(templateSha256)?.LastSuccessAtUtc,
                    result.Status,
                    result.IndexAttempts.ToArray(),
                    result.Discards.ToArray());
                var updated = state.WithFetch(record).WithHints(hints);
                return result.IndexWasRead
                    ? updated.WithMoreRevoked(result.RevokedCodeSha256s) with { AwaitingIndex = false }
                    : updated;
            }, out var preserved, result.IndexWasRead ? nowUtc : null);
            return new SharedStoreWriteResult(recorded, written, refused) { PreservedUnreadableState = preserved };
        }
    }

    /// <inheritdoc />
    public IReadOnlyList<SharedStoredCandidate> LoadCandidates(Region region, string gameBuild, string templateSha256) =>
        StoredCandidates(region, gameBuild, templateSha256).Take(SharedCalibrationIndex.MaxCandidates).ToArray();

    /// <inheritdoc />
    public SharedStoredCandidate? LoadCandidate(Region region, string gameBuild, string templateSha256, string codeSha256)
    {
        RequireSha256(codeSha256, nameof(codeSha256));
        return StoredCandidates(region, gameBuild, templateSha256)
            .FirstOrDefault(item => string.Equals(item.CodeSha256, codeSha256, StringComparison.Ordinal));
    }

    /// <inheritdoc />
    SharedCodeHints? ISharedCalibrationStore.CodeHints(Region region, string gameBuild, string? templateSha256, string codeSha256)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        if (templateSha256 is not null) RequireSha256(templateSha256, nameof(templateSha256));
        RequireSha256(codeSha256, nameof(codeSha256));
        lock (Gate)
        {
            var (state, readable) = ReadState(directory, region, gameBuild);
            return readable && !state.AwaitingIndex ? state.HintsFor(codeSha256) : null;
        }
    }

    /// <summary>Every stored code <see cref="LoadCandidates"/> may offer, best first.</summary>
    private IReadOnlyList<SharedStoredCandidate> StoredCandidates(Region region, string gameBuild, string templateSha256)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        RequireSha256(templateSha256, nameof(templateSha256));
        lock (Gate)
        {
            var (state, readable) = ReadState(directory, region, gameBuild);
            if (!readable || state.AwaitingIndex)
            {
                // What it would say about revocations and rejections is unknown, so nothing stored can be offered (E-2).
                return Array.Empty<SharedStoredCandidate>();
            }

            var revoked = state.Revoked.ToHashSet(StringComparer.Ordinal);
            var found = new List<SharedStoredCandidate>();
            foreach (var path in CodeFiles(directory))
            {
                if (ReadCode(path, out var code) != FileState.Valid ||
                    !string.Equals(Path.GetFileName(path), code!.Sha[..12] + SharedCalibrationIndex.CodeExtension, StringComparison.Ordinal) ||
                    code.Payload.Region != region ||
                    !string.Equals(code.Payload.GameBuild, gameBuild, StringComparison.Ordinal) ||
                    !string.Equals(code.Payload.TemplateSha256, templateSha256, StringComparison.Ordinal) ||
                    revoked.Contains(code.Sha) ||
                    IsRejected(state, templateSha256, code.Sha))
                {
                    continue;
                }

                var hints = state.HintsFor(code.Sha);
                found.Add(new SharedStoredCandidate(
                    code.Sha, code.Text, code.Payload, hints?.Submitters ?? 0, hints?.FirstPublishedAtUtc, hints?.Conflicting == true,
                    hints?.ShapePrior, hints?.Quarantined == true, hints?.QuarantineEpoch ?? 0));
            }

            // The order the index is downloaded in (SharedCalibrationIndex.Select): the conflict mark and the shape prior
            // only break a tie in submitters.
            return found
                .OrderByDescending(candidate => candidate.Submitters)
                .ThenBy(candidate => candidate.Conflicting)
                .ThenBy(candidate => candidate.ShapePrior != true)
                .ThenBy(candidate => candidate.FirstPublishedAtUtc ?? DateTimeOffset.MaxValue)
                .ThenBy(candidate => candidate.CodeSha256, StringComparer.Ordinal)
                .ToArray();
        }
    }

    /// <inheritdoc />
    public SharedFetchRecord? LastFetch(Region region, string gameBuild, string templateSha256)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        RequireSha256(templateSha256, nameof(templateSha256));
        lock (Gate)
        {
            return ReadState(directory, region, gameBuild).State.FetchFor(templateSha256);
        }
    }

    /// <inheritdoc />
    public SharedContradictionResult RecordContradiction(
        Region region, string gameBuild, string templateSha256, string codeSha256, string sessionId, DateTimeOffset nowUtc)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        RequireSha256(templateSha256, nameof(templateSha256));
        RequireSha256(codeSha256, nameof(codeSha256));
        ArgumentException.ThrowIfNullOrWhiteSpace(sessionId);
        if (!SharedCalibrationState.IsSessionId(sessionId))
        {
            throw new ArgumentException("session id is too long", nameof(sessionId));
        }

        lock (Gate)
        {
            var count = 0;
            var persisted = Mutate(directory, region, gameBuild, state =>
            {
                var existing = state.RejectionFor(templateSha256, codeSha256);
                if (existing is not null && existing.Sessions.Contains(sessionId, StringComparer.Ordinal))
                {
                    count = existing.Sessions.Count;
                    return null;
                }

                var sessions = (existing?.Sessions ?? Array.Empty<string>())
                    .Append(sessionId)
                    .Take(SharedCalibrationState.MaxSessions)
                    .ToArray();
                count = sessions.Length;
                return state.WithRejection(
                    new SharedRejection(templateSha256, codeSha256, sessions, existing?.FirstAtUtc ?? nowUtc, nowUtc));
            });
            return new SharedContradictionResult(count, count >= RejectionThreshold, persisted);
        }
    }

    /// <inheritdoc />
    public bool? IsRejected(Region region, string gameBuild, string templateSha256, string codeSha256)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        RequireSha256(templateSha256, nameof(templateSha256));
        RequireSha256(codeSha256, nameof(codeSha256));
        lock (Gate)
        {
            // Unknown, not rejected (RV2-1): the caller decides what an unknown means. Offering or admitting a code treats it
            // as rejected (E-2); withdrawing the profile in use over a passing lock would be far worse than waiting.
            var (state, readable) = ReadState(directory, region, gameBuild);
            return readable && !state.AwaitingIndex ? IsRejected(state, templateSha256, codeSha256) : null;
        }
    }

    /// <inheritdoc />
    public string? RecoveryFingerprint(Region region, string gameBuild)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        lock (Gate)
        {
            return Inspect(directory, region, gameBuild).Reading == StateReading.Unintelligible ? Fingerprint(StatePath(directory)) : null;
        }
    }

    // Never hash an unbounded file on the capture path. For an oversized file use its size
    // and change stamp. File.Replace retains the whole original without copying its contents.
    private static string? Fingerprint(string path)
    {
        try
        {
            var file = new FileInfo(path);
            if ((file.Attributes & FileAttributes.ReparsePoint) != 0) return null;
            using var source = DataRootFile.Open(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            // The change stamp of the file opened, not of whatever the path names by then.
            var stamp = File.GetLastWriteTimeUtc(source.SafeFileHandle).Ticks + ":" + source.Length;
            if (source.Length > SharedCalibrationState.MaxBytes) return stamp;
            return stamp + ":" + Convert.ToHexString(SHA256.HashData(source));
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or NotSupportedException)
        {
            return null;
        }
    }

    /// <inheritdoc />
    public string? RecoverState(Region region, string gameBuild, string fingerprint, DateTimeOffset nowUtc)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        lock (Gate)
        {
            if (RecoveryFingerprint(region, gameBuild) is not { } current || current != fingerprint)
                return null;
            var preserved = BackupName(nowUtc);
            var backupPath = Path.Combine(directory, preserved);
            if (Path.Exists(backupPath)) return null;

            // Forgetting an unreadable refusal is never consent. A later explicit re-observation
            // can clear the refusal, but old codes stay blocked until the index is available.
            var state = SharedCalibrationState.Empty.WithUserRejection(nowUtc) with { AwaitingIndex = true };
            return WriteAtomically(StatePath(directory), state.Serialize(region, gameBuild), backupPath) ? preserved : null;
        }
    }

    /// <inheritdoc />
    public bool RecordUserRejection(Region region, string gameBuild, DateTimeOffset nowUtc)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        return Mutate(directory, region, gameBuild, state =>
            state.UserRejectedAtUtc is not null ? null : state.WithUserRejection(nowUtc));
    }

    /// <inheritdoc />
    public bool? IsUserRejected(Region region, string gameBuild)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        lock (Gate)
        {
            var (state, readable) = ReadState(directory, region, gameBuild);
            return readable ? state.UserRejectedAtUtc is not null : null;
        }
    }

    /// <inheritdoc />
    public bool ClearRejections(Region region, string gameBuild)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        return Mutate(directory, region, gameBuild, state =>
            state.Rejections.Count == 0 && state.UserRejectedAtUtc is null ? null : state.WithoutRejections());
    }

    /// <inheritdoc />
    public bool RecordSettled(Region region, string gameBuild, string profileSha256, DateTimeOffset nowUtc)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        RequireSha256(profileSha256, nameof(profileSha256));
        return Mutate(directory, region, gameBuild, state =>
            string.Equals(state.SettledProfileSha256, profileSha256, StringComparison.Ordinal) ? null : state.WithSettled(profileSha256));
    }

    /// <inheritdoc />
    public bool IsSettled(Region region, string gameBuild, string profileSha256)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        RequireSha256(profileSha256, nameof(profileSha256));
        lock (Gate)
        {
            // False while the state is not known: the profile is treated as not yet settled - still watched, and not
            // vouching for the shape of the next build's codes - which is the conservative reading of either answer.
            return string.Equals(ReadState(directory, region, gameBuild).State.SettledProfileSha256, profileSha256, StringComparison.Ordinal);
        }
    }

    /// <inheritdoc />
    public bool RecordBound(Region region, string gameBuild, string profileSha256, string codeSha256, DateTimeOffset recordsFromUtc)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        RequireSha256(profileSha256, nameof(profileSha256));
        RequireSha256(codeSha256, nameof(codeSha256));
        var binding = new SharedBinding(profileSha256, codeSha256, recordsFromUtc);
        return Mutate(directory, region, gameBuild, state => state.WithBinding(binding));
    }

    /// <inheritdoc />
    public DateTimeOffset? BoundSince(Region region, string gameBuild, string profileSha256) =>
        FindBinding(region, gameBuild, profileSha256)?.RecordsFromUtc;

    /// <inheritdoc />
    public string? BoundCode(Region region, string gameBuild, string profileSha256) =>
        FindBinding(region, gameBuild, profileSha256)?.CodeSha256;

    /// <summary>在存储锁内读取指定档案的绑定快照；没有匹配绑定时返回 null，不缓存磁盘状态。</summary>
    private SharedBinding? FindBinding(Region region, string gameBuild, string profileSha256)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        RequireSha256(profileSha256, nameof(profileSha256));
        lock (Gate)
        {
            // Null while the state is not known, the answer of a store that kept nothing: the bind time then falls back
            // to the session's own, and the code in use to the one the profile itself reads as.
            return ReadState(directory, region, gameBuild).State.Binding is { } binding &&
                   string.Equals(binding.ProfileSha256, profileSha256, StringComparison.Ordinal)
                ? binding
                : null;
        }
    }

    /// <inheritdoc />
    public SharedPublication Publication(Region region, string gameBuild, string codeSha256)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        RequireSha256(codeSha256, nameof(codeSha256));
        lock (Gate)
        {
            // An unreadable file answers Unknown, never Revoked: that would withdraw the profile in use over a passing lock.
            // Nor Published: a state not known has no hints and no discards to say so.
            var (state, _) = ReadState(directory, region, gameBuild);
            if (state.Revoked.Contains(codeSha256, StringComparer.Ordinal))
            {
                return SharedPublication.Revoked;
            }

            // Hints are kept for every code whose file was written; a listed code whose download failed is on
            // the fetch record as a discard. Either way an index named it.
            var listed = state.HintsFor(codeSha256) is not null ||
                         state.Fetches.Any(fetch => fetch.Discards.Any(discard =>
                             string.Equals(discard.CodeSha256, codeSha256, StringComparison.Ordinal)));
            return listed ? SharedPublication.Published : SharedPublication.Unknown;
        }
    }

    /// <inheritdoc />
    public IReadOnlyList<string> RevokedCodes(Region region, string gameBuild)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        lock (Gate)
        {
            // Empty while the state is not known. Safe: every path that admits a code also asks LoadCandidates,
            // IsRejected or IsUserRejected, which offer nothing, answer unknown, and refuse while it is unknown.
            return ReadState(directory, region, gameBuild).State.Revoked;
        }
    }

    /// <inheritdoc />
    public string? CodeText(Region region, string gameBuild, string codeSha256)
    {
        var directory = DirectoryFor(Root, region, gameBuild);
        RequireSha256(codeSha256, nameof(codeSha256));
        lock (Gate)
        {
            // Not handed out while the state is not known: whether the code was revoked cannot be read
            // (review 2026-12-14, second round, item 3).
            var (state, known) = ReadState(directory, region, gameBuild);
            if (!known || state.AwaitingIndex || state.Revoked.Contains(codeSha256, StringComparer.Ordinal))
            {
                return null;
            }

            // The file is named by the first twelve digits only, so what it holds must be this very code - and still for this
            // region and build, as every code file is written.
            var path = Path.Combine(directory, codeSha256[..12] + SharedCalibrationIndex.CodeExtension);
            return ReadCode(path, out var code) == FileState.Valid &&
                   string.Equals(code!.Sha, codeSha256, StringComparison.Ordinal) &&
                   code.Payload.Region == region &&
                   string.Equals(code.Payload.GameBuild, gameBuild, StringComparison.Ordinal)
                ? code.Text
                : null;
        }
    }

    // ------------------------------------------------------------------------ codes

    private enum FileState
    {
        Missing,
        Valid,
        Invalid,
        Unreadable,
    }

    private sealed record StoredCode(string Sha, string Text, ShareCodePayload Payload);

    private sealed record CodeWrite(bool Written, string? Refusal);

    private static CodeWrite WriteCode(
        string directory, Region region, string gameBuild, SharedCalibrationCandidate candidate, IReadOnlySet<string> revoked)
    {
        if (!SharedCalibrationIndex.IsSha256(candidate.CodeSha256))
        {
            return new CodeWrite(false, "invalid:INVALID_SHA");
        }

        var label = candidate.CodeSha256[..12];
        var decoded = ShareCode.Decode(candidate.Code);
        if (decoded.Payload is not { } payload)
        {
            return new CodeWrite(false, label + ":UNDECODABLE:" + decoded.Rejection?.Code);
        }

        if (!string.Equals(decoded.CodeSha256, candidate.CodeSha256, StringComparison.Ordinal))
        {
            return new CodeWrite(false, label + ":HASH_MISMATCH");
        }

        if (payload.Region != region)
        {
            return new CodeWrite(false, label + ":PAYLOAD_MISMATCH:region");
        }

        if (!string.Equals(payload.GameBuild, gameBuild, StringComparison.Ordinal))
        {
            return new CodeWrite(false, label + ":PAYLOAD_MISMATCH:game_build");
        }

        var path = Path.Combine(directory, label + SharedCalibrationIndex.CodeExtension);
        return ReadCode(path, out var existing) switch
        {
            FileState.Valid when string.Equals(existing!.Sha, candidate.CodeSha256, StringComparison.Ordinal) => new CodeWrite(false, null),
            // The publisher hands a file name held only by a revoked code to the next code that hashes to it
            // (audit 2026-10-03, TL3-X1). The revoked code stays revoked by its hash; its file has nothing left to offer.
            FileState.Valid when !revoked.Contains(existing!.Sha) => new CodeWrite(false, label + ":NAME_TAKEN"),
            FileState.Unreadable => new CodeWrite(false, label + ":UNREADABLE"),
            // Missing, a file that is not a code, or a revoked one: writing a verified code over it only improves it.
            _ => WriteAtomically(path, candidate.Code.Trim())
                ? new CodeWrite(true, null)
                : new CodeWrite(false, label + ":UNWRITABLE"),
        };
    }

    private static FileState ReadCode(string path, out StoredCode? code)
    {
        code = null;
        try
        {
            var file = new FileInfo(path);
            if (!file.Exists)
            {
                return FileState.Missing;
            }

            if (file.Length > SharedCalibrationClient.MaxCodeBytes)
            {
                return FileState.Invalid;
            }

            var bytes = DataRootFile.ReadAllBytes(path);
            if (bytes.Length > SharedCalibrationClient.MaxCodeBytes)
            {
                return FileState.Invalid;
            }

            var text = StrictUtf8.GetString(SharedCalibrationIndex.WithoutBom(bytes));
            var decoded = ShareCode.Decode(text);
            if (decoded.Payload is not { } payload || decoded.CodeSha256 is not { } sha)
            {
                return FileState.Invalid;
            }

            code = new StoredCode(sha, text.Trim(), payload);
            return FileState.Valid;
        }
        catch (DecoderFallbackException)
        {
            return FileState.Invalid;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            return FileState.Unreadable;
        }
    }

    private static IReadOnlyList<string> CodeFiles(string directory)
    {
        try
        {
            return Directory.Exists(directory)
                ? DataRootFile.GetFiles(directory, "*" + SharedCalibrationIndex.CodeExtension)
                    .Select(file => Path.Combine(directory, file.Name))
                    .Where(path => CodeFileName.IsMatch(Path.GetFileName(path)))
                    .Order(StringComparer.Ordinal)
                    .ToArray()
                : Array.Empty<string>();
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            return Array.Empty<string>();
        }
    }

    // ------------------------------------------------------------------------ state

    private static string StatePath(string directory) => Path.Combine(directory, StateFileName);

    private static bool IsRejected(SharedCalibrationState state, string templateSha256, string codeSha256) =>
        state.RejectionFor(templateSha256, codeSha256) is { } rejection && rejection.Sessions.Count >= RejectionThreshold;

    /// <summary>
    /// The one read-modify-write of a build's state: reads it, lets <paramref name="transform"/> decide the next state,
    /// and writes that atomically. A state that is not known (<see cref="ReadState"/>) is neither transformed nor
    /// overwritten - except one that could be opened but not understood, when <paramref name="rebuildAt"/> says a fetch
    /// has just read an index: that file is kept beside it as evidence (<see cref="UnreadableSuffix"/>) and the state is
    /// rebuilt from what this machine decided that the file still says record by record - revocations, contradiction
    /// records, the player's refusal, the settled profile and the binding (<see cref="SharedCalibrationState.Salvage"/>;
    /// review 2026-12-16) - and then the index's revocations (review 2026-12-14, second round, item 4). True when the
    /// next state is on disk, or <paramref name="transform"/> found nothing to change.
    /// </summary>
    /// <param name="directory">The build's directory.</param>
    /// <param name="region">Region the state file is written for.</param>
    /// <param name="gameBuild">Build the state file is written for.</param>
    /// <param name="transform">The next state, or null when the current one already says it.</param>
    /// <param name="preserved">Name of the evidence file an unreadable state was kept in, when it was.</param>
    /// <param name="rebuildAt">When an index was read, to rebuild an unreadable state at; null never rebuilds.</param>
    private static bool Mutate(
        string directory, Region region, string gameBuild, Func<SharedCalibrationState, SharedCalibrationState?> transform,
        out string? preserved, DateTimeOffset? rebuildAt = null)
    {
        preserved = null;
        lock (Gate)
        {
            var (state, reading) = Inspect(directory, region, gameBuild);
            if (reading == StateReading.Unintelligible && rebuildAt is { } at)
            {
                preserved = Preserve(directory, at);
                if (preserved is null)
                {
                    return false;
                }

                (state, reading) = (Salvaged(directory, at), StateReading.Known);
            }

            if (reading != StateReading.Known)
            {
                return false;
            }

            return transform(state) is not { } next || WriteAtomically(StatePath(directory), next.Serialize(region, gameBuild));
        }
    }

    private static bool Mutate(
        string directory, Region region, string gameBuild, Func<SharedCalibrationState, SharedCalibrationState?> transform) =>
        Mutate(directory, region, gameBuild, transform, out _);

    /// <summary>Suffix of the copy an unreadable state file is kept in when an index read rebuilds the state.</summary>
    public const string UnreadableSuffix = ".unreadable-";

    private static string BackupName(DateTimeOffset at) => StateFileName + UnreadableSuffix +
        at.UtcDateTime.ToString("yyyyMMdd'T'HHmmssfff'Z'", System.Globalization.CultureInfo.InvariantCulture);

    /// <summary>Copies the unreadable state file aside, stamped with <paramref name="at"/>; its name, or null when it could not be.</summary>
    private static string? Preserve(string directory, DateTimeOffset at)
    {
        var name = BackupName(at);
        try
        {
            DataRootFile.Copy(StatePath(directory), Path.Combine(directory, name), overwrite: false);
            return name;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or NotSupportedException)
        {
            return null;
        }
    }

    private enum StateReading
    {
        /// <summary>Read and understood, or not there at all (empty).</summary>
        Known,

        /// <summary>
        /// There, but it could not be opened: locked or denied, possibly for a moment only - or it is another build's that
        /// shares the directory, and is never this build's to replace.
        /// </summary>
        Unopenable,

        /// <summary>Opened, but not a state this version understands.</summary>
        Unintelligible,
    }

    /// <summary>
    /// The state, and whether it is known: false when the file exists but could not be opened (locked, denied), and
    /// equally when it could be opened but not understood - larger than <see cref="SharedCalibrationState.MaxBytes"/>,
    /// not UTF-8, not a state of this schema (<see cref="SharedCalibrationState.TryParse"/>). Then what it says about
    /// revocations, rejections and the player's refusal is unknown, whatever the empty state returned with it says:
    /// nothing stored is offered until an index rebuild or an explicit local recovery (audit 2026-10-20, E-2;
    /// review 2026-12-14, item 4). A file that is not there, or holds nothing but white space, is known, and empty.
    /// </summary>
    private static (SharedCalibrationState State, bool Known) ReadState(string directory, Region region, string gameBuild)
    {
        var (state, reading) = Inspect(directory, region, gameBuild);
        return (state, reading == StateReading.Known);
    }

    /// <summary>
    /// <see cref="ReadState"/>, telling the two unknowns apart. A state written for another region or build is left alone
    /// like one that cannot be opened (review 2026-12-16): builds that differ only in letter case or separators share a
    /// directory (<see cref="DirectoryFor"/>), and the other build's refusal, revocations and binding are not this one's -
    /// nor may this build's writes or an index rebuild replace them.
    /// </summary>
    private static (SharedCalibrationState State, StateReading Reading) Inspect(string directory, Region region, string gameBuild)
    {
        var (text, reading) = ReadText(directory);
        if (text is null || string.IsNullOrWhiteSpace(text))
        {
            // Missing or blank says nothing at all, so it cannot hold a revocation either: as if it were not there.
            return (SharedCalibrationState.Empty, reading);
        }

        if (!SharedCalibrationState.TryParse(text, out var state))
        {
            return (SharedCalibrationState.Empty, StateReading.Unintelligible);
        }

        return state.IsFor(region, gameBuild)
            ? (state, StateReading.Known)
            : (SharedCalibrationState.Empty, StateReading.Unopenable);
    }

    /// <summary>
    /// The state file's text and how far it could be read: null text with <see cref="StateReading.Known"/> when there is
    /// no file, with <see cref="StateReading.Unintelligible"/> when it is larger than
    /// <see cref="SharedCalibrationState.MaxBytes"/> or not UTF-8, with <see cref="StateReading.Unopenable"/> when it could
    /// not be opened.
    /// </summary>
    private static (string? Text, StateReading Reading) ReadText(string directory)
    {
        var path = StatePath(directory);
        try
        {
            // FileInfo.Exists also returns false on a permission error or a directory.
            // Only a missing path means no saved refusal. Check size on the same open file we parse.
            using var source = DataRootFile.Open(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            var length = source.Length;
            if (length > SharedCalibrationState.MaxBytes)
            {
                return (null, StateReading.Unintelligible);
            }

            // StreamReader's default BOM detection also accepts UTF-16/32. Only a UTF-8 BOM is valid.
            var bytes = new byte[checked((int)length)];
            source.ReadExactly(bytes);
            return (StrictUtf8.GetString(SharedCalibrationIndex.WithoutBom(bytes)), StateReading.Known);
        }
        catch (IOException ex) when (ex is FileNotFoundException or DirectoryNotFoundException)
        {
            return (null, StateReading.Known);
        }
        catch (DecoderFallbackException)
        {
            return (null, StateReading.Unintelligible);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            return (null, StateReading.Unopenable);
        }
    }

    /// <summary>What an unintelligible state file still says this machine decided; empty when it cannot be read at all.</summary>
    private static SharedCalibrationState Salvaged(string directory, DateTimeOffset at) =>
        ReadText(directory).Text is { } text ? SharedCalibrationState.Salvage(text, at) : SharedCalibrationState.Empty;

    private static bool WriteAtomically(string path, string text, string? backupPath = null)
    {
        var temporary = path + ".tmp-" + Guid.NewGuid().ToString("N");
        try
        {
            DataRootFile.CreateDirectory(Path.GetDirectoryName(path)!);
            // Flushed before the rename: a power cut after it must not leave an empty state.json, whose revocations and
            // the player's refusal would then read as unknown, or an empty code file.
            DurableFile.WriteNew(temporary, text);
            if (backupPath is null) DataRootFile.Move(temporary, path, overwrite: true);
            else DataRootFile.Replace(temporary, path, backupPath);
            return true;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or NotSupportedException)
        {
            try
            {
                if (File.Exists(temporary))
                {
                    DataRootFile.Delete(temporary);
                }
            }
            catch (Exception cleanup) when (cleanup is IOException or UnauthorizedAccessException)
            {
                // The temp file is left behind; it never has the name of a code or of the state file.
            }

            return false;
        }
    }

    private static void RequireSha256(string? value, string name)
    {
        if (!SharedCalibrationIndex.IsSha256(value))
        {
            throw new ArgumentException("not a lowercase hex SHA-256", name);
        }
    }
}
