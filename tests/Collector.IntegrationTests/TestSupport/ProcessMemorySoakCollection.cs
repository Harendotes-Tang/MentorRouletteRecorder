namespace MentorRecorder.Collector.IntegrationTests;

// WorkingSet64 measures the whole test-host process, so concurrent tests must not allocate
// into the soak's working-set budget.
[CollectionDefinition("Process memory soak", DisableParallelization = true)]
public sealed class ProcessMemorySoakCollection;
