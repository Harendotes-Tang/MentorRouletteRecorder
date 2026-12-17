using System.Text.Json;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Storage;

namespace MentorRecorder.Collector.Protocol.Profiles;

/// <summary>Where a catalogue entry's file came from.</summary>
public enum ProfileOrigin
{
    /// <summary>Shipped with this build, under <see cref="ProfileCatalog.FindDefaultRoot"/>.</summary>
    Shipped,

    /// <summary>Written on this machine by self-calibration, under the managed data directory.</summary>
    Local,

    /// <summary>
    /// Rebuilt on this machine from another player's share code and verified against local
    /// traffic, under <see cref="ProfileCatalog.SharedDirectoryName"/> in the managed data
    /// directory.
    /// </summary>
    Shared,
}

/// <summary>One entry of the catalogue: a file that was looked at and what came of it.</summary>
/// <param name="Path">Absolute path of the profile file.</param>
/// <param name="Report">Validation report for that file.</param>
/// <param name="Status">Effective status, which is AMBIGUOUS when another file claims the same build.</param>
/// <param name="Origin">Which root the file was read from.</param>
/// <param name="Shadowed">
/// True when <see cref="ProfileCatalog.LoadMerged(string?, string?, string?, bool)"/> found a
/// higher-ranked entry for the same region and build whose own binding is usable. A shadowed
/// entry never takes part in recording, and shadowing is decided before the ambiguity check
/// runs, so it never makes the entry that shadowed it ambiguous.
/// </param>
public sealed record ProfileCatalogEntry(
    string Path,
    ProfileValidationReport Report,
    ProfileCompatibilityStatus Status,
    ProfileOrigin Origin = ProfileOrigin.Shipped,
    bool Shadowed = false)
{
    /// <summary>The loaded profile, or null when the file was refused, ambiguous or shadowed.</summary>
    public ProtocolProfile? Profile =>
        Status == ProfileCompatibilityStatus.Ambiguous || Shadowed ? null : Report.Profile;
}

/// <summary>
/// Every profile file under one root directory, with the collisions already resolved.
///
/// The collision rule is deliberately harsh: when two files claim the same region and the
/// same game build within the formal or candidate category, <b>both</b> are refused as
/// AMBIGUOUS. Candidate collisions never disable formal profiles. Picking by file name,
/// modification time or declared status would mean the recorded data depends on which file
/// happened to sort first, which is exactly the kind of silent choice this project refuses
/// to make about protocol constants.
/// </summary>
public sealed class ProfileCatalog
{
    /// <summary>Name of the directory profiles live in.</summary>
    public const string DirectoryName = "protocol-profiles";

    /// <summary>
    /// Name of the directory, under the managed data root, that profiles rebuilt from other
    /// players' share codes live in. Kept apart from the local directory so origin is told by
    /// location, which the schema leaves no room to record.
    /// </summary>
    public const string SharedDirectoryName = "protocol-profiles-shared";

    /// <summary>File name of the schema, which is not itself a profile.</summary>
    public const string SchemaFileName = "profile.schema.json";

    /// <summary>Directory of Oodle signature evidence, which is not a protocol profile tree.</summary>
    public const string OodleSignatureDirectoryName = "oodle-signatures";

    private ProfileCatalog(
        string? root, string? localRoot, string? sharedRoot, IReadOnlyList<ProfileCatalogEntry> entries,
        IReadOnlyList<ProfileCatalogEntry>? withheld = null)
    {
        Root = root;
        LocalRoot = localRoot;
        SharedRoot = sharedRoot;
        Entries = entries;
        WithheldEntries = withheld ?? Array.Empty<ProfileCatalogEntry>();
    }

    /// <summary>Shipped directory the catalogue was built from, or null when none was found.</summary>
    public string? Root { get; }

    /// <summary>
    /// Local (self-calibration) directory the catalogue was merged with, or null when
    /// <see cref="LoadMerged(string?, string?, bool)"/> was not given one, or when
    /// <see cref="Load"/> built this catalogue.
    /// </summary>
    public string? LocalRoot { get; }

    /// <summary>Shared-calibration directory the catalogue was merged with, or null when none was given.</summary>
    public string? SharedRoot { get; }

    /// <summary>Every file that was inspected, ordered by root (shipped, local, shared) and then by path.</summary>
    public IReadOnlyList<ProfileCatalogEntry> Entries { get; }

    /// <summary>Entries a higher-ranked usable entry shadowed; for diagnostics only.</summary>
    public IReadOnlyList<ProfileCatalogEntry> ShadowedEntries =>
        Entries.Where(entry => entry.Shadowed).ToArray();

    /// <summary>
    /// Shipped entries a <see cref="CalibrationRehearsal"/> keeps out of <see cref="Entries"/>: they take no part
    /// in shadowing, ambiguity or selection, and only <see cref="RecordsIn"/> still counts them. Empty unless
    /// <see cref="LoadMerged(string?, string?, string?, CalibrationRehearsal?)"/> was given a rehearsal.
    /// </summary>
    public IReadOnlyList<ProfileCatalogEntry> WithheldEntries { get; }

    /// <summary>An empty catalogue. Every lookup fails closed.</summary>
    public static ProfileCatalog Empty { get; } = new(null, null, null, Array.Empty<ProfileCatalogEntry>());

    /// <summary>Loads every profile under <paramref name="root"/>.</summary>
    /// <param name="root">Directory to scan; a missing directory yields an empty catalogue.</param>
    /// <param name="allowCandidate">显式允许候选档案进入观察目录；默认不保留任何候选。</param>
    public static ProfileCatalog Load(string? root, bool allowCandidate = false)
    {
        if (string.IsNullOrWhiteSpace(root) || !Directory.Exists(root))
        {
            return new ProfileCatalog(root is null ? null : Path.GetFullPath(root), null, null,
                Array.Empty<ProfileCatalogEntry>());
        }

        var fullRoot = Path.GetFullPath(root);
        var reports = LoadReports(fullRoot, allowCandidate);
        var entries = BuildEntries(
            reports.Select(report => (Report: report, Origin: ProfileOrigin.Shipped, Shadowed: false)));
        return new ProfileCatalog(fullRoot, null, null, entries);
    }

    /// <summary>
    /// Loads the shipped root and, when given, a local (self-calibration) root, with no shared
    /// root. Same as <see cref="LoadMerged(string?, string?, string?, bool)"/> with a null
    /// shared root.
    /// </summary>
    /// <param name="shippedRoot">Shipped profile directory; typically <see cref="FindDefaultRoot"/>.</param>
    /// <param name="localRoot">Local (self-calibration) profile directory, or null to skip it.</param>
    /// <param name="allowCandidate">显式允许候选档案进入观察目录；默认不保留任何候选。</param>
    public static ProfileCatalog LoadMerged(string? shippedRoot, string? localRoot, bool allowCandidate = false) =>
        LoadMerged(shippedRoot, localRoot, null, allowCandidate);

    /// <summary>
    /// Loads the shipped root and, when given, the local (self-calibration) and shared-calibration
    /// roots, and merges them with precedence before ambiguity.
    ///
    /// Within each (region, build) among formal (non-candidate) entries, only an entry whose own
    /// binding is usable (<see cref="ProtocolProfile.ToBinding"/>) may shadow anything. The usable
    /// entries are ranked - a profile that reads the server's announcement before one that infers
    /// the match from the queue, then shipped before local before shared - and the best-ranked
    /// ones shadow every other formal entry of that build, usable or not. A local profile the
    /// binding refuses therefore never hides a usable shared one, and the two never refuse each
    /// other as AMBIGUOUS (review finding 1). When no entry of a build is usable, nothing is
    /// shadowed.
    ///
    /// Whatever survives - several equally ranked usable entries, or entries of a build nothing
    /// usable claims - then goes through the same "two files, same region and build, refuse both"
    /// rule <see cref="Load"/> uses. Candidates are never ranked, shadowed or shadowing.
    /// </summary>
    /// <param name="shippedRoot">Shipped profile directory; typically <see cref="FindDefaultRoot"/>.</param>
    /// <param name="localRoot">Local (self-calibration) profile directory, or null to skip it.</param>
    /// <param name="sharedRoot">Shared-calibration profile directory, or null to skip it.</param>
    /// <param name="allowCandidate">显式允许候选档案进入观察目录；默认不保留任何候选。</param>
    public static ProfileCatalog LoadMerged(
        string? shippedRoot, string? localRoot, string? sharedRoot, bool allowCandidate = false) =>
        LoadMerged(shippedRoot, localRoot, sharedRoot, allowCandidate, rehearsal: null);

    /// <summary>
    /// <see cref="LoadMerged(string?, string?, string?, bool)"/> with a maintainer's rehearsal applied: the shipped
    /// formal profile of the rehearsed region and build is moved to <see cref="WithheldEntries"/> before anything
    /// is ranked, so a local or shared profile of that build is selected as it would be after a game update.
    /// </summary>
    /// <param name="shippedRoot">Shipped profile directory.</param>
    /// <param name="localRoot">Local (self-calibration) profile directory, or null to skip it.</param>
    /// <param name="sharedRoot">Shared-calibration profile directory, or null to skip it.</param>
    /// <param name="rehearsal">The rehearsal in force, or null for none.</param>
    public static ProfileCatalog LoadMerged(
        string? shippedRoot, string? localRoot, string? sharedRoot, CalibrationRehearsal? rehearsal) =>
        LoadMerged(shippedRoot, localRoot, sharedRoot, allowCandidate: false, rehearsal);

    /// <summary>
    /// The catalogue live capture selects from: the shipped, local and shared directories of this
    /// installation, with the rehearsal its switch file names (<see cref="CalibrationRehearsal.ReadDefault"/>).
    /// </summary>
    public static ProfileCatalog LoadMergedDefault() =>
        LoadMerged(FindDefaultRoot(), FindLocalRoot(), FindSharedRoot(), CalibrationRehearsal.ReadDefault());

    private static ProfileCatalog LoadMerged(
        string? shippedRoot, string? localRoot, string? sharedRoot, bool allowCandidate, CalibrationRehearsal? rehearsal)
    {
        var shipped = LoadReports(shippedRoot, allowCandidate);
        var withheld = rehearsal is null
            ? Array.Empty<ProfileValidationReport>()
            : shipped.Where(report => report.Profile is { } profile && rehearsal.Withholds(profile)).ToArray();
        var tagged = shipped.Where(report => !withheld.Contains(report)).Select(report => (Report: report, Origin: ProfileOrigin.Shipped))
            .Concat(LoadReports(localRoot, allowCandidate).Select(report => (Report: report, Origin: ProfileOrigin.Local)))
            .Concat(LoadReports(sharedRoot, allowCandidate).Select(report => (Report: report, Origin: ProfileOrigin.Shared)))
            .ToArray();
        var shadowed = Shadow(tagged);
        var entries = BuildEntries(tagged.Select((item, index) => (item.Report, item.Origin, shadowed.Contains(index))));
        return new ProfileCatalog(FullOrNull(shippedRoot), FullOrNull(localRoot), FullOrNull(sharedRoot), entries,
            withheld.Select(report => new ProfileCatalogEntry(report.Path, report, report.Profile!.Status)).ToArray());
    }

    private static string? FullOrNull(string? root) => string.IsNullOrWhiteSpace(root) ? null : Path.GetFullPath(root);

    /// <summary>
    /// Indices of the tagged reports that a higher-ranked usable entry of the same region and
    /// build shadows. "Usable" is the binding's own verdict, the one the state machine acts on.
    /// </summary>
    private static HashSet<int> Shadow((ProfileValidationReport Report, ProfileOrigin Origin)[] tagged)
    {
        var shadowed = new HashSet<int>();
        var formal = Enumerable.Range(0, tagged.Length)
            .Where(index => tagged[index].Report.Profile is { } profile && profile.Status != ProfileCompatibilityStatus.Candidate)
            .GroupBy(index => (tagged[index].Report.Profile!.Region, Build: tagged[index].Report.Profile!.GameBuild.ToUpperInvariant()));
        foreach (var build in formal)
        {
            var usable = build.Where(index => tagged[index].Report.Profile!.ToBinding().IsUsable).ToArray();
            if (usable.Length == 0)
            {
                continue;
            }

            var best = usable.Min(index => Rank(tagged[index].Report.Profile!, tagged[index].Origin));
            foreach (var index in build)
            {
                if (!usable.Contains(index) || Rank(tagged[index].Report.Profile!, tagged[index].Origin) != best)
                {
                    shadowed.Add(index);
                }
            }
        }

        return shadowed;
    }

    /// <summary>Lower ranks first: reading the match beats inferring it, then shipped, local, shared.</summary>
    private static int Rank(ProtocolProfile profile, ProfileOrigin origin) =>
        (profile.MatchFromQueue ? 10 : 0) + origin switch
        {
            ProfileOrigin.Shipped => 0,
            ProfileOrigin.Local => 1,
            _ => 2,
        };

    /// <summary>
    /// Reads and validates every profile file directly under one root. A missing or blank
    /// root yields no reports rather than throwing, so callers never have to special-case
    /// "no local directory yet"; a root that cannot be listed yields one failed report.
    /// </summary>
    private static ProfileValidationReport[] LoadReports(string? root, bool allowCandidate)
    {
        if (string.IsNullOrWhiteSpace(root) || !Directory.Exists(root))
        {
            return Array.Empty<ProfileValidationReport>();
        }

        string[] files;
        try
        {
            var full = Path.GetFullPath(root);
            files = ListProfileFiles(full)
                .Where(IsProtocolProfileFile)
                .OrderBy(path => path, StringComparer.Ordinal)
                .ToArray();
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            // A folder that cannot be listed is refused like a file that cannot be read: one failed report for
            // this root, and the other roots still load (review 2026-12-14, item 44).
            return new[]
            {
                ProfileValidationReport.Failure(
                    Path.GetFullPath(root), "E_PROFILE_DIRECTORY_UNREADABLE", "the profile directory could not be listed: " + ex.GetType().Name),
            };
        }

        return files.Select(ProfileLoader.Validate)
            .Where(report => allowCandidate || report.Status != "CANDIDATE")
            .ToArray();
    }

    /// <summary>
    /// Every <c>*.json</c> under a root. Elevated, in the data directory, a root that is a link is refused and no folder
    /// that is one is entered (docs/privacy-boundary.md section 4.4): nothing beyond the data directory is listed, and
    /// <see cref="ProfileLoader"/> reads each file only as a plain file of one name.
    /// </summary>
    private static IEnumerable<string> ListProfileFiles(string root)
    {
        if (!DataRootFile.IsGuarded(root))
        {
            return Directory.EnumerateFiles(root, "*.json", SearchOption.AllDirectories);
        }

        if (File.GetAttributes(root).HasFlag(FileAttributes.ReparsePoint))
        {
            throw new UnsafeDataPathException(root);
        }

        return Directory.EnumerateFiles(root, "*.json", new EnumerationOptions
        {
            RecurseSubdirectories = true,
            AttributesToSkip = FileAttributes.ReparsePoint,
            IgnoreInaccessible = false,
            MatchType = MatchType.Win32,
        });
    }

    /// <summary>
    /// Runs the "two files, same region and build (within the same candidate/formal
    /// category), refuse both" rule over every tagged report that is not already shadowed,
    /// then builds the catalogue entries. Shared by <see cref="Load"/> (where nothing is ever
    /// shadowed) and the merged loads (where shadowing was decided first).
    /// </summary>
    private static List<ProfileCatalogEntry> BuildEntries(
        IEnumerable<(ProfileValidationReport Report, ProfileOrigin Origin, bool Shadowed)> tagged)
    {
        var list = tagged.ToArray();
        var ambiguous = list
            .Where(entry => !entry.Shadowed && entry.Report.Profile is not null)
            .GroupBy(entry => (entry.Report.Profile!.Region, entry.Report.Profile.GameBuild.ToUpperInvariant(),
                Candidate: entry.Report.Profile.Status == ProfileCompatibilityStatus.Candidate))
            .Where(group => group.Count() > 1)
            .SelectMany(group => group.Select(entry => entry.Report.Path))
            .ToHashSet(StringComparer.OrdinalIgnoreCase);

        var entries = new List<ProfileCatalogEntry>(list.Length);
        foreach (var (report, origin, shadowed) in list)
        {
            var status = report.Profile is null
                ? ProfileCompatibilityStatus.Unsupported
                : ambiguous.Contains(report.Path)
                    ? ProfileCompatibilityStatus.Ambiguous
                    : report.Profile.Status;
            entries.Add(new ProfileCatalogEntry(report.Path, report, status, origin, shadowed));
        }

        return entries;
    }

    private static bool IsProtocolProfileFile(string path)
    {
        if (string.Equals(Path.GetFileName(path), SchemaFileName, StringComparison.OrdinalIgnoreCase))
        {
            return false;
        }

        var directory = Path.GetDirectoryName(path);
        while (!string.IsNullOrWhiteSpace(directory))
        {
            if (string.Equals(
                    Path.GetFileName(directory),
                    OodleSignatureDirectoryName,
                    StringComparison.OrdinalIgnoreCase))
            {
                return false;
            }

            directory = Path.GetDirectoryName(directory);
        }

        return true;
    }

    /// <summary>Loads the catalogue from <see cref="FindDefaultRoot"/>.</summary>
    /// <param name="allowCandidate">只有用户开启候选验证时才设为 true。</param>
    public static ProfileCatalog LoadDefault(bool allowCandidate = false) => Load(FindDefaultRoot(), allowCandidate);

    /// <summary>
    /// Locates the shipped <c>protocol-profiles</c> directory next to the executable. Returns null
    /// when there is none. A development build also looks next to the working directory and in
    /// every ancestor of either (see <see cref="SearchesAncestorsForProfiles"/>).
    /// </summary>
    public static string? FindDefaultRoot() =>
        FindDefaultRoot(AppContext.BaseDirectory, Directory.GetCurrentDirectory());

    /// <summary>
    /// Whether <see cref="FindDefaultRoot()"/> looks beyond the application's own folder.
    ///
    /// Only a Debug build does. The walk serves tools run from inside the repository; in a release
    /// build every output, test and installed copy has the folder beside the executable, and
    /// walking up from it or from the working directory let a <c>protocol-profiles</c> folder
    /// planted anywhere above either one stand in for the shipped catalogue whenever the installed
    /// one was missing (audit 2026-10-03, TL2-X1).
    /// </summary>
    internal static bool SearchesAncestorsForProfiles { get; } =
#if DEBUG
        true;
#else
        false;
#endif

    /// <summary><see cref="FindDefaultRoot()"/> from explicit folders, so it can be tested.</summary>
    /// <param name="applicationDirectory">Folder of the executable.</param>
    /// <param name="workingDirectory">Current working directory; consulted by development builds only.</param>
    internal static string? FindDefaultRoot(string applicationDirectory, string workingDirectory)
    {
        if (!SearchesAncestorsForProfiles)
        {
            var shipped = Path.Combine(Path.GetFullPath(applicationDirectory), DirectoryName);
            return Directory.Exists(shipped) ? shipped : null;
        }

        foreach (var start in new[] { applicationDirectory, workingDirectory })
        {
            var directory = new DirectoryInfo(start);
            while (directory is not null)
            {
                var candidate = Path.Combine(directory.FullName, DirectoryName);
                if (Directory.Exists(candidate))
                {
                    return candidate;
                }

                directory = directory.Parent;
            }
        }

        return null;
    }

    /// <summary>
    /// Path of the local (self-calibration) profile directory under the managed data
    /// directory, whether or not it exists yet. Callers that are about to write to it use
    /// this; callers that only want to read from it use <see cref="FindLocalRoot"/>.
    /// </summary>
    public static string LocalRootPath => Path.Combine(DatabasePaths.RootDirectory, DirectoryName);

    /// <summary>
    /// Locates the local (self-calibration) profile directory under the managed data
    /// directory (<see cref="DatabasePaths.RootDirectory"/>). Returns null when it does not
    /// exist yet -- a machine that has never calibrated has nothing to merge.
    /// </summary>
    public static string? FindLocalRoot() => Directory.Exists(LocalRootPath) ? LocalRootPath : null;

    /// <summary>
    /// Path of the shared-calibration profile directory under the managed data directory,
    /// whether or not it exists yet.
    /// </summary>
    public static string SharedRootPath => Path.Combine(DatabasePaths.RootDirectory, SharedDirectoryName);

    /// <summary>The shared-calibration profile directory, or null when it does not exist yet.</summary>
    public static string? FindSharedRoot() => Directory.Exists(SharedRootPath) ? SharedRootPath : null;

    /// <summary>
    /// Keeps only the newest <paramref name="keepPerRegion"/> profile files in each region
    /// subdirectory of one calibrated root, "newest" meaning the greatest <c>generated_at</c> the
    /// file declares, falling back to the file's own last-write time when that cannot be read.
    /// Call it once per root (local and shared): each root keeps its own quota, so shared
    /// profiles never push out local ones or the reverse. Never touches anything that is not a
    /// <c>.json</c> profile file or the <see cref="DisplacedSuffix"/> copy of one whose profile is
    /// gone, and never touches <see cref="SchemaFileName"/>. Pure directory
    /// hygiene: it does no scheduling and is safe to call from a startup path.
    ///
    /// Elevated, every file is listed, read and deleted through <see cref="DataRootFile"/> (review 2026-12-16, H1;
    /// docs/privacy-boundary.md section 4.4). The root and everything in it are the user's to arrange: a region folder
    /// can be a junction into a folder only administrators may change - the installation's <c>protocol-profiles</c>,
    /// say. The data directory is pinned, so a plain root is pruned as it is not elevated; a profile that is a link or
    /// has a second name is left where it is, and a region folder, or the root, that is a link is not pruned: the
    /// refusal goes to <paramref name="refused"/> and the other region folders are pruned, or, without one, it ends
    /// the prune as an <see cref="UnsafeDataPathException"/>.
    /// </summary>
    /// <param name="localRoot">Calibrated profile directory; a missing one deletes nothing.</param>
    /// <param name="keepPerRegion">How many files to keep per region subdirectory.</param>
    /// <param name="refused">
    /// Told of each folder refused as a link, elevated (an <see cref="UnsafeDataPathException"/>); null lets the refusal
    /// end the prune.
    /// </param>
    /// <returns>Paths of the files that were deleted.</returns>
    public static IReadOnlyList<string> PruneLocalProfiles(
        string localRoot, int keepPerRegion = 3, Action<IOException>? refused = null)
    {
        ArgumentException.ThrowIfNullOrEmpty(localRoot);
        ArgumentOutOfRangeException.ThrowIfNegative(keepPerRegion);

        if (!Directory.Exists(localRoot))
        {
            return Array.Empty<string>();
        }

        var deleted = new List<string>();
        try
        {
            foreach (var regionDirectory in DataRootFile.GetDirectories(localRoot))
            {
                try
                {
                    PruneRegion(regionDirectory, keepPerRegion, deleted);
                }
                catch (UnsafeDataPathException ex) when (refused is not null)
                {
                    refused(ex);
                }
            }
        }
        catch (UnsafeDataPathException ex) when (refused is not null)
        {
            refused(ex);
        }

        return deleted;
    }

    /// <summary>One region folder of <see cref="PruneLocalProfiles"/>; what it deletes is added to <paramref name="deleted"/>.</summary>
    private static void PruneRegion(string regionDirectory, int keepPerRegion, List<string> deleted)
    {
        var newestFirst = DataRootFile.GetFiles(regionDirectory, "*.json")
            .Select(file => Path.Combine(regionDirectory, file.Name))
            .Where(path => !string.Equals(Path.GetFileName(path), SchemaFileName, StringComparison.OrdinalIgnoreCase))
            .Select(path => (Path: path, GeneratedAt: ReadGeneratedAtOrFileTime(path)))
            .OrderByDescending(file => file.GeneratedAt)
            .ToArray();

        foreach (var file in newestFirst.Skip(keepPerRegion))
        {
            try
            {
                DataRootFile.Delete(file.Path);
                deleted.Add(file.Path);
            }
            catch (IOException)
            {
                // A file the OS is still holding open is left for the next run; retention
                // is a best-effort sweep, never a hard requirement of startup.
            }
        }

        // A shared profile's displaced copy goes with the profile it belongs to: a build that
        // is pruned never writes that path again, so nothing else would ever remove it (audit
        // 2026-11-20, E-2). Copies orphaned before this sweep existed go the same way.
        foreach (var displaced in DataRootFile.GetFiles(regionDirectory, "*.json" + DisplacedSuffix)
                     .Select(file => Path.Combine(regionDirectory, file.Name)))
        {
            if (File.Exists(displaced[..^DisplacedSuffix.Length]))
            {
                continue;
            }

            try
            {
                DataRootFile.Delete(displaced);
                deleted.Add(displaced);
            }
            catch (IOException)
            {
                // Best effort, as above.
            }
        }
    }

    /// <summary>
    /// Suffix of the copy a shared-profile write keeps of the document it replaced
    /// (<c>&lt;name&gt;.json.displaced</c>). Not <c>*.json</c>, so no catalogue reads it.
    /// </summary>
    public const string DisplacedSuffix = ".displaced";

    /// <summary>
    /// Reads <c>generated_at</c> out of a profile file for retention ordering only. Any
    /// failure -- missing file, bad JSON, missing or unparsable property -- falls back to the
    /// file's own last-write time rather than throwing; retention must never crash startup
    /// over one damaged file.
    /// </summary>
    private static DateTimeOffset ReadGeneratedAtOrFileTime(string path)
    {
        try
        {
            using var document = JsonDocument.Parse(DataRootFile.ReadAllText(path));
            if (document.RootElement.TryGetProperty("generated_at", out var value) &&
                value.ValueKind == JsonValueKind.String &&
                DateTimeOffset.TryParse(value.GetString(), out var generatedAt))
            {
                return generatedAt;
            }
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException
            or InvalidOperationException)
        {
            // Fall back to the file time below. InvalidOperationException is a string that parses
            // as JSON but cannot be read as text - a lone surrogate escape (audit 2026-10-03, CS4-X1).
        }

        return File.GetLastWriteTimeUtc(path);
    }

    /// <summary>
    /// The profiles that could be used for <paramref name="region"/>, ambiguity and shadowing
    /// already removed. Ordered by profile id so the result is stable.
    /// </summary>
    /// <param name="region">Region to filter by.</param>
    public IReadOnlyList<ProtocolProfile> UsableFor(Region region) => Entries
        .Where(entry => entry.Profile is { } profile && profile.Region == region)
        .Select(entry => entry.Profile!)
        .OrderBy(profile => profile.ProfileId, StringComparer.Ordinal)
        .ToArray();

    /// <summary>
    /// True when <paramref name="region"/> has a VERIFIED profile, counting one a rehearsal withholds: whether a
    /// build without a profile is a new build of a region that records (and calibrates) or a region that does not
    /// record yet. A rehearsal must read as the former, exactly as after a game update.
    /// </summary>
    /// <param name="region">Region to check.</param>
    public bool RecordsIn(Region region) =>
        UsableFor(region).Any(profile => profile.Status == ProfileCompatibilityStatus.Verified) ||
        WithheldEntries.Any(entry => entry.Report.Profile is { Status: ProfileCompatibilityStatus.Verified } profile &&
                                     profile.Region == region);

    /// <summary>True when two or more files claim <paramref name="region"/> and <paramref name="build"/>.</summary>
    /// <param name="region">Region to check.</param>
    /// <param name="build">Game build to check.</param>
    /// <param name="candidate">检查候选类别；默认只检查正式档案类别。</param>
    public bool IsAmbiguous(Region region, string build, bool candidate = false) => Entries
        .Any(entry => entry.Status == ProfileCompatibilityStatus.Ambiguous &&
                      entry.Report.Profile is { } profile &&
                      (profile.Status == ProfileCompatibilityStatus.Candidate) == candidate &&
                      profile.Region == region &&
                      string.Equals(profile.GameBuild, build, StringComparison.OrdinalIgnoreCase));

    /// <summary>
    /// Origin of a profile this catalogue returned, or null when it did not come from this
    /// catalogue's entries at all (for example, an explicitly selected file).
    /// </summary>
    /// <param name="profile">Profile previously returned by <see cref="UsableFor"/>.</param>
    public ProfileOrigin? OriginOf(ProtocolProfile profile) => Entries
        .Where(entry => entry.Profile is not null && entry.Profile == profile)
        .Select(entry => (ProfileOrigin?)entry.Origin)
        .FirstOrDefault();
}
