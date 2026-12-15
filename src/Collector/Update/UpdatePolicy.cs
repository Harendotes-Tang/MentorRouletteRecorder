using System.Text.Json.Serialization;
using MentorRecorder.Collector.Domain;

namespace MentorRecorder.Collector.Update;

/// <summary>Stable release targets published together. Validate against the release before selecting a target.</summary>
[JsonUnmappedMemberHandling(JsonUnmappedMemberHandling.Disallow)]
public sealed record UpdatePolicy(
    [property: JsonRequired, JsonPropertyName("all")] string All,
    [property: JsonRequired, JsonPropertyName("CN")] string Cn,
    [property: JsonRequired, JsonPropertyName("TC")] string Tc,
    [property: JsonRequired, JsonPropertyName("GLOBAL")] string Global,
    [property: JsonRequired, JsonPropertyName("security"), JsonIgnore(Condition = JsonIgnoreCondition.Never)] string? Security)
{
    /// <summary>Each regional target includes the universal baseline, which includes the last security fix.</summary>
    public bool IsValidFor(string version)
    {
        if (!UpdateVersion.TryParse(version, out var latest) || !UpdateVersion.TryParse(All, out var baseline))
        {
            return false;
        }

        bool IsTarget(string target) =>
            UpdateVersion.TryParse(target, out var parsed) &&
            UpdateVersion.Compare(parsed, baseline) >= 0 && UpdateVersion.Compare(parsed, latest) <= 0;

        return (Cn == version || Tc == version || Global == version) &&
            IsTarget(Cn) && IsTarget(Tc) && IsTarget(Global) &&
            (Security is null || (UpdateVersion.TryParse(Security, out var fix) && UpdateVersion.Compare(fix, baseline) <= 0));
    }

    /// <summary>Chooses the newest applicable target, falling back to the universal release for unknown or empty regions.</summary>
    public string Select(IReadOnlySet<Region> regions)
    {
        var selected = All;
        UpdateVersion.TryParse(All, out var highest);
        foreach (var region in regions)
        {
            var target = region switch
            {
                Region.Cn => Cn,
                Region.Tc => Tc,
                Region.Global => Global,
                _ => null,
            };
            if (target is not null && UpdateVersion.TryParse(target, out var candidate) && UpdateVersion.IsNewer(candidate, highest))
            {
                selected = target;
                highest = candidate;
            }
        }

        return selected;
    }
}
