using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Protocol.Sharing;
using MentorRecorder.Collector.Reference;

namespace MentorRecorder.Collector.Protocol.Calibration;

/// <summary>
/// The three things calibration needs from outside the pipeline, so tests can point every one
/// of them at a temp directory: where templates come from, how the formal selector is rebuilt
/// after a local profile was written, and how its validated contents are prepared before publication.
/// </summary>
/// <param name="SelectTemplate">Template for a region; shipped profiles only in production.</param>
/// <param name="ReloadSelect">Builds a fresh formal selector over the shipped and local roots.</param>
/// <param name="PrepareWrite">Prepares an unpublished profile; the pipeline owns its commit or disposal.</param>
public sealed record CalibrationServices(
    Func<Region, CalibrationTemplate?> SelectTemplate,
    Func<Func<GameProcessDetection, ProfileSelection>> ReloadSelect,
    Func<CalibrationDraft, CalibrationTemplate, string, DateTimeOffset, PreparedLocalProfile> PrepareWrite)
{
    /// <summary>
    /// Reads the evidence an earlier run of the Collector left for this region, build and
    /// template, or null when there is none.
    ///
    /// Inert by default, like the two below. Persistence touches a directory outside the
    /// caller's control, so it is something a caller opts into - <see cref="Default"/> does,
    /// and a test that builds its own services does not unless it points them somewhere of
    /// its own.
    /// </summary>
    public Func<Region, string, string, CalibrationSnapshot?> LoadEvidence { get; init; } =
        (_, _, _) => null;

    /// <summary>Writes the evidence so the next run can carry on from it. Never throws.</summary>
    public Func<Region, string, string, CalibrationSnapshot, bool> SaveEvidence { get; init; } =
        (_, _, _, _) => false;

    /// <summary>
    /// Removes the evidence for a build. Called when the player discards it and when a profile
    /// has been written, so neither decision is undone by the next restart. Throws when the file
    /// is there and cannot be removed, so 清空校准进度 can say it did not happen (audit 2026-11-20, C-2).
    /// </summary>
    public Action<Region, string> DeleteEvidence { get; init; } = (_, _) => { };

    /// <summary>Why the evidence for a build was or was not adopted: OK, NO_FILE, OTHER_TEMPLATE...</summary>
    public Func<Region, string, string, string> ExplainEvidence { get; init; } = (_, _, _) => "NO_STORE";

    /// <summary>
    /// Remembers a roulette name the player corrected. Inert by default like the evidence
    /// seams, so a test that builds its own services never writes to the real data directory.
    /// </summary>
    public Action<Region, int, string, DateTimeOffset> RecordRouletteName { get; init; } =
        (_, _, _, _) => { };

    /// <summary>The roulette names to render a timeline with, corrections included.</summary>
    public Func<RouletteCatalog> LoadRoulettes { get; init; } = () => RouletteCatalog.Default;

    /// <summary>
    /// Downloads the shared calibrations published for a region, client build and template (null: any template).
    ///
    /// Inert by default, like the evidence seams: it answers DISABLED at once and sends nothing, so
    /// services a test builds for itself can never reach the network. <see cref="WithSharedCalibrationIn"/>
    /// wires the real client, which additionally honours <c>MR_DISABLE_SHARED_FETCH</c> on every call.
    /// </summary>
    public Func<Region, string, string?, CancellationToken, Task<SharedCalibrationFetchResult>> FetchSharedCalibration { get; init; } =
        (_, _, _, _) => Task.FromResult(SharedCalibrationFetchResult.Disabled);

    /// <summary>
    /// Where downloaded codes, fetch bookkeeping and rejection records are kept. Inert by default: it
    /// remembers nothing and never touches the disk.
    /// </summary>
    public ISharedCalibrationStore SharedCalibrations { get; init; } = SharedCalibrationStore.Inert;

    /// <summary>公开白名单摘要的独立留存；默认内存，只有生产/显式测试路径才持久化。</summary>
    public CalibrationEvidenceReceiptStore PublicEvidenceStore { get; init; } = new();

    /// <summary>
    /// True once a caller wired <see cref="FetchSharedCalibration"/> and <see cref="SharedCalibrations"/>.
    /// Until then the pipeline never schedules a download or reads a stored code at all, so services a
    /// test builds for itself add no background work. Importing a pasted code does not depend on it.
    /// </summary>
    public bool SharedFetchWired { get; init; }

    /// <summary>
    /// Writes a shared profile that passed local verification and returns its path. Inert by default: it
    /// refuses, so a candidate can pass but never bind until a caller points it somewhere
    /// (<see cref="WithSharedProfilesIn"/>).
    /// </summary>
    public Func<SharedProfileBuildResult, string> WriteSharedProfile { get; init; } =
        _ => throw new InvalidOperationException("no shared profile directory is configured");

    /// <summary>Removes the shared profile of a region and build when it was withdrawn. Inert by default. Never throws.</summary>
    public Action<Region, string> DeleteSharedProfile { get; init; } = (_, _) => { };

    /// <summary>取消尚未采用的写入时，只删除仍匹配本次 canonical 哈希的派生档案；MRC 不受影响。</summary>
    public Func<Region, string, string, bool> DeleteSharedProfileIfMatches { get; init; } = (_, _, _) => false;

    /// <summary>
    /// Removes the copy a shared-profile write kept of the document it displaced, once that write was adopted
    /// (audit 2026-11-20, E-2). Inert by default. Never throws.
    /// </summary>
    public Action<Region, string> ForgetDisplacedSharedProfile { get; init; } = (_, _) => { };

    /// <summary>
    /// Puts away the local profile of a region and build: either because this machine's own
    /// traffic disproved it, or because the player asked for it through 重新校准. The third
    /// argument is the suffix that says which (<see cref="LocalProfileFiles.RetiredSuffix"/> or
    /// <see cref="LocalProfileFiles.RetiredByRequestSuffix"/>).
    ///
    /// Inert by default, like the evidence seams: a test that builds its own services can retire
    /// a profile without anything happening to the real data directory until it points the seam
    /// somewhere of its own (<see cref="WithLocalProfilesIn"/>). Never throws.
    /// </summary>
    public Action<Region, string, string> RetireLocalProfile { get; init; } = (_, _, _) => { };

    /// <summary>
    /// Puts back the local profile the player retired through 重新校准. False when there was
    /// nothing to put back or the file system refused; never throws. Inert by default, like
    /// <see cref="RetireLocalProfile"/>, and wired by <see cref="WithLocalProfilesIn"/>.
    /// </summary>
    public Func<Region, string, bool> RestoreLocalProfile { get; init; } = (_, _) => false;

    /// <summary>
    /// Whether a retired local profile is waiting to be put back for a region and build, which
    /// is what the capture status tells the desktop so it can offer the rollback. Inert by
    /// default: a test that builds its own services sees no rollback until it points the local
    /// profile seams at a directory of its own. Never throws.
    /// </summary>
    public Func<Region, string, bool> HasRetiredLocalProfile { get; init; } = (_, _) => false;

    /// <summary>
    /// The local profile of a region and build as the loader reads it, or null when there is none
    /// or the loader refuses it. What lets a restore tell a profile that came back unusable from
    /// one the catalogue merely ranks below another (audit 2026-10-03, CS-8). Inert by default,
    /// like <see cref="RestoreLocalProfile"/>, and wired by <see cref="WithLocalProfilesIn"/>.
    /// </summary>
    public Func<Region, string, ProtocolProfile?> LoadLocalProfile { get; init; } = (_, _) => null;

    /// <summary>
    /// Every local profile of a region the loader accepts: this machine's own calibrations, each written only after the
    /// player confirmed its timeline. What the shared-calibration consensus reads its own shape prior from (plan §20.5),
    /// so that no value from the repository decides a gate. Inert by default; wired by <see cref="WithLocalProfilesIn"/>.
    /// Never throws for anything found on disk.
    /// </summary>
    public Func<Region, IReadOnlyList<ProtocolProfile>> LoadLocalProfiles { get; init; } = _ => Array.Empty<ProtocolProfile>();

    /// <summary>
    /// Every shared profile of a region the loader accepts. Only those the shared-calibration store records as settled
    /// count as verified on this machine; the caller asks the store. Inert by default; wired by <see cref="WithSharedProfilesIn"/>.
    /// </summary>
    public Func<Region, IReadOnlyList<ProtocolProfile>> LoadSharedProfiles { get; init; } = _ => Array.Empty<ProtocolProfile>();

    /// <summary>The shared-calibration seams pointed at a fetch and a store of the caller's choosing.</summary>
    /// <param name="fetch">Fetches codes for a region, build and template.</param>
    /// <param name="store">Keeps what was fetched.</param>
    public CalibrationServices WithSharedCalibration(
        Func<Region, string, string?, CancellationToken, Task<SharedCalibrationFetchResult>> fetch, ISharedCalibrationStore store)
    {
        ArgumentNullException.ThrowIfNull(fetch);
        ArgumentNullException.ThrowIfNull(store);
        return this with { FetchSharedCalibration = fetch, SharedCalibrations = store, SharedFetchWired = true };
    }

    /// <summary>
    /// The real shared-calibration wiring: the download client and a store under <paramref name="root"/>
    /// (production: <see cref="SharedCalibrationStore.RootPath"/>). Constructing it sends and writes
    /// nothing. Not part of <see cref="Default"/>: only the shipping pipeline
    /// (<c>LiveProtocolPipeline.CreateDefault</c>) opts in, so a pipeline a test builds never downloads.
    /// </summary>
    /// <param name="root">Directory for the store.</param>
    public CalibrationServices WithSharedCalibrationIn(string root) =>
        WithSharedCalibration(SharedCalibrationClient.CreateDefault().FetchAsync, new SharedCalibrationStore(root)) with
        {
            PublicEvidenceStore = new CalibrationEvidenceReceiptStore(Path.Combine(root, "public-evidence")),
        };

    /// <summary>The shared-profile seams pointed at a directory; production uses <see cref="ProfileCatalog.SharedRootPath"/>.</summary>
    /// <param name="root">Directory holding shared profiles by region.</param>
    public CalibrationServices WithSharedProfilesIn(string root)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(root);
        return this with
        {
            WriteSharedProfile = built => SharedProfileFiles.Write(built, root),
            DeleteSharedProfile = (region, build) => SharedProfileFiles.Delete(root, region, build),
            DeleteSharedProfileIfMatches = (region, build, sha) => SharedProfileFiles.DeleteIfMatches(root, region, build, sha),
            ForgetDisplacedSharedProfile = (region, build) => SharedProfileFiles.ForgetDisplaced(root, region, build),
            LoadSharedProfiles = ProfilesIn(root),
        };
    }

    /// <summary>
    /// The profiles of a region one directory holds, as the catalogue loads them: refused, candidate and ambiguous files
    /// left out. A directory that does not exist holds none.
    /// </summary>
    /// <param name="root">Profile directory.</param>
    internal static Func<Region, IReadOnlyList<ProtocolProfile>> ProfilesIn(string root) =>
        region => ProfileCatalog.Load(root).UsableFor(region);

    /// <summary>
    /// The local-profile seams - writing one and putting one away - pointed at a directory;
    /// production uses <see cref="ProfileCatalog.LocalRootPath"/>. The two belong together: a
    /// profile must be retired out of the same directory it was written into, or the catalogue
    /// keeps selecting the file the traffic disproved.
    /// </summary>
    /// <param name="root">Directory holding this machine's calibrated profiles by region.</param>
    public CalibrationServices WithLocalProfilesIn(string root)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(root);
        return this with
        {
            PrepareWrite = (draft, template, build, now) => LocalProfileWriter.Prepare(draft, template, build, now, root),
            RetireLocalProfile = (region, build, suffix) => LocalProfileFiles.Retire(root, region, build, suffix),
            RestoreLocalProfile = (region, build) => LocalProfileFiles.Restore(root, region, build),
            HasRetiredLocalProfile = (region, build) => LocalProfileFiles.HasRetired(root, region, build),
            LoadLocalProfile = (region, build) =>
                ProfileLoader.Validate(LocalProfileFiles.PathFor(root, region, build)).Profile,
            LoadLocalProfiles = ProfilesIn(root),
        };
    }

    /// <summary>The three evidence seams pointed at a directory. Production points them at the data root.</summary>
    /// <param name="root">Directory holding the evidence files.</param>
    public CalibrationServices WithEvidenceIn(string root) => this with
    {
        LoadEvidence = (region, build, templateSha) =>
            CalibrationEvidenceStore.Load(root, region, build, templateSha),
        SaveEvidence = (region, build, templateSha, snapshot) =>
            CalibrationEvidenceStore.Save(root, region, build, templateSha, snapshot),
        DeleteEvidence = (region, build) => CalibrationEvidenceStore.Delete(root, region, build),
        ExplainEvidence = (region, build, templateSha) =>
            CalibrationEvidenceStore.Explain(root, region, build, templateSha),
    };

    /// <summary>The roulette-name seams pointed at one file.</summary>
    /// <param name="path">Override file holding the player's corrections.</param>
    public CalibrationServices WithRouletteNamesIn(string path) => this with
    {
        RecordRouletteName = (region, id, name, now) =>
            RouletteNameOverrides.Record(path, region, id, name, now),
        LoadRoulettes = () => RouletteCatalog.WithLocalNames(path),
    };

    /// <summary>
    /// Production wiring: shipped templates, the catalogue merged over the shipped, local and shared roots,
    /// with the rehearsal switch file applied (CalibrationRehearsal), managed data directory. The shared-calibration
    /// download and profile write stay inert here; the
    /// shipping pipeline opts into them (<c>LiveProtocolPipeline.CreateDefault</c>).
    /// </summary>
    public static CalibrationServices Default => new CalibrationServices(
        region => CalibrationTemplate.Select(ProfileCatalog.LoadDefault(), region),
        () =>
        {
            var selector = new ProfileSelector(ProfileCatalog.LoadMergedDefault());
            return game => selector.Select(game.Region, game.GameBuild);
        },
        (draft, template, build, now) => LocalProfileWriter.Prepare(draft, template, build, now, ProfileCatalog.LocalRootPath))
        .WithLocalProfilesIn(ProfileCatalog.LocalRootPath)
        .WithEvidenceIn(CalibrationEvidenceStore.RootPath)
        .WithRouletteNamesIn(RouletteNameOverrides.DefaultPath);
}

/// <summary>What a confirmed calibration produced.</summary>
/// <param name="ProfileId">Profile id of the local profile.</param>
/// <param name="ProfilePath">Where it was written.</param>
/// <param name="BoundInSession">True when the running capture session started recording with it.</param>
public sealed record CalibrationConfirmation(string ProfileId, string ProfilePath, bool BoundInSession);
