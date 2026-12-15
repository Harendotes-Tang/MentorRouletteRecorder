using System.Text.Json;
using MentorRecorder.Collector.Update;

namespace MentorRecorder.Collector.Tests;

/// <summary>The policy-aware attachment of an ordinary, universal stable release.</summary>
internal static class UpdateMetadataFixture
{
    internal static string Universal(string version) => JsonSerializer.Serialize(new
    {
        version,
        update_policy = new UpdatePolicy(version, version, version, version, null),
    });
}
