namespace MentorRecorder.Collector.Domain;

/// <summary>
/// The one UUID rule for identifiers that arrive over the pipe or are read back from what this software stored: the
/// 36-character 8-4-4-4-12 form, hexadecimal digits and dashes only, in either case. <c>Guid.TryParseExact</c>
/// with <c>"D"</c> alone is wider - it also takes a signed or <c>0x</c>-prefixed group - and the places that used it
/// disagreed with the ones that did not (review 2026-12-14, maintainability D).
/// </summary>
public static class WireUuid
{
    /// <summary>Whether <paramref name="text"/> is a UUID in the canonical form, in either case.</summary>
    /// <param name="text">Text to check; null is not a UUID.</param>
    public static bool IsValid(string? text) =>
        text is { Length: 36 } && Guid.TryParseExact(text, "D", out var parsed) &&
        string.Equals(text, parsed.ToString("D"), StringComparison.OrdinalIgnoreCase);
}
