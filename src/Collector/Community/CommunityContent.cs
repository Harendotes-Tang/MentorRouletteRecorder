using System.Globalization;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using MentorRecorder.Collector.Protocol.Profiles;

namespace MentorRecorder.Collector.Community;

internal static partial class CommunityContent
{
    internal const int MaxSnapshotBytes = 1_250_000;
    internal const int MaxEntries = 400;
    internal const int PageSize = 40;
    internal const int MaxBatch = 20;
    internal const int MaxLinks = 10;
    internal const int MaxSubmissionBytes = 30_000;
    private const int MaxMacroLines = 15;
    internal static readonly string[] Fields =
        ["schema_version", "id", "type", "content_id", "region", "language", "title", "body",
         "boss", "phase", "role", "tags", "game_version", "links", "source"];
    internal static readonly string[] PublishedFields =
        ["author", "license", "revision", "updated_at", "status", "issue"];

    internal static bool IsId(string value) => Guid.TryParseExact(value, "D", out var id)
        && id != Guid.Empty && id.ToString("D") == value;

    internal static JsonObject Draft(JsonObject data) =>
        new(Fields.Select(key => KeyValuePair.Create(key, data[key]?.DeepClone())));

    internal static void Validate(JsonObject item, bool published = false)
    {
        Validate(item, published, MaxMacroLines);
        RefuseNewCharacters(item, unchanged: null);
    }

    /// <summary>
    /// Checks a published entry with the rule it was published under: the characters
    /// <see cref="Refused"/> names were accepted until the publisher began refusing them, and an
    /// entry already published is not judged again by that later rule.
    /// </summary>
    internal static void ValidateAsPublished(JsonObject item) => Validate(item, published: true, MaxMacroLines);

    /// <summary>
    /// A local draft. The characters <see cref="Refused"/> names are refused only in fields whose
    /// value differs from <paramref name="stored"/> (the saved content of the same entry), so an
    /// entry saved or installed before they were refused can still be edited.
    /// </summary>
    internal static void ValidateLocalDraft(JsonObject item, JsonObject? stored = null)
    {
        Validate(item, published: false, maxMacroLines: int.MaxValue);
        RefuseNewCharacters(item, stored);
    }

    /// <summary>The first field holding a character <see cref="Refused"/> names, or null.</summary>
    internal static string? NewlyRefused(JsonObject item, JsonObject? unchanged = null) =>
        Fields.FirstOrDefault(key => !JsonNode.DeepEquals(unchanged?[key], item[key]) &&
            HasRefused(item[key], multiline: key == "body"));

    private static void RefuseNewCharacters(JsonObject item, JsonObject? unchanged)
    {
        if (NewlyRefused(item, unchanged) is { } key)
            throw new FormatException("invalid_" + key);
    }

    private static bool HasRefused(JsonNode? value, bool multiline) => value switch
    {
        JsonArray values => values.Any(node => HasRefused(node, multiline: false)),
        JsonValue text when text.TryGetValue<string>(out var str) => str.Any(c => Refused(c, multiline)),
        _ => false,
    };

    // Applies every rule except the characters Refused names in the free-text fields (title,
    // body, boss, phase, role, game_version, source, tags); the callers above add that rule.
    private static void Validate(JsonObject item, bool published, int maxMacroLines)
    {
        var keys = published ? Fields.Concat(PublishedFields) : Fields;
        if (item.Count != keys.Count() || !keys.All(item.ContainsKey) ||
            Integer(item, "schema_version") != 1 || !IsId(String(item, "id", 36)) ||
            String(item, "type", 8) is not ("reminder" or "macro") ||
            String(item, "region", 6) is not ("ALL" or "CN" or "TC" or "GLOBAL") ||
            String(item, "language", 7) is not ("zh-Hans" or "zh-Hant" or "en" or "ja") ||
            Integer(item, "content_id") is < 0 or > 65535)
            throw new FormatException("invalid_content");

        // A reminder's title is its body's first sentence (ReminderTitle), and its form has no title field: a body
        // that leaves none - nothing but zero-width or refused characters - is an empty body, not a missing title
        // (audit 2026-12-06, R1-2). Published entries keep the rule they were published under.
        if (!published && item["type"]!.GetValue<string>() == "reminder" && item["body"] is JsonValue reminder &&
            reminder.TryGetValue<string>(out var reminderBody) && ReminderTitle(reminderBody).Length == 0)
            throw new FormatException("empty_body");

        if (string.IsNullOrWhiteSpace(String(item, "title", 120, legacy: true)))
            throw new FormatException("invalid_title");
        foreach (var field in new[] { "boss", "phase", "role", "game_version" })
            String(item, field, 80, legacy: true);
        String(item, "source", 240, legacy: true);
        var id = item["id"]!.GetValue<string>();
        Values(item, "tags", 10, value => value.Length is > 0 and <= 40);
        Values(item, "links", MaxLinks, value => IsId(value) && value != id);

        var body = String(item, "body", 1600, multiline: true, legacy: true);
        if (string.IsNullOrWhiteSpace(body))
            throw new FormatException("empty_body");
        if (item["type"]!.GetValue<string>() == "macro" && MacroError(body, "macro", maxMacroLines) is { } error)
            throw new FormatException(error);

        if (!published)
            return;
        if (item["author"] is not JsonObject author || author.Count != 2 ||
            !Login().IsMatch(String(author, "login", 39)) || Integer64(author, "id") < 1 ||
            !IsLicense(String(item, "license", 20)) ||
            String(item, "status", 12) is not ("community" or "verified" or "outdated" or "withdrawn") ||
            Integer(item, "revision") < 1 || Integer(item, "issue") < 1 ||
            !DateTimeOffset.TryParseExact(String(item, "updated_at", 20), "yyyy-MM-dd'T'HH:mm:ss'Z'",
                CultureInfo.InvariantCulture, DateTimeStyles.AssumeUniversal, out _))
            throw new FormatException("invalid_publication");
    }

    internal static bool IsLicense(string value) => value is "CC-BY-4.0" or "CC-BY-SA-4.0";

    internal static string? MacroError(string body, string mode) => MacroError(body, mode, MaxMacroLines);

    private static string? MacroError(string body, string mode, int maxLines)
    {
        var lines = body.Replace("\r\n", "\n", StringComparison.Ordinal).Split('\n');
        if (body.Contains('\0') || lines.Any(line => line.Contains('\r')))
            return "invalid_body";
        if (mode == "chat" && (lines.Length != 1 || !ChatCommand().IsMatch(body)))
            return "single_chat_required";
        if (lines.Length > maxLines)
            return "macro_lines";
        // Conservative copy limits in UTF-8. They include the command and preserve full-width text.
        if (lines.Any(line => Encoding.UTF8.GetByteCount(line) > (mode == "chat" ? 500 : 180)))
            return mode == "chat" ? "chat_length" : "macro_length";
        return null;
    }

    internal static JsonObject ParseObject(byte[] bytes)
    {
        using var document = JsonDocument.Parse(bytes, new JsonDocumentOptions { MaxDepth = 12 });
        if (!WellFormedJson.IsReadable(document.RootElement))
            throw new JsonException("invalid_json");
        RejectDuplicateKeys(document.RootElement);
        return JsonNode.Parse(document.RootElement.GetRawText()) as JsonObject
            ?? throw new FormatException("invalid_json");
    }

    private static void RejectDuplicateKeys(JsonElement element)
    {
        if (element.ValueKind == JsonValueKind.Object)
        {
            var keys = new HashSet<string>(StringComparer.Ordinal);
            foreach (var property in element.EnumerateObject())
            {
                if (!keys.Add(property.Name))
                    throw new FormatException("duplicate_key");
                RejectDuplicateKeys(property.Value);
            }
        }
        else if (element.ValueKind == JsonValueKind.Array)
        {
            foreach (var child in element.EnumerateArray())
                RejectDuplicateKeys(child);
        }
    }

    // legacy: the text rule before the characters Refused names were refused (published content).
    internal static string String(JsonObject data, string key, int limit, bool multiline = false, bool legacy = false)
    {
        if (data[key] is not JsonValue value || !value.TryGetValue<string>(out var result) ||
            result.Length > limit || !ValidText(result, multiline, legacy))
            throw new FormatException("invalid_" + key);
        return result;
    }

    internal static int Integer(JsonObject data, string key) =>
        data[key] is JsonValue value && value.TryGetValue<int>(out var result)
            ? result : throw new FormatException("invalid_" + key);

    internal static long Integer64(JsonObject data, string key)
    {
        if (data[key] is JsonValue value)
        {
            if (value.TryGetValue<long>(out var result))
                return result;
            if (value.TryGetValue<int>(out var integer))
                return integer;
        }
        throw new FormatException("invalid_" + key);
    }

    internal static bool Boolean(JsonObject data, string key) =>
        data[key] is JsonValue value && value.TryGetValue<bool>(out var result)
            ? result : throw new FormatException("invalid_" + key);

    private static bool ValidText(string text, bool multiline, bool legacy = false)
    {
        var normalized = multiline ? text.Replace("\r\n", "\n", StringComparison.Ordinal) : text;
        return !normalized.Any(c => (char.IsControl(c) && !(multiline && c is '\n' or '\t')) ||
            (!legacy && Refused(c, multiline)));
    }

    // Bidirectional controls reorder what a reader sees and the line and paragraph separators
    // break a line the line rules do not count; single-line fields also refuse invisible
    // characters. The publisher refuses the same (tools/shared-calibration/community_publish.py,
    // tests/Fixtures/shared-calibration/community-text-vectors.json).
    private static bool Refused(char c, bool multiline) =>
        c is (>= '\u202a' and <= '\u202e') or (>= '\u2066' and <= '\u2069') or '\u2028' or '\u2029' ||
        (!multiline && c is (>= '\u200b' and <= '\u200d') or '\u2060' or '\ufeff');

    private static readonly char[] SentenceEnds = ['。', '！', '？', '；', '!', '?', ';'];

    /// <summary>
    /// A reminder's stored title: the first sentence of its body (docs/duty-community.md), derived as the Desktop
    /// derives it (DutyCommunityScope.js <c>reminderTitle</c>). The first line that keeps a character once each run
    /// of white space is one space and what no single-line field may hold is left out; up to its first 。！？；!?;
    /// (unless the line starts with one); at most 40 characters counted as whole code points, cut at the last ，,、
    /// among them (which is left out) when that is at least the ninth; spaces trimmed. Empty for a body with nothing
    /// visible.
    /// </summary>
    /// <param name="body">The reminder's body.</param>
    internal static string ReminderTitle(string body)
    {
        var line = string.Empty;
        for (var start = 0; start <= body.Length && line.Length == 0;)
        {
            var end = body.IndexOf('\n', start);
            var next = end < 0 ? body.Length + 1 : end + 1;
            // JavaScript's split(/\r?\n/): a carriage return right before the line feed belongs to it.
            if (end < 0) end = body.Length;
            else if (end > start && body[end - 1] == '\r') end--;
            line = VisibleLine(body[start..end]);
            start = next;
        }

        var stop = line.IndexOfAny(SentenceEnds);
        var sentence = stop > 0 ? line[..stop] : line;
        // Array.from: a surrogate pair is one character, a lone surrogate one as well.
        var characters = new List<string>(sentence.Length);
        for (var i = 0; i < sentence.Length;)
        {
            var width = char.IsHighSurrogate(sentence[i]) && i + 1 < sentence.Length &&
                char.IsLowSurrogate(sentence[i + 1]) ? 2 : 1;
            characters.Add(sentence.Substring(i, width));
            i += width;
        }
        if (characters.Count > 40)
        {
            var cut = characters.GetRange(0, 40);
            var comma = Math.Max(cut.LastIndexOf("，"), Math.Max(cut.LastIndexOf(","), cut.LastIndexOf("、")));
            characters = comma >= 8 ? cut.GetRange(0, comma) : cut;
        }
        return string.Concat(characters).Trim(' ');
    }

    // One line as the derivation reads it: each run of JavaScript white space (\s) one space, then every
    // character a single-line field refuses left out (DutyCommunityMatch.js withoutRefused), then trimmed.
    private static string VisibleLine(string line)
    {
        var visible = new StringBuilder(line.Length);
        var inSpace = false;
        foreach (var c in line)
        {
            var space = IsScriptWhiteSpace(c);
            if (space && !inSpace)
                visible.Append(' ');
            inSpace = space;
            if (!space && !char.IsControl(c) && !Refused(c, multiline: false))
                visible.Append(c);
        }
        return visible.ToString().Trim(' ');
    }

    // ECMAScript white space and line terminators: what \s and trim() match in the Desktop's script engine.
    private static bool IsScriptWhiteSpace(char c) =>
        c is '\t' or '\n' or '\v' or '\f' or '\r' or ' ' or (char)0x00A0 or (char)0x1680 or
            (>= (char)0x2000 and <= (char)0x200A) or (char)0x2028 or (char)0x2029 or (char)0x202F or
            (char)0x205F or (char)0x3000 or (char)0xFEFF;

    private static void Values(JsonObject data, string key, int max, Func<string, bool> validate)
    {
        if (data[key] is not JsonArray values || values.Count > max)
            throw new FormatException("invalid_" + key);
        var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var node in values)
        {
            // The characters Refused names are checked by the callers of Validate (HasRefused).
            if (node is not JsonValue value || !value.TryGetValue<string>(out var str) ||
                !ValidText(str, false, legacy: true) || !validate(str) || !seen.Add(str))
                throw new FormatException("invalid_" + key);
        }
    }

    [GeneratedRegex(@"\A[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,38})\z", RegexOptions.CultureInvariant)]
    private static partial Regex Login();

    [GeneratedRegex(@"\A/[pa][ \t]+\S", RegexOptions.CultureInvariant)]
    private static partial Regex ChatCommand();
}
