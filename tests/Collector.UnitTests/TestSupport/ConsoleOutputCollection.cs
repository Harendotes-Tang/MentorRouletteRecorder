namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Isolates process-wide state - console redirection, a changed <c>MR_DATA_DIR</c> and the <c>TMP</c>/<c>TEMP</c> an
/// elevated start points into its protected folder - from every other test collection.
/// </summary>
[CollectionDefinition(Name, DisableParallelization = true)]
public sealed class ConsoleOutputCollection
{
    public const string Name = "Collector console output";
}
