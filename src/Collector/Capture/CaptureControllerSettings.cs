using System.Text.Json;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.Capture;

/// <summary>
/// The settings <see cref="CaptureController"/> reads and writes. A setting that is missing, not JSON or of another
/// type reads as absent, so the controller's own default applies; a write that fails is logged and the controller
/// goes on. Without a settings store every setting reads as absent and nothing is written.
/// </summary>
/// <param name="settings">Settings store, or null.</param>
/// <param name="logger">Local diagnostic log, for a failed write.</param>
internal sealed class CaptureControllerSettings(SettingsRepository? settings, RotatingFileLogger logger)
{
    /// <summary>The setting's JSON value, or null when it is missing or unreadable.</summary>
    /// <param name="key">Setting key.</param>
    internal JsonNode? Read(string key)
    {
        if (settings is null)
        {
            return null;
        }

        try
        {
            var raw = settings.GetSetting(key);
            return raw is null ? null : JsonNode.Parse(raw);
        }
        catch (Exception ex) when (ex is JsonException or CollectorException)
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
