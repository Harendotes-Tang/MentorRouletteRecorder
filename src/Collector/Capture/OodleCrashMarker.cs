using System.Globalization;
using System.Reflection;
using MentorRecorder.Collector.Storage;

namespace MentorRecorder.Collector.Capture;

/// <summary>
/// The marker kept beside the temp-copy manifest while a signature set not recorded for this executable - a donor's
/// patterns or a set found on this machine - is in force and has not yet decoded a game message
/// (<see cref="OodleSignatureRuntime.CrashSentinelPath"/>). It names the executable by its SHA-256 and says when it was
/// written, by which Collector version, and how many such rounds in a row it has outlived; no path, no user, no packet
/// data (review 2026-12-14, second round, item 2).
///
/// A marker left behind means that round neither decoded anything nor stopped cleanly - a crash the set caused, or just
/// a Collector ended at the title screen by a shutdown. So one leftover costs nothing: the next round tries the set once
/// more. A second leftover in a row, from this same version, holds temporary sets back for
/// <see cref="HoldFor"/>; after that, or once another version is installed, they are tried again. A loop of crashes
/// therefore costs at most one more crash a day, and a forced stop costs one start, not the whole patch.
/// </summary>
/// <param name="ExeSha256">SHA-256 of the executable, lowercase hex.</param>
/// <param name="WrittenAtUtc">When the marker was written; null for a marker that does not say.</param>
/// <param name="CollectorVersion">The Collector version that wrote it; null for a marker that does not say.</param>
/// <param name="Attempts">Rounds in a row that left a marker for this executable, counting this one.</param>
internal sealed record OodleCrashMarker(string ExeSha256, DateTimeOffset? WrittenAtUtc, string? CollectorVersion, int Attempts)
{
    /// <summary>How long a repeated leftover holds temporary sets back.</summary>
    internal static readonly TimeSpan HoldFor = TimeSpan.FromHours(24);

    /// <summary>This Collector's version as markers record it.</summary>
    internal static string CurrentVersion { get; } =
        typeof(OodleCrashMarker).Assembly.GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion
        ?? typeof(OodleCrashMarker).Assembly.GetName().Version?.ToString()
        ?? "unknown";

    /// <summary>
    /// Whether this leftover holds temporary sets back at <paramref name="nowUtc"/>: a second leftover in a row from
    /// this version, written less than <see cref="HoldFor"/> ago. A stamp in the future is not trusted to hold anything.
    /// </summary>
    /// <param name="nowUtc">Now.</param>
    internal bool Holds(DateTimeOffset nowUtc) =>
        Attempts >= 2 &&
        string.Equals(CollectorVersion, CurrentVersion, StringComparison.Ordinal) &&
        WrittenAtUtc is { } written && written <= nowUtc && nowUtc - written < HoldFor;

    /// <summary>The marker a round writes before its set is handed to Machina, over what an earlier round left.</summary>
    /// <param name="exeSha256">SHA-256 of the executable.</param>
    /// <param name="leftover">The marker found when the round began, or null.</param>
    /// <param name="nowUtc">Now.</param>
    internal static OodleCrashMarker Next(string exeSha256, OodleCrashMarker? leftover, DateTimeOffset nowUtc) =>
        new(exeSha256, nowUtc, CurrentVersion,
            leftover is not null && string.Equals(leftover.CollectorVersion, CurrentVersion, StringComparison.Ordinal)
                ? leftover.Attempts + 1
                : 1);

    /// <summary>
    /// The marker at <paramref name="path"/>, or null when there is none. One that cannot be read - the older form held
    /// the hash alone, or, elevated, a link or a second name of another file in its place (<see cref="DataRootFile"/>) -
    /// counts as a single leftover of an unknown version, which holds nothing back.
    /// </summary>
    /// <param name="path">Marker file.</param>
    internal static OodleCrashMarker? Read(string path)
    {
        string[] lines;
        try
        {
            if (!File.Exists(path))
            {
                return null;
            }

            lines = DataRootFile.ReadAllLines(path);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            return new OodleCrashMarker(string.Empty, null, null, 1);
        }

        var fields = lines
            .Select(line => line.Split('=', 2))
            .Where(parts => parts.Length == 2)
            .GroupBy(parts => parts[0].Trim(), StringComparer.Ordinal)
            .ToDictionary(group => group.Key, group => group.First()[1].Trim(), StringComparer.Ordinal);
        DateTimeOffset? written = fields.TryGetValue("written_at_utc", out var stamp) &&
            DateTimeOffset.TryParse(stamp, CultureInfo.InvariantCulture,
                DateTimeStyles.AssumeUniversal | DateTimeStyles.AdjustToUniversal, out var parsed)
            ? parsed
            : null;
        var attempts = fields.TryGetValue("attempts", out var count) &&
            int.TryParse(count, NumberStyles.None, CultureInfo.InvariantCulture, out var number) && number > 0
            ? number
            : 1;
        return new OodleCrashMarker(
            fields.GetValueOrDefault("exe_sha256") ?? lines.FirstOrDefault()?.Trim() ?? string.Empty,
            written,
            fields.GetValueOrDefault("collector_version"),
            attempts);
    }

    /// <summary>The marker's text.</summary>
    internal string Format() => string.Join(Environment.NewLine,
        "exe_sha256=" + ExeSha256,
        "written_at_utc=" + (WrittenAtUtc?.ToString("O", CultureInfo.InvariantCulture) ?? string.Empty),
        "collector_version=" + CollectorVersion,
        "attempts=" + Attempts.ToString(CultureInfo.InvariantCulture)) + Environment.NewLine;
}
