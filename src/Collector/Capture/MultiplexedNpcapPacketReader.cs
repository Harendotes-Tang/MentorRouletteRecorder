using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;

namespace MentorRecorder.Collector.Capture;

/// <summary>
/// Owns at most eight native readers and polls each once without blocking. The caller still
/// owns one read worker and one shared ingress budget; native resources remain owned until a
/// successful close so failed cleanup can be retried safely.
///
/// Automatic startup tries the preferred binding first and keeps opening candidates after a
/// cleanly released open failure, except when Npcap does not list the preferred binding at all:
/// that refusal is rethrown so the caller retries the same card. The first successful binding
/// is the primary reader. A later
/// read failure ends capture only on that reader or on a path that carried the game
/// (<see cref="TreatAsRequired"/>). Optional paths can close independently, with loss and
/// coverage reported per path. An automatic session can take further paths while it runs
/// (<see cref="Extend"/>); the path lists change under one lock, and the reader thread only reads
/// the published poller array.
/// </summary>
internal sealed class MultiplexedNpcapPacketReader : INpcapPacketReader
{
    private sealed record Entry(CaptureInterfaceBinding Binding, INpcapPacketReader Reader);

    private readonly object _paths = new();
    private CapturePathPlan _plan;
    private bool _disposed;
    private readonly string? _preferredId;
    private readonly Func<CaptureInterfaceBinding, INpcapPacketReader> _factory;
    private readonly NpcapPacketReceiver _guarded;
    private readonly List<Entry> _owned = new();
    private readonly List<Entry> _active = new();
    private Entry[] _pollers = Array.Empty<Entry>();
    private (CaptureInterfaceBinding Binding, long Dropped)[] _closed = Array.Empty<(CaptureInterfaceBinding, long)>();
    private CapturePathStatus _status = CapturePathStatus.Unmeasured;
    private CaptureInterfaceBinding? _primary;
    private Func<CaptureInterfaceBinding, bool>? _essential;
    private NpcapPacketReceiver? _receive;
    private bool _receiving, _openAttempted;
    private int _next, _failures;

    internal MultiplexedNpcapPacketReader(CaptureStartOptions options,
        Func<CaptureInterfaceBinding, INpcapPacketReader>? factory = null)
    {
        _plan = CapturePathPlan.FromOptions(options);
        _preferredId = options.AdapterId;
        _factory = factory ?? (binding => new NpcapPacketReader(options, binding));
        _guarded = Receive;
    }

    public CapturePathStatus PathStatus => Volatile.Read(ref _status);

    /// <summary>
    /// Makes the paths <paramref name="essential"/> selects as essential as the selected one: their
    /// read failure ends the capture instead of closing them. The monitor passes "carried one of the
    /// game's connections": a closed path that carried the game would leave it unreadable while the
    /// running plan still looks intact (re-review 2026-11-03, RV1-1). Asked only when a path fails.
    /// </summary>
    /// <param name="essential">Selects the paths whose failure must end the capture.</param>
    internal void TreatAsRequired(Func<CaptureInterfaceBinding, bool> essential) =>
        Volatile.Write(ref _essential, essential ?? throw new ArgumentNullException(nameof(essential)));

    public long DroppedPackets => DroppedPacketsOn(static _ => true);

    public long DroppedPacketsOn(Func<CaptureInterfaceBinding, bool> include)
    {
        ArgumentNullException.ThrowIfNull(include);
        // Read in the opposite order to Close's writes: a path being closed right now is then
        // counted twice for an instant, never left out of the loss reading.
        var pollers = Volatile.Read(ref _pollers);
        var closed = Volatile.Read(ref _closed);
        long closedDrops = 0, activeDrops = 0;
        foreach (var path in closed)
            if (include(path.Binding)) closedDrops = checked(closedDrops + path.Dropped);
        foreach (var entry in pollers)
            if (include(entry.Binding)) activeDrops = checked(activeDrops + entry.Reader.DroppedPackets);
        return closedDrops + activeDrops;
    }

    public void Open()
    {
        if (_openAttempted || _owned.Count != 0) throw new InvalidOperationException("捕获路径已准备或尚未释放。");
        if (_plan.Bindings.Count is < 1 or > CapturePathPlan.MaxInterfaces)
            throw new InvalidOperationException("捕获路径候选数量超出限制。");
        var identities = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var binding in _plan.Bindings)
        {
            NpcapPacketReader.ValidateBinding(binding);
            if (!identities.Add(CapturePathPlan.NormalizeIdentity(binding.AdapterId)))
                throw new InvalidOperationException("捕获路径含重复网卡。");
        }
        var preferred = _plan.Bindings.FirstOrDefault(binding => string.IsNullOrWhiteSpace(_preferredId)
            ? ReferenceEquals(binding, _plan.Bindings[0])
            : string.Equals(CapturePathPlan.NormalizeIdentity(binding.AdapterId),
                CapturePathPlan.NormalizeIdentity(_preferredId), StringComparison.OrdinalIgnoreCase));
        if (preferred is null) throw new InvalidOperationException("捕获路径未保留所选网卡。");

        _openAttempted = true;
        Exception? firstOpenError = null;
        foreach (var binding in new[] { preferred }.Concat(
            _plan.Bindings.Where(b => _plan.Automatic && !ReferenceEquals(b, preferred))))
        {
            Entry? entry = null;
            try
            {
                entry = new Entry(binding, _factory(binding));
                _owned.Add(entry); // Own it before Open: a partial open may already hold a native handle.
                entry.Reader.Open();
                _primary ??= binding;
                _active.Add(entry);
                Volatile.Write(ref _pollers, _active.ToArray());
            }
            catch (Exception openError)
            {
                _failures++;
                Exception? cleanupError = null;
                if (entry is not null)
                {
                    try { entry.Reader.Dispose(); _owned.Remove(entry); }
                    catch (Exception error) { cleanupError = error; }
                }
                UpdateStatus();
                if (cleanupError is not null)
                    throw new AggregateException("捕获路径启动失败且资源尚未释放，保留供重试。", openError, cleanupError);
                if (!_plan.Automatic || openError is OutOfMemoryException or StackOverflowException) throw;
                // The selected card missing from Npcap's device list is not a card that failed to
                // open: Npcap usually lists it a moment later (a 加速器 or VPN card that just came
                // up), or never (PPPoE, a card Npcap is not bound to). Either way the refusal goes
                // back to the controller, whose follow poll retries within a second, and the player
                // is told the card is missing; opening another card instead would hide both
                // (audit 2026-12-02, A1-1).
                if (ReferenceEquals(binding, preferred) && NpcapPacketReader.IsAdapterListChanged(openError)) throw;
                firstOpenError ??= openError;
                continue;
            }
            UpdateStatus();
        }

        if (_primary is null)
            throw new CollectorException(ErrorCodes.BadRequest, CollectorTexts.CaptureStartAdapterCandidatesUnavailable(),
                field: "adapter_id", retryable: true, inner: firstOpenError);
    }

    /// <summary>
    /// Starts reading <paramref name="added"/> beside the paths this session already reads. Nothing
    /// already read is closed or reopened, so every stream being reassembled and decoded keeps its
    /// state: an accelerator or VPN card that comes up mid-session joins the session instead of
    /// replacing it, which could never read the game's open connections again (owner 2026-12-03).
    /// A card Npcap does not list yet is left out of the plan, so the next inspection offers it
    /// again; any other open failure stays planned, as a closed path, like one at startup.
    /// Called by the controller, never on the reader thread.
    /// </summary>
    /// <param name="added">Non-loopback paths not yet in the plan.</param>
    /// <param name="admit">Told the paths once they are accepted and before any of them opens.</param>
    /// <returns>The paths now planned (possibly none), or null when this reader cannot take them.</returns>
    internal IReadOnlyList<CaptureInterfaceBinding>? Extend(IReadOnlyList<CaptureInterfaceBinding> added,
        Action<IReadOnlyList<CaptureInterfaceBinding>>? admit = null)
    {
        ArgumentNullException.ThrowIfNull(added);
        lock (_paths)
        {
            if (_disposed || _primary is null || !_plan.Automatic || added.Count == 0 ||
                _plan.Bindings.Count + added.Count > CapturePathPlan.MaxInterfaces) return null;
            var identities = _plan.Bindings.Select(binding => CapturePathPlan.NormalizeIdentity(binding.AdapterId))
                .ToHashSet(StringComparer.OrdinalIgnoreCase);
            foreach (var binding in added)
            {
                // The loopback range is admitted by the reassembler only when planned at startup.
                if (binding.IsLoopback || !identities.Add(CapturePathPlan.NormalizeIdentity(binding.AdapterId)))
                    return null;
                try { NpcapPacketReader.ValidateBinding(binding); }
                catch (InvalidOperationException) { return null; }
            }
        }

        admit?.Invoke(added);
        var planned = new List<CaptureInterfaceBinding>();
        foreach (var binding in added)
        {
            var entry = TryOpenAdded(binding, out var listed);
            if (entry is null && !listed) continue;
            lock (_paths)
            {
                if (_disposed)
                {
                    if (entry is not null) Release(entry);
                    continue;
                }
                _plan = _plan with { Bindings = _plan.Bindings.Append(binding).ToArray() };
                if (entry is null)
                {
                    _failures++;
                }
                else
                {
                    _active.Add(entry);
                    Volatile.Write(ref _pollers, _active.ToArray());
                }
                UpdateStatus();
            }
            planned.Add(binding);
        }
        return planned;
    }

    /// <summary>Opens one added path; null when it did not open, with whether Npcap listed it at all.</summary>
    private Entry? TryOpenAdded(CaptureInterfaceBinding binding, out bool listed)
    {
        listed = true;
        Entry? entry = null;
        try
        {
            entry = new Entry(binding, _factory(binding));
            lock (_paths) _owned.Add(entry); // Own it before Open: a partial open may already hold a native handle.
            entry.Reader.Open();
            return entry;
        }
        catch (Exception error) when (error is not OutOfMemoryException and not StackOverflowException)
        {
            listed = !NpcapPacketReader.IsAdapterListChanged(error);
            if (entry is not null) Release(entry);
            return null;
        }
    }

    /// <summary>Releases a path's reader; one that cannot be released now stays owned for <see cref="Dispose"/>.</summary>
    private void Release(Entry entry)
    {
        try
        {
            entry.Reader.Dispose();
            lock (_paths) _owned.Remove(entry);
        }
        catch (Exception error) when (error is not OutOfMemoryException and not StackOverflowException)
        {
            // Retained in _owned: the capture's own release retries it.
        }
    }

    // Planned and not being read: everything in the plan that has no open reader. An interface
    // still waiting to be opened is listed for that instant too; the controller reads the status
    // of a running capture, after Open has returned.
    private void UpdateStatus()
    {
        lock (_paths)
        {
            Volatile.Write(ref _status, new CapturePathStatus(
                _plan.Bindings.Count, _active.Count, _failures, _plan.CandidateLimitReached,
                _active.Any(entry => entry.Binding.IsLoopback),
                _plan.Bindings.Where(binding => !_active.Any(entry => ReferenceEquals(entry.Binding, binding)))
                    .Select(binding => CapturePathPlan.NormalizeIdentity(binding.AdapterId)).ToArray()));
        }
    }

    public bool Read(NpcapPacketReceiver receive)
    {
        var pollers = Volatile.Read(ref _pollers);
        if (pollers.Length == 0) throw new InvalidOperationException("Npcap 未打开。");
        var received = false;
        // Rotate the starting device so a busy first interface never starves the others.
        var first = _next++ % pollers.Length;
        if (_next == int.MaxValue) _next = 0;
        _receive = receive;
        for (var i = 0; i < pollers.Length; i++)
        {
            var entry = pollers[(first + i) % pollers.Length];
            if (ReferenceEquals(entry.Binding, _primary))
            {
                received |= entry.Reader.Read(receive);
                continue;
            }

            _receiving = false;
            try
            {
                received |= entry.Reader.Read(_guarded);
            }
            // A failure inside the receiver is the reassembler's, not this path's: it still ends
            // the capture, as it always did. So does the failure of a path that carried the game.
            catch (Exception error) when (!_receiving && !IsEssential(entry.Binding) &&
                error is not OutOfMemoryException and not StackOverflowException)
            {
                Close(entry);
            }
        }
        return received;
    }

    private bool IsEssential(CaptureInterfaceBinding binding) =>
        Volatile.Read(ref _essential) is { } essential && essential(binding);

    /// <summary>Hands a packet on, remembering whether a failure came from the receiver rather than the path.</summary>
    private void Receive(ReadOnlySpan<byte> packet, int linkType)
    {
        _receiving = true;
        _receive!(packet, linkType);
        _receiving = false;
    }

    /// <summary>
    /// Leaves out an optional path that failed while reading. Its loss so far is kept; its native
    /// resources stay owned for <see cref="Dispose"/> to retry when they cannot be released now.
    /// Runs on the one reader thread; <see cref="Extend"/> changes the path lists from the controller,
    /// so both do it under the same lock.
    /// </summary>
    private void Close(Entry entry)
    {
        long dropped;
        try { dropped = entry.Reader.DroppedPackets; }
        catch (Exception error) when (error is not OutOfMemoryException and not StackOverflowException) { dropped = 0; }
        lock (_paths)
        {
            Volatile.Write(ref _closed, _closed.Append((entry.Binding, dropped)).ToArray());
            _active.Remove(entry);
            Volatile.Write(ref _pollers, _active.ToArray());
            _failures++;
            UpdateStatus();
        }
        Release(entry);
    }

    /// <remarks>Callers serialize this with <see cref="Extend"/>; both run outside the reader thread.</remarks>
    public void Dispose()
    {
        List<Exception>? failures = null;
        Entry[] owned;
        lock (_paths)
        {
            _disposed = true;
            owned = _owned.ToArray();
        }
        foreach (var entry in owned)
        {
            try
            {
                entry.Reader.Dispose();
                lock (_paths)
                {
                    _owned.Remove(entry);
                    _active.Remove(entry);
                    Volatile.Write(ref _pollers, _active.ToArray());
                }
            }
            catch (Exception error) { (failures ??= new()).Add(error); }
        }
        if (_openAttempted) UpdateStatus();
        if (failures is not null) throw new AggregateException("部分捕获路径资源尚未释放，保留供重试。", failures);
    }
}
