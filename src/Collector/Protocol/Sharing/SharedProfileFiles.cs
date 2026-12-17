using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Storage;

namespace MentorRecorder.Collector.Protocol.Sharing;

/// <summary>
/// Shared profiles on disk: <c>&lt;root&gt;/&lt;cn|global&gt;/&lt;region&gt;.&lt;build&gt;.shared.json</c>.
/// Production root is
/// <see cref="Profiles.ProfileCatalog.SharedRootPath"/>. One file per region and build; writing again
/// replaces it atomically, and nothing but a verified <see cref="SharedProfileBuildResult"/> is written. Every file
/// operation goes through <see cref="DataRootFile"/>: elevated, nothing is written, copied, renamed or deleted through a
/// link in the data directory (docs/privacy-boundary.md §4.4).
/// </summary>
public static class SharedProfileFiles
{
    /// <summary>Path of the shared profile for a region and build under <paramref name="root"/>.</summary>
    /// <param name="root">Shared profile directory.</param>
    /// <param name="region">CN or GLOBAL.</param>
    /// <param name="gameBuild">Client build.</param>
    public static string PathFor(string root, Region region, string gameBuild)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(root);
        return Path.Combine(
            Path.GetFullPath(root), LocalProfileWriter.RegionDirectory(region), SharedProfileBuilder.ProfileIdFor(region, gameBuild) + ".json");
    }

    /// <summary>
    /// Where the document a write displaced is kept until the next write or removal. Not
    /// <c>*.json</c>, so no catalogue reads it. A build has one shared profile path, so a new
    /// document is written over the one in use; when that write is not adopted after all, the
    /// one it displaced must come back, or the build has no shared profile at the next start
    /// although nobody withdrew it (audit 2026-11-10, E-1).
    /// </summary>
    private static string DisplacedPathFor(string path) => path + ProfileCatalog.DisplacedSuffix;

    /// <summary>
    /// Removes the document a write displaced, once that write was adopted: nothing can bring it back
    /// any more, and kept beside the profile in use it was a second profile document - possibly a
    /// revoked or contradicted one - left on disk until the next write for the build (audit 2026-11-20,
    /// E-2). Best effort: a copy that cannot be removed now goes with the next write, removal or prune.
    /// </summary>
    /// <param name="root">Shared profile directory.</param>
    /// <param name="region">CN or GLOBAL.</param>
    /// <param name="gameBuild">Client build.</param>
    public static void ForgetDisplaced(string root, Region region, string gameBuild)
    {
        try
        {
            DataRootFile.Delete(DisplacedPathFor(PathFor(root, region, gameBuild)));
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
        }
    }

    /// <summary>Writes a built shared profile atomically and returns its path.</summary>
    /// <param name="built">A <see cref="SharedProfileBuildStatus.Built"/> result.</param>
    /// <param name="root">Shared profile directory.</param>
    public static string Write(SharedProfileBuildResult built, string root)
    {
        ArgumentNullException.ThrowIfNull(built);
        if (built is not { Status: SharedProfileBuildStatus.Built, Json: { } json, Profile: { } profile })
        {
            throw new InvalidOperationException("only a built shared profile can be written");
        }

        var path = PathFor(root, profile.Region, profile.GameBuild);
        var directory = Path.GetDirectoryName(path)!;
        DataRootFile.CreateDirectory(directory);
        // Not *.json, so a catalogue scanning the directory mid-write never reads half a file.
        var temporary = Path.Combine(directory, Path.GetFileNameWithoutExtension(path) + ".tmp-" + Guid.NewGuid().ToString("N"));
        try
        {
            // Flushed before the rename, which NTFS journals without the data (DurableFile).
            DurableFile.WriteNew(temporary, json);
            // Keeps exactly the document this write replaces; an older kept one is of no use any more.
            var displaced = DisplacedPathFor(path);
            if (File.Exists(path))
            {
                DataRootFile.Copy(path, displaced, overwrite: true);
            }
            else
            {
                DataRootFile.Delete(displaced);
            }

            DataRootFile.Move(temporary, path, overwrite: true);
        }
        finally
        {
            if (File.Exists(temporary))
            {
                DataRootFile.Delete(temporary);
            }
        }

        return path;
    }

    /// <summary>Removes the shared profile for a region and build; false when there was none or it could not be removed.</summary>
    /// <param name="root">Shared profile directory.</param>
    /// <param name="region">CN or GLOBAL.</param>
    /// <param name="gameBuild">Client build.</param>
    public static bool Delete(string root, Region region, string gameBuild)
    {
        var path = PathFor(root, region, gameBuild);
        try
        {
            // A removal is about the document in use; one displaced earlier goes with it.
            DataRootFile.Delete(DisplacedPathFor(path));
            if (!File.Exists(path))
            {
                return false;
            }

            DataRootFile.Delete(path);
            return true;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            return false;
        }
    }

    /// <summary>
    /// 取消绑定时按 canonical 哈希删除本次尚未采用的派生文档。调用者须持有写入/撤下共用的文件锁，
    /// 已被其他文档替换、损坏或无法读取时保留原文件，不扩大为按路径盲删。
    /// 该文档写入时覆盖过另一份文档的，把那一份放回原处，而不是留下空路径（审计 2026-11-10，E-1）。
    /// </summary>
    public static bool DeleteIfMatches(string root, Region region, string gameBuild, string expectedSha256)
    {
        var path = PathFor(root, region, gameBuild);
        try
        {
            if (!File.Exists(path) || !string.Equals(ProfileLoader.Load(path).ProfileSha256, expectedSha256, StringComparison.Ordinal))
                return false;
            var displaced = DisplacedPathFor(path);
            if (File.Exists(displaced))
            {
                DataRootFile.Move(displaced, path, overwrite: true);
            }
            else
            {
                DataRootFile.Delete(path);
            }

            return true;
        }
        catch (Exception exception) when (exception is not OutOfMemoryException and not StackOverflowException)
        {
            return false;
        }
    }
}
