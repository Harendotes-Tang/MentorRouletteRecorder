using System.Collections.Concurrent;
using System.Text.Json;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.Capture;

/// <summary>
/// The settings <see cref="CaptureController"/> reads and writes. A setting that is missing, not JSON or of another
/// type reads as absent, so the controller's own default applies; one the store cannot read just now reads as it was
/// last read, and as absent only before it was ever read. A write that fails is logged and the controller goes on.
/// Without a settings store every setting reads as absent and nothing is written.
/// </summary>
/// <param name="settings">Settings store, or null.</param>
/// <param name="logger">Local diagnostic log, for a failed write or a store that cannot be read.</param>
internal sealed class CaptureControllerSettings(SettingsRepository? settings, RotatingFileLogger logger)
{
    /// <summary>1 while reads are failing; only the first failure of a run is logged, the status reads several a second.</summary>
    private int _readFailing;

    /// <summary>
    /// Each setting's stored text as last read successfully, null for one that was absent; read from several threads. A
    /// handful of fixed keys, so it stays small.
    /// </summary>
    private readonly ConcurrentDictionary<string, string?> _lastRead = new(StringComparer.Ordinal);

    /// <summary>The setting's JSON value, or null when it is missing or unreadable.</summary>
    /// <param name="key">Setting key.</param>
    internal JsonNode? Read(string key)
    {
        if (settings is null)
        {
            return null;
        }

        string? raw;
        try
        {
            raw = settings.GetSetting(key);
            _lastRead[key] = raw;
            Volatile.Write(ref _readFailing, 0);
        }
        catch (Exception ex) when (ex is Microsoft.Data.Sqlite.SqliteException or InvalidOperationException
                                       or CollectorException)
        {
            // The database itself failed, or stayed busy. Escaping, it failed the status read and a start that had
            // already committed its source (review 2026-12-16). Read as absent, the default served instead - and
            // following the game is on by default, so a passing failure started a capture the player had switched off
            // (CR C2): until the store reads again, the value read last serves; only a setting never read yet falls back
            // to its default.
            if (ex is not CollectorException && Interlocked.Exchange(ref _readFailing, 1) == 0)
                logger.WriteError("capture", "setting_read_failed", ex);
            _lastRead.TryGetValue(key, out raw);
        }

        try
        {
            return raw is null ? null : JsonNode.Parse(raw);
        }
        catch (JsonException)
        {
            return null;
        }
    }

    /// <summary>A non-blank string setting, or null.</summary>
    /// <param name="key">Setting key.</param>
    internal string? String(string key) =>
        Read(key) is JsonValue value && value.TryGetValue<string>(out var text) && !string.IsNullOrWhiteSpace(text)
            ? text
            : null;

    /// <summary>A boolean setting, or null.</summary>
    /// <param name="key">Setting key.</param>
    internal bool? Bool(string key) =>
        Read(key) is JsonValue value && value.TryGetValue<bool>(out var flag) ? flag : null;

    /// <summary>An integer setting, or null.</summary>
    /// <param name="key">Setting key.</param>
    internal int? Int(string key) =>
        Read(key) is JsonValue value && value.TryGetValue<int>(out var number) ? number : null;

    /// <summary>Writes a setting; a failure is logged, never thrown.</summary>
    /// <param name="key">Setting key.</param>
    /// <param name="value">New value; null writes JSON null.</param>
    internal void Write(string key, JsonNode? value)
    {
        try
        {
            settings?.SetSetting(key, value?.ToJsonString() ?? "null");
        }
        catch (Exception ex) when (ExceptionFilter.Recoverable(ex))
        {
            logger.WriteError("capture", "setting_write_failed", ex);
        }
    }
}
