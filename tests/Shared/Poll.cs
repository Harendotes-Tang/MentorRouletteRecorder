using System.Diagnostics;

namespace MentorRecorder.Collector.Tests;

/// <summary>Waiting for something another thread makes true.</summary>
internal static class Poll
{
    /// <summary>
    /// Checks <paramref name="condition"/> every 10 ms until it holds; fails with <paramref name="what"/> once
    /// <paramref name="patience"/> (10 s by default) has passed without it.
    /// </summary>
    /// <param name="condition">What must become true.</param>
    /// <param name="what">The failure message.</param>
    /// <param name="patience">How long to wait.</param>
    public static async Task UntilAsync(Func<bool> condition, string what, TimeSpan? patience = null)
    {
        var limit = patience ?? TimeSpan.FromSeconds(10);
        var waited = Stopwatch.StartNew();
        while (!condition())
        {
            Assert.True(waited.Elapsed < limit, what);
            await Task.Delay(10);
        }
    }

    /// <summary>
    /// <see cref="UntilAsync"/> for a caller that has to stay on its own thread: the same 10 ms checks, the same
    /// monotonic deadline (10 s by default), and the same failure - never a silent return (review R4, L-B11).
    /// </summary>
    /// <param name="condition">What must become true.</param>
    /// <param name="what">The failure message.</param>
    /// <param name="patience">How long to wait.</param>
    public static void Until(Func<bool> condition, string what, TimeSpan? patience = null) =>
        Assert.True(Within(condition, patience ?? TimeSpan.FromSeconds(10)), what);

    /// <summary>
    /// Whether <paramref name="condition"/> holds within <paramref name="patience"/>: the same 10 ms checks on the same
    /// monotonic clock as <see cref="Until"/>, for a caller with its own answer to a timeout - a window in which
    /// something must not happen, or a soak that retries - instead of a failure.
    /// </summary>
    /// <param name="condition">What is waited for.</param>
    /// <param name="patience">How long to wait.</param>
    public static bool Within(Func<bool> condition, TimeSpan patience)
    {
        var waited = Stopwatch.StartNew();
        while (!condition())
        {
            if (waited.Elapsed >= patience)
            {
                return false;
            }

            Thread.Sleep(10);
        }

        return true;
    }
}
