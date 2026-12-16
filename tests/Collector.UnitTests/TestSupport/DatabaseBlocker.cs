using MentorRecorder.Collector.Storage;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Holds the database's write gate until disposed; IpcImportAdmissionTests, PipeDeferredResponseBoundsTests,
/// LivePipelineDatabaseWaitTests and CharacterIdentificationTests use it. <see cref="GivingWay"/> holds it the way a
/// staged batch, a purge or an import does: it gives way to a live-capture wait (SqliteDatabase.YieldToLiveCapture).
/// </summary>
internal sealed class DatabaseBlocker : IAsyncDisposable
{
    /// <summary>How long a holder that gives way holds the gate when nothing makes it give way.</summary>
    public static readonly TimeSpan GivingWayHold = TimeSpan.FromSeconds(10);

    private readonly ManualResetEventSlim _release = new();
    private readonly Task _holding;
    private readonly TaskCompletionSource _entered = new(TaskCreationOptions.RunContinuationsAsynchronously);

    public DatabaseBlocker(SqliteDatabase database) : this(database, givesWay: false)
    {
    }

    private DatabaseBlocker(SqliteDatabase database, bool givesWay) => _holding = Task.Factory.StartNew(() => database.Read(_ =>
    {
        _entered.TrySetResult();
        if (!givesWay)
        {
            // Must outlive every bounded wait of its users (90 s): under the full gate the thread pool is
            // shared with the Soak suites and a reply can take tens of seconds to be scheduled.
            if (!_release.Wait(TimeSpan.FromSeconds(300))) throw new TimeoutException("Test database holder was not released.");
            return 0;
        }

        // Between steps, as a long unit of work does: it is refused with ERR_DB_BUSY once a live-capture
        // wait has waited long enough, and lets go by itself after GivingWayHold.
        var held = System.Diagnostics.Stopwatch.StartNew();
        while (held.Elapsed < GivingWayHold && !_release.Wait(5))
        {
            database.YieldToLiveCapture();
        }

        return 0;
    }), CancellationToken.None, TaskCreationOptions.LongRunning, TaskScheduler.Default);

    /// <summary>A holder that gives way to live capture, like a long batch, purge or import.</summary>
    public static DatabaseBlocker GivingWay(SqliteDatabase database) => new(database, givesWay: true);

    public Task Entered => _entered.Task;

    public bool Finished => _holding.IsCompleted;

    /// <summary>
    /// The holder gave way to a live-capture wait: refused as a long batch is, retryable. Read only once the holder has
    /// ended (after <see cref="DisposeAsync"/>): the gate is let go before the refusal reaches the holder's task, so an
    /// earlier read could see neither outcome yet (review R4, L-E4).
    /// </summary>
    public bool GaveWay => _holding.IsCompleted
        ? _holding.Exception?.InnerException is CollectorException
        {
            Code: ErrorCodes.DbBusy, Text.Key: "history.batch.yielded_to_recording",
        }
        : throw new InvalidOperationException("GaveWay is read before the holder ended; dispose the holder first.");

    public async ValueTask DisposeAsync()
    {
        _release.Set();
        try
        {
            await _holding;
        }
        catch (CollectorException) when (GaveWay)
        {
            // Giving way is what such a holder does; GaveWay says so.
        }

        _release.Dispose();
    }
}
