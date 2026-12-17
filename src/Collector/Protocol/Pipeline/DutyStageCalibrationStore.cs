using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using MentorRecorder.Collector.Storage;

namespace MentorRecorder.Collector.Protocol.Pipeline;

/// <summary>
/// Local, per-build stage bindings outside the automatic-recording profile catalog. A failure to read or
/// write one never reaches the overlay or a record; it goes to <paramref name="fault"/> (an event name and
/// the exception) for the local diagnostic log, as a calibration fault does, so that a binding relearned at
/// every start can be explained. Every file operation goes through <see cref="DataRootFile"/>: elevated, nothing is
/// read, written or deleted through a link in the data directory, and a refusal is reported like any other failure
/// (docs/privacy-boundary.md §4.4).
/// </summary>
/// <param name="databasePath">The database file; the bindings live in a folder beside it.</param>
/// <param name="fault">Receives a failed load, save or removal; a listener that throws costs nothing here.</param>
internal sealed class DutyStageCalibrationStore(string databasePath, Action<string, Exception>? fault = null)
{
    private const int FormatVersion = 1;
    private const int MaxBytes = 4096;

    private readonly string _root = Path.Combine(Path.GetDirectoryName(databasePath)!, "duty-stage-calibration");
    private readonly Dictionary<(string Build, int Territory), Dictionary<ushort, ushort>?> _cache = new();

    internal sealed record Binding(int Version, string Region, string Build, int Territory,
        Dictionary<ushort, ushort> Carriers);

    public Dictionary<ushort, ushort>? Load(string build, DutyStageRecipe recipe)
    {
        var key = (build, recipe.Territory);
        if (_cache.TryGetValue(key, out var cached))
            return cached;

        var path = FilePath(build, recipe.Territory);
        Dictionary<ushort, ushort>? result = null;
        try
        {
            using var stream = DataRootFile.Open(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            if (stream.Length > MaxBytes)
            {
                // Larger than any binding this store writes: not read, and reported as any unreadable file is
                // (audit 2026-12-06, D1b-2).
                Report("duty_stage_calibration_load_failed",
                    new InvalidDataException($"a stage binding holds {stream.Length} bytes, more than {MaxBytes}"));
            }
            else if (JsonSerializer.Deserialize<Binding>(stream) is { Version: FormatVersion, Region: "CN" } value &&
                value.Build == build && value.Territory == recipe.Territory &&
                value.Carriers is { } carriers && recipe.IsCompleteBinding(carriers))
                result = carriers;
        }
        catch (Exception error) when (error is FileNotFoundException or DirectoryNotFoundException)
        {
            // Nothing learned yet for this build and duty: the ordinary case, not a fault.
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException)
        {
            // Malformed and unreadable caches require fresh verification.
            Report("duty_stage_calibration_load_failed", error);
        }

        _cache[key] = result;
        return result;
    }

    public void Save(string build, DutyStageRecipe recipe, Dictionary<ushort, ushort> carriers)
    {
        _cache[(build, recipe.Territory)] = carriers;
        var path = FilePath(build, recipe.Territory);
        var temporary = path + ".tmp-" + Guid.NewGuid().ToString("N");
        try
        {
            DataRootFile.CreateDirectory(_root);
            var bytes = JsonSerializer.SerializeToUtf8Bytes(new Binding(FormatVersion, "CN", build, recipe.Territory, carriers));
            DataRootFile.WriteAllBytes(temporary, bytes);
            DataRootFile.Move(temporary, path, overwrite: true);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            // The verified in-memory binding is still usable until shutdown.
            Report("duty_stage_calibration_save_failed", error);
        }
        finally
        {
            try { DataRootFile.Delete(temporary); }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException) { }
        }
    }

    /// <summary>
    /// Forgets every learned binding, on disk and in memory, for 清空校准进度: each supported duty is learned
    /// again from its next clean clear. A tracker already following a run keeps its carriers to the end of it.
    /// A file that cannot be removed is reported and left; the next learned binding overwrites it.
    /// </summary>
    public Exception? Forget()
    {
        _cache.Clear();
        Exception? failure = null;
        try
        {
            foreach (var file in DataRootFile.GetFiles(_root, "*.json"))
            {
                try { DataRootFile.Delete(Path.Combine(_root, file.Name)); }
                catch (Exception error) when (error is IOException or UnauthorizedAccessException)
                {
                    Report("duty_stage_calibration_forget_failed", error);
                    failure ??= error;
                }
            }
        }
        catch (DirectoryNotFoundException) { }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            Report("duty_stage_calibration_forget_failed", error);
            failure ??= error;
        }
        return failure;
    }

    private void Report(string eventName, Exception error)
    {
        try
        {
            fault?.Invoke(eventName, error);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
        }
    }

    private string FilePath(string build, int territory)
    {
        // A build is evidence, never an input path.
        var digest = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(build)));
        return Path.Combine(_root, $"{territory}-{digest}.json");
    }
}
