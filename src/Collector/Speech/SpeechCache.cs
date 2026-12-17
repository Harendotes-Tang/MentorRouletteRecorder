using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Storage;

namespace MentorRecorder.Collector.Speech;

/// <summary>
/// Audio the online speech services returned, in <c>tts-cache\</c> beside the database
/// (docs/privacy-boundary.md §8.3).
///
/// One file per sentence, named by <see cref="KeyFor"/>: the same sentence with the same voice and rate
/// is spoken again without a request. The directory is capped at <see cref="DefaultMaxBytes"/>; the
/// least recently used files go first. "Used" is the file's last-write time, stamped on every hit:
/// Windows does not keep access times by default, and the content of a cached file never changes, so
/// the write time is free to carry the stamp. Files are written to a temporary name and moved into
/// place, so the Desktop never plays half a file.
///
/// Every file operation goes through <see cref="DataRootFile"/>: elevated, nothing is read, written, stamped or
/// deleted through a link an ordinary program put in the folder's or a file's place (docs/privacy-boundary.md §4.4).
/// </summary>
public sealed class SpeechCache
{
    /// <summary>Folder name inside the data directory.</summary>
    public const string FolderName = "tts-cache";

    /// <summary>Size cap of the folder.</summary>
    public const long DefaultMaxBytes = 20 * 1024 * 1024;

    /// <summary>Extension of a cached file.</summary>
    public const string Extension = ".wav";

    private const string TemporaryExtension = ".tmp";

    private static readonly TimeSpan StaleTemporaryAge = TimeSpan.FromHours(1);

    private readonly long _maxBytes;
    private readonly IClock _clock;
    private readonly Func<RotatingFileLogger> _logger;
    private readonly object _gate = new();
    private bool _trimRefusalLogged;

    /// <summary>Creates a cache.</summary>
    /// <param name="dataDirectory">Directory holding the database.</param>
    /// <param name="clock">Stamps "last used"; the system clock when null.</param>
    /// <param name="maxBytes">Size cap; <see cref="DefaultMaxBytes"/> when null.</param>
    /// <param name="logger">Local diagnostic log, told once when a trim is refused; none when null.</param>
    public SpeechCache(
        string dataDirectory, IClock? clock = null, long? maxBytes = null, Func<RotatingFileLogger>? logger = null)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(dataDirectory);
        Directory = Path.Combine(Path.GetFullPath(dataDirectory), FolderName);
        _clock = clock ?? SystemClock.Instance;
        _maxBytes = maxBytes ?? DefaultMaxBytes;
        ArgumentOutOfRangeException.ThrowIfLessThan(_maxBytes, 1);
        _logger = logger ?? (static () => RotatingFileLogger.Disabled);
    }

    /// <summary>Full path of <c>tts-cache\</c>.</summary>
    public string Directory { get; }

    /// <summary>Includes the synthesis target so changing an endpoint or model cannot reuse its predecessor's audio.</summary>
    public static string KeyFor(OnlineSpeechConfig config, int ratePercent, string text)
    {
        ArgumentNullException.ThrowIfNull(config);
        ArgumentNullException.ThrowIfNull(text);
        // Only settings used by the active provider belong in the cache identity. The key
        // itself is deliberately absent; rotating credentials does not change the sound.
        var material = JsonSerializer.Serialize(new object?[]
        {
            "speech-cache-v2", SpeechProviderWire.Format(config.Provider),
            OnlineSpeechClient.KeyBinding(config),
            config.Provider == SpeechProvider.OpenAiCompatible ? config.OpenAiModel : null,
            config.Voice, ratePercent, text,
        });
        return Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(material))).ToLowerInvariant();
    }

    /// <summary>Path of the file for a key.</summary>
    /// <param name="key">Key from <see cref="KeyFor"/>.</param>
    public string PathFor(string key)
    {
        if (key is null || key.Length != 64 || !key.All(char.IsAsciiHexDigitLower))
        {
            throw new ArgumentException("not a cache key", nameof(key));
        }

        return Path.Combine(Directory, key + Extension);
    }

    /// <summary>
    /// Returns a cached sentence and updates its last-use time. Removes files whose PCM header
    /// or sample length no longer matches the canonical file written by the synthesizer.
    /// </summary>
    /// <param name="key">Key from <see cref="KeyFor"/>.</param>
    public string? TryGet(string key)
    {
        var path = PathFor(key);
        lock (_gate)
        {
            try
            {
                var info = new FileInfo(path);
                if (!info.Exists)
                {
                    return null;
                }

                if (!HasCompleteAudio(path))
                {
                    DataRootFile.Delete(path);
                    return null;
                }

                DataRootFile.SetLastWriteTimeUtc(path, _clock.UtcNow.UtcDateTime);
                return path;
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                return null;
            }
        }
    }

    /// <summary>
    /// Writes a file for a key atomically, then trims the folder to its cap. Returns the file's path.
    /// </summary>
    /// <param name="key">Key from <see cref="KeyFor"/>.</param>
    /// <param name="audio">Canonical WAV bytes.</param>
    public string Store(string key, byte[] audio)
    {
        ArgumentNullException.ThrowIfNull(audio);
        var path = PathFor(key);
        lock (_gate)
        {
            DataRootFile.CreateDirectory(Directory);
            var temporary = Path.Combine(Directory, "." + key + "." + Guid.NewGuid().ToString("N") + TemporaryExtension);
            try
            {
                using (var stream = DataRootFile.Open(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None))
                {
                    stream.Write(audio);
                    stream.Flush(flushToDisk: true);
                }

                DataRootFile.SetLastWriteTimeUtc(temporary, _clock.UtcNow.UtcDateTime);
                DataRootFile.Move(temporary, path, overwrite: true);
            }
            finally
            {
                TryDelete(temporary);
            }

            Trim(keep: path);
            return path;
        }
    }

    /// <summary>Total bytes of the cached files.</summary>
    public long SizeBytes()
    {
        lock (_gate)
        {
            return Files().Sum(file => file.Length);
        }
    }

    /// <summary>
    /// True when <paramref name="path"/> is a file directly inside this cache folder with the cache's
    /// naming, the rule the Desktop applies before playing anything.
    /// </summary>
    /// <param name="path">Candidate path.</param>
    public bool Contains(string path)
    {
        ArgumentNullException.ThrowIfNull(path);
        var full = Path.GetFullPath(path);
        var name = Path.GetFileNameWithoutExtension(full);
        return string.Equals(Path.GetDirectoryName(full), Directory, StringComparison.OrdinalIgnoreCase) &&
               string.Equals(Path.GetExtension(full), Extension, StringComparison.OrdinalIgnoreCase) &&
               name.Length == 64 && name.All(char.IsAsciiHexDigitLower);
    }

    /// <summary>
    /// Keeps the folder to its cap. Elevated, a folder that is no longer a plain folder of the data directory, or a file
    /// that is a link or has a second name, is left alone (review 2026-12-16, H1, CR S3; docs/privacy-boundary.md
    /// §4.4) - and the log says so once for this cache, so a cache that stops keeping to its cap is explained.
    /// </summary>
    private void Trim(string keep)
    {
        try
        {
            var now = _clock.UtcNow.UtcDateTime;
            foreach (var stale in DataRootFile.GetFiles(Directory, "*" + TemporaryExtension))
            {
                if (now - stale.LastWriteTimeUtc > StaleTemporaryAge)
                {
                    TryDelete(stale.FullName, NoteRefusedTrim);
                }
            }

            var files = Files().ToList();
            var total = files.Sum(file => file.Length);
            foreach (var file in files
                         .Where(file => !string.Equals(file.FullName, keep, StringComparison.OrdinalIgnoreCase))
                         .OrderBy(file => file.LastWriteTimeUtc)
                         .ThenBy(file => file.Name, StringComparer.Ordinal))
            {
                if (total <= _maxBytes)
                {
                    break;
                }

                if (TryDelete(file.FullName, NoteRefusedTrim))
                {
                    total -= file.Length;
                }
            }
        }
        catch (UnsafeDataPathException ex)
        {
            NoteRefusedTrim(ex);
        }
    }

    private void NoteRefusedTrim(UnsafeDataPathException refusal)
    {
        if (_trimRefusalLogged)
        {
            return;
        }

        _trimRefusalLogged = true;
        _logger().Write(LogLevel.Warn, "speech", "speech_cache_trim_refused", new Dictionary<string, object?>
        {
            ["error_type"] = refusal.GetType().Name,
        });
    }

    private IEnumerable<FileInfo> Files() =>
        System.IO.Directory.Exists(Directory)
            ? DataRootFile.GetFiles(Directory, "*" + Extension).Where(file => Contains(file.FullName))
            : Enumerable.Empty<FileInfo>();

    private static bool HasCompleteAudio(string path)
    {
        using var stream = DataRootFile.Open(path, FileMode.Open, FileAccess.Read, FileShare.Read);
        Span<byte> header = stackalloc byte[WaveFile.CanonicalHeaderBytes];
        return stream.Length <= OnlineSpeechClient.MaxResponseBytes &&
               stream.ReadAtLeast(header, header.Length, throwOnEndOfStream: false) == header.Length &&
               WaveFile.IsCanonicalHeader(header, stream.Length);
    }

    /// <param name="path">The file.</param>
    /// <param name="refused">Told when the file was refused as a link, elevated; such a refusal is swallowed otherwise too.</param>
    private static bool TryDelete(string path, Action<UnsafeDataPathException>? refused = null)
    {
        try
        {
            if (File.Exists(path))
            {
                DataRootFile.Delete(path);
            }

            return true;
        }
        catch (UnsafeDataPathException ex) when (refused is not null)
        {
            refused(ex);
            return false;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            // A file the Desktop is playing right now cannot be deleted; the next store retries.
            return false;
        }
    }
}
