namespace MentorRecorder.Collector.IntegrationTests;

/// <summary>
/// Marks every test class that starts a real <c>MentorRecorder.Collector.exe</c>.
///
/// The serving process claims the current user's pipe name and single-instance lease, both per
/// user rather than per database, so two such classes running at once would fight over them.
/// </summary>
[CollectionDefinition(Name, DisableParallelization = true)]
public sealed class CollectorProcessCollection : ICollectionFixture<CollectorProcessFixture>
{
    /// <summary>Name shared by every test class in this collection.</summary>
    public const string Name = "collector-process";
}
