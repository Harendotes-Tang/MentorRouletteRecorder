namespace MentorRecorder.Collector.Capture;

/// <summary>The one exception filter the capture code shares (review 2026-12-14, maintainability H).</summary>
internal static class ExceptionFilter
{
    /// <summary>
    /// True for a failure the capture code may log or count and carry on from: anything but running out of memory.
    /// A stack overflow ends the process before any filter runs, so it needs no test of its own.
    /// </summary>
    /// <param name="error">The exception being caught.</param>
    internal static bool Recoverable(Exception error) => error is not OutOfMemoryException;
}
