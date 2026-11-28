using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace MentorRecorder.Collector.Protocol.Pipeline;

/// <summary>Local, per-build stage bindings outside the automatic-recording profile catalog.</summary>
internal sealed class DutyStageCalibrationStore(string databasePath)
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
            using var stream = File.OpenRead(path);
            if (stream.Length <= MaxBytes &&
                JsonSerializer.Deserialize<Binding>(stream) is { Version: FormatVersion, Region: "CN" } value &&
                value.Build == build && value.Territory == recipe.Territory &&
                value.Carriers is { } carriers && recipe.IsCompleteBinding(carriers))
                result = carriers;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException)
        {
            // Missing, malformed and unreadable caches require fresh verification.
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
            Directory.CreateDirectory(_root);
            var bytes = JsonSerializer.SerializeToUtf8Bytes(new Binding(FormatVersion, "CN", build, recipe.Territory, carriers));
            File.WriteAllBytes(temporary, bytes);
            File.Move(temporary, path, overwrite: true);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            // The verified in-memory binding is still usable until shutdown.
        }
        finally
        {
            try { File.Delete(temporary); }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException) { }
        }
    }

    private string FilePath(string build, int territory)
    {
        // A build is evidence, never an input path.
        var digest = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(build)));
        return Path.Combine(_root, $"{territory}-{digest}.json");
    }
}
