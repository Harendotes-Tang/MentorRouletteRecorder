using System.Diagnostics.CodeAnalysis;
using System.Text.Json;
using MentorRecorder.Collector.Protocol.Profiles;

namespace MentorRecorder.Collector.Update;

/// <summary>What reading a published metadata document produced.</summary>
/// <param name="Version">The version it names, or null when it was refused.</param>
/// <param name="Refusal">
/// Why the document was refused (<c>NOT_JSON</c>, which includes bytes that are not UTF-8 and a key
/// or string holding a lone surrogate escape; <c>NOT_AN_OBJECT</c>, <c>DUPLICATE_KEY</c>,
/// <c>MISSING:version</c>, <c>INVALID:version</c>, <c>INVALID:update_policy</c>), or null when it was read. Never repeats the
/// document's content.
/// </param>
/// <param name="Policy">Validated release targets, or null for legacy metadata and refusals.</param>
public sealed record UpdateMetadataReadResult(string? Version, string? Refusal, UpdatePolicy? Policy = null)
{
    /// <summary>True when the document was usable.</summary>
    public bool IsReadable => Refusal is null;

    internal static UpdateMetadataReadResult Refuse(string reason) => new(null, reason);
}

/// <summary>
/// Reads the common shape of <c>UPDATE-METADATA.json</c>, historical <c>BUILD-METADATA.json</c>
/// and cached release metadata. The transport additionally requires a policy on the dedicated channel.
///
/// The document is untrusted input from the network, so it is read the way the shared-calibration
/// index is: strict UTF-8 with a byte-order mark tolerated, a JSON object at the root, a stable
/// <c>version</c> and an optional complete <c>update_policy</c>. Other root keys are ignored.
/// Pure: no IO, no clock.
/// </summary>
public static class UpdateMetadata
{
    /// <summary>Layout a version must have before it is looked at further.</summary>
    public const string VersionPattern = UpdateVersion.StablePattern;

    private static readonly byte[] Utf8Bom = { 0xEF, 0xBB, 0xBF };

    private static readonly JsonDocumentOptions ParseOptions = new()
    {
        MaxDepth = 8,
        AllowTrailingCommas = false,
        CommentHandling = JsonCommentHandling.Disallow,
    };

    /// <summary>Reads a document. Never throws; every failure is a refusal on the result.</summary>
    /// <param name="utf8">The document's bytes, as downloaded.</param>
    public static UpdateMetadataReadResult Read(ReadOnlyMemory<byte> utf8)
    {
        if (utf8.Span.StartsWith(Utf8Bom))
        {
            utf8 = utf8[Utf8Bom.Length..];
        }

        if (!WellFormedJson.TryParse(utf8, ParseOptions, out var document))
        {
            return UpdateMetadataReadResult.Refuse("NOT_JSON");
        }

        using (document)
        {
            var root = document.RootElement;
            if (root.ValueKind != JsonValueKind.Object)
            {
                return UpdateMetadataReadResult.Refuse("NOT_AN_OBJECT");
            }

            if (HasDuplicateKey(root))
            {
                return UpdateMetadataReadResult.Refuse("DUPLICATE_KEY");
            }

            if (!root.TryGetProperty("version", out var version))
            {
                return UpdateMetadataReadResult.Refuse("MISSING:version");
            }

            var text = version.ValueKind == JsonValueKind.String ? version.GetString() : null;
            if (!IsVersion(text))
            {
                return UpdateMetadataReadResult.Refuse("INVALID:version");
            }

            if (!root.TryGetProperty("update_policy", out var targets))
            {
                return new UpdateMetadataReadResult(text, null);
            }

            return ReadPolicy(targets) is { } policy && policy.IsValidFor(text)
                ? new UpdateMetadataReadResult(text, null, policy)
                : UpdateMetadataReadResult.Refuse("INVALID:update_policy");
        }
    }

    private static UpdatePolicy? ReadPolicy(JsonElement targets)
    {
        if (targets.ValueKind != JsonValueKind.Object || HasDuplicateKey(targets))
        {
            return null;
        }

        try
        {
            return targets.Deserialize<UpdatePolicy>();
        }
        catch (JsonException)
        {
            return null;
        }
    }

    /// <summary>
    /// True when the version can be compared as a published stable release.
    /// </summary>
    /// <param name="text">Candidate version.</param>
    public static bool IsVersion([NotNullWhen(true)] string? text) =>
        text is not null && UpdateVersion.TryParse(text, out _);

    private static bool HasDuplicateKey(JsonElement root)
    {
        var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var property in root.EnumerateObject())
        {
            if (!seen.Add(property.Name))
            {
                return true;
            }
        }

        return false;
    }
}
