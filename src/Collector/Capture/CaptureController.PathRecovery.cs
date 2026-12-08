using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;

namespace MentorRecorder.Collector.Capture;

public sealed partial class CaptureController
{
    private readonly PathRecovery _pathRecovery = new();
    private IDisposable? _networkChangeSubscription;
    private long _networkChangeRevision;
    private CapturePathPlan? _lastDiscoveredPlan;
    private CaptureRun? _recoveryRun;
    private long _recoveryIpcBaseline;
    private bool _replacementStartPending;
    private bool _knownPathsUnavailable;
    private bool _pathReopenPending;
    private long _recoveryCancellation;
    private CaptureRun? _carrierWatchRun;
    private string[] _carriersSeen = Array.Empty<string>();
    private long _closedCarrierSince = -1;
    private long _closedCarrierIpcBaseline;

    private void SubscribeToNetworkChanges()
    {
        if (!_services.EnableFollowTimer && _services.SubscribeNetworkChanges is null) return;
        try
        {
            Action invalidate = () => Interlocked.Increment(ref _networkChangeRevision);
            _networkChangeSubscription = _services.SubscribeNetworkChanges is { } subscribe
                ? subscribe(invalidate) : new NetworkChangeSubscription(invalidate);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            // Listening is an optimization. Periodic rediscovery still works; no native
            // exception, adapter identity or address belongs in this diagnostic event.
            _services.Logger.Write(Diagnostics.LogLevel.Warn, "capture", "network_notifications_unavailable");
        }
    }

    /// <summary>
    /// 「重新检测网卡」 (owner 2026-12-03: the button used to only list the cards again). The paths are
    /// inspected soon, as after a network change (a changed plan is followed by the ordinary rules).
    /// A running automatic session whose recovery ran out while a planned card is still unopened gets
    /// a fresh budget, so that card is retried, under the global replacement throttle. A recovery
    /// with no unopened card is left as it is: re-arming it would only replace "log in again" with
    /// "searching" for two minutes, retrying nothing. An idle capture waiting out a back-off tries to
    /// start at the next poll. Nothing is torn down here, and an adapter the player chose is left as
    /// chosen.
    /// </summary>
    public void RescanNetworkPaths()
    {
        Interlocked.Increment(ref _networkChangeRevision);
        ICaptureSource? source;
        lock (_gate) source = _source;
        var unopened = ReadPathStatus(source).OpenFailures > 0;
        lock (_gate)
        {
            if (_disposed) return;
            if (_state == CaptureControllerState.Idle)
            {
                _followRetryAtMs = -1;
                _adapterMissingStarts = 0;
                if (_pathRecovery.State == PathRecoveryState.Failed) ResetPathRecovery();
                return;
            }

            if (_state != CaptureControllerState.Running || _run is not { AdapterWasExplicit: false } run ||
                !ReferenceEquals(source, _source) || !unopened || _pathRecovery.State != PathRecoveryState.Failed) return;
            _pathRecovery.Begin(ProcessUptimeMs, newPath: true);
            _recoveryRun = run;
            _recoveryIpcBaseline = run.IpcMessagesDecoded;
        }
    }

    /// <summary>Called only with the state gate; keeps the global replacement throttle intact.</summary>
    private void ResetPathRecovery()
    {
        _pathRecovery.Reset(ProcessUptimeMs, Interlocked.Read(ref _networkChangeRevision));
        _lastDiscoveredPlan = null;
        _recoveryRun = null;
        _recoveryIpcBaseline = 0;
        _replacementStartPending = false;
        _knownPathsUnavailable = false;
        _pathReopenPending = false;
        _recoveryCancellation++;
        _carrierWatchRun = null;
    }

    /// <summary>
    /// Audit 2026-11-26, A1-1. True when an interface whose reader is closed began to carry the game
    /// at an earlier inspection, while this session was running, and no IPC has been decoded since,
    /// for at least the liveness grace: the game's own traffic then runs over that interface,
    /// whatever other connection of the game process stayed on an interface that is read. IPC
    /// decoded after the change proves a read interface still carries it, and the case is closed.
    /// "Began to carry" is measured against every carrier seen in this session (a union that only
    /// grows), not against the previous inspection, and an inspection whose connection table could
    /// not be read changes nothing: a closed interface that carried the game when this session was
    /// first inspected keeps the protection of audit 2026-11-20, A1-1, for the whole session however
    /// often the game's connection to it comes and goes (re-review 2026-11-26, RA-1). Once a gain is
    /// being watched, an inspection in which the interface carries nothing does not end the watch;
    /// only decoded IPC does. Called with the state gate held.
    /// </summary>
    /// <param name="run">The running session.</param>
    /// <param name="carriers">
    /// Normalised identities of the interfaces carrying the game; null when discovery failed or the
    /// connection table could not be read.
    /// </param>
    /// <param name="closedCarriers">Those of them whose reader is closed.</param>
    /// <param name="now">Process uptime, in milliseconds.</param>
    private bool GameMovedOntoClosedCarrier(
        CaptureRun run, string[]? carriers, IReadOnlyCollection<string> closedCarriers, long now)
    {
        if (carriers is null) return false;
        if (!ReferenceEquals(_carrierWatchRun, run))
        {
            _carrierWatchRun = run;
            _carriersSeen = carriers;
            _closedCarrierSince = -1;
            return false;
        }

        var gained = closedCarriers.Any(identity =>
            !_carriersSeen.Contains(identity, StringComparer.OrdinalIgnoreCase));
        _carriersSeen = _carriersSeen.Union(carriers, StringComparer.OrdinalIgnoreCase).ToArray();
        if (gained)
        {
            _closedCarrierSince = now;
            _closedCarrierIpcBaseline = run.IpcMessagesDecoded;
            return false;
        }

        if (_closedCarrierSince < 0) return false;
        if (run.IpcMessagesDecoded > _closedCarrierIpcBaseline)
        {
            _closedCarrierSince = -1;
            return false;
        }

        return closedCarriers.Count != 0 &&
            now - _closedCarrierSince >= (long)LivenessGrace.TotalMilliseconds;
    }

    private void BindPathRecovery(CaptureRun run)
    {
        if (run.AdapterWasExplicit) ResetPathRecovery();
        if (_lastDiscoveredPlan is null)
        {
            _lastDiscoveredPlan = run.PathPlan;
            _pathRecovery.Reset(ProcessUptimeMs, Interlocked.Read(ref _networkChangeRevision));
        }
        _recoveryRun = run;
        _knownPathsUnavailable = false;
        _pathReopenPending = false;
        // A synchronous Start callback may already have decoded IPC. It counts as new
        // recovery evidence, so the new session starts from a zero baseline.
        _recoveryIpcBaseline = 0;
        CompletePathRecoveryIfReadable(run);
    }

    private bool CompletePathRecoveryIfReadable(CaptureRun run)
    {
        if (_state != CaptureControllerState.Running || _replacementStartPending ||
            _knownPathsUnavailable || _pathReopenPending ||
            _pathRecovery.State == PathRecoveryState.None || !ReferenceEquals(run, _recoveryRun) ||
            run.IpcMessagesDecoded <= _recoveryIpcBaseline) return false;
        // Data on an older, still-covered path cannot satisfy a pending expansion. Keep
        // its desired plan until the global replacement throttle permits applying it.
        if (_lastDiscoveredPlan is { } desired && !SamePaths(run.PathPlan, desired)) return false;
        _pathRecovery.Succeeded(ProcessUptimeMs, Interlocked.Read(ref _networkChangeRevision));
        return true;
    }

    /// <summary>
    /// Reads host facts outside both controller gates, then validates the same game and run under
    /// the lifecycle gate before replacing anything. Unchanged plans keep their compression prefix.
    /// </summary>
    private void RediscoverNetworkPaths()
    {
        if (!FollowGameEnabled) return;
        CaptureRun run;
        ICaptureSource? source;
        long generation;
        var now = ProcessUptimeMs;
        lock (_gate)
        {
            if (_disposed || _state != CaptureControllerState.Running ||
                _run is not { AdapterWasExplicit: false } active) return;
            run = active;
            source = _source;
            generation = _generation;
            CompletePathRecoveryIfReadable(run);
            // A session running without its selected card (it could not be opened, and another
            // candidate was) is inspected on every follow tick rather than every discovery interval:
            // the game's first connection over that card (the lobby) is seen within a second, and the
            // replacement that retries the card is listening before the next one (the zone, after
            // character select) opens, instead of up to fifteen seconds later (audit 2026-12-02, A1-1).
            // The web connections the client holds at the title screen are not that first connection:
            // carriers are decided by the game's own traffic (audit 2026-12-06, A1-1).
            if (!_pathRecovery.ShouldInspect(now, Interlocked.Read(ref _networkChangeRevision)) &&
                !run.SelectedAdapterClosed) return;
            _pathRecovery.Inspected(now);
        }

        var game = DetectGame(force: true);
        if (!run.Observes(game)) return;
        CapturePathPlan? next = null;
        var inventoryKnown = false;
        var pathsUnavailable = false;
        var gamePathsIntact = false;
        // Every interface that carries the game has its reader closed (it never opened, or was
        // closed after a read failure while nothing of the game ran over it): planned exactly as
        // before, and nothing of the game is read any more (audit 2026-11-10, A1-1). A closed
        // reader on one carrier while another carrier is read does not count: the game's traffic
        // is still read, and a replacement could never read its open connections again
        // (audit 2026-11-20, A1-1).
        var carrierUnread = false;
        // The interfaces carrying the game now, and those of them whose reader is closed; null when
        // discovery failed or the connection table could not be read (re-review 2026-11-26, RA-1).
        // Web connections aside (IsGameCarrier), the table cannot say which carrier holds the game's
        // data, so whether a closed one does is decided from decoded IPC (audit 2026-11-26, A1-1).
        string[]? carrierIds = null;
        var closedCarrierIds = Array.Empty<string>();
        // The game holds no connection that can carry its own traffic: the title screen, where only
        // the web connections of components inside the client exist (audit 2026-12-06, A1-1).
        var titleScreen = false;
        var pathStatus = ReadPathStatus(source);
        try
        {
            var adapters = _services.Adapters.List(game.ProcessId, ReadSettingString(AdapterSetting),
                out inventoryKnown);
            // Missing addresses can mean an individual IP-properties query failed. Only
            // an absent or down interface confirms that an old reader lost its binding.
            pathsUnavailable = inventoryKnown && AllBindingsUnavailable(run.PathPlan, adapters);
            var selected = adapters.FirstOrDefault(a => a.Recommended && CapturePathPlan.IsUsable(a))
                ?? adapters.FirstOrDefault(a => a.Id == run.OpenedAdapter?.Id && CapturePathPlan.IsUsable(a));
            if (selected is not null) next = CapturePathPlan.Create(adapters, selected, automatic: true);
            // No interface carries the game: the title screen, or an IPv4 connection table that
            // cannot be read, which only the table itself can tell apart (re-review 2026-11-03,
            // RV1-4). An IPv6 table that cannot be read is not consulted; capture reads IPv4 only.
            var carriers = adapters.Where(IsGameCarrier).ToArray();
            bool? holdsGameTraffic = carriers.Length != 0 ? true
                : game.ProcessId is { } processId ? _services.Adapters.GameHoldsConnections(processId) : null;
            var carriersUnknown = holdsGameTraffic is null && game.ProcessId is not null;
            titleScreen = holdsGameTraffic == false;
            var closed = pathStatus.ClosedInterfaces ?? Array.Empty<string>();
            carrierUnread = closed.Count != 0 && carriers.Length != 0 && carriers.All(adapter =>
                closed.Contains(CapturePathPlan.NormalizeIdentity(adapter.Id), StringComparer.OrdinalIgnoreCase));
            gamePathsIntact = next is not null && !carrierUnread &&
                GamePathsIntact(run.PathPlan, next, adapters, carriersUnknown, closed);
            carrierIds = carriersUnknown ? null
                : carriers.Select(adapter => CapturePathPlan.NormalizeIdentity(adapter.Id)).ToArray();
            closedCarrierIds = (carrierIds ?? Array.Empty<string>())
                .Where(identity => closed.Contains(identity, StringComparer.OrdinalIgnoreCase)).ToArray();
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            // Failed discovery is unknown, never an empty topology that tears down a reader.
        }

        lock (_lifecycleGate)
        {
            if (_disposed || !run.Observes(DetectGame(force: true))) return;
            if (TryExtendRunningPaths(run, source, generation, next, carrierIds, closedCarrierIds, carrierUnread,
                    titleScreen)) return;
            // Read before the state gate, like every pipeline callback (see CandidateStatus).
            var runUnderWay = SafeRunUnderWay();
            bool quietly;
            lock (_gate)
            {
                if (_state != CaptureControllerState.Running || generation != _generation ||
                    !ReferenceEquals(run, _run) || !FollowGameEnabled) return;
                now = ProcessUptimeMs;
                if (GameMovedOntoClosedCarrier(run, carrierIds, closedCarrierIds, now))
                {
                    carrierUnread = true;
                    gamePathsIntact = false;
                }

                var changed = next is not null && !SamePaths(run.PathPlan, next);
                var newlyDiscovered = next is not null && !SamePaths(_lastDiscoveredPlan, next);
                var pathsLost = inventoryKnown && pathsUnavailable && !_knownPathsUnavailable;
                var pathsReturned = inventoryKnown && !pathsUnavailable && next is not null &&
                    _knownPathsUnavailable;

                // A session that reads the game keeps its reader: a replacement can never read the
                // game's open connections again, and would close the run in flight as stopped. It
                // keeps it while the interfaces carrying the game are planned exactly as before,
                // whatever unrelated interface comes, goes or flaps, and while a run is matched, in
                // its duty or a queue request is parked, however the paths changed; the next
                // inspection decides again (audit 2026-11-03, A1-1).
                var gamePathKept = gamePathsIntact && !pathsReturned && !_pathReopenPending &&
                    !_knownPathsUnavailable && !(inventoryKnown && pathsUnavailable);
                if (run.IpcMessagesDecoded > 0 && (gamePathKept || runUnderWay))
                {
                    if (gamePathKept)
                    {
                        _lastDiscoveredPlan = run.PathPlan;
                        CompletePathRecoveryIfReadable(run);
                    }

                    return;
                }

                if (inventoryKnown && pathsUnavailable) _knownPathsUnavailable = true;
                if (pathsReturned)
                {
                    _knownPathsUnavailable = false;
                    _pathReopenPending = true;
                }

                // Decided by where the client is now, not by what the session decoded earlier: a player who
                // went back to the title screen to switch characters has a session that decoded the game
                // and now reads nothing until the next login (re-review 2026-12-06, RV-COL-1).
                quietly = titleScreen && !runUnderWay && _pathRecovery.State != PathRecoveryState.Recovering;
                if (quietly)
                {
                    if (!QuietReplacementDue(next, changed, now)) return;
                }
                else
                {
                    if (next is not null) _lastDiscoveredPlan = next;
                    if (newlyDiscovered || pathsLost || pathsReturned)
                    {
                        _pathRecovery.Begin(now, newPath: true);
                        _recoveryRun = run;
                        _recoveryIpcBaseline = run.IpcMessagesDecoded;
                    }
                    else if (_silentReason != CaptureSilentReason.None || carrierUnread)
                    {
                        // A session that decoded the game earlier is never judged silent, so a carrier
                        // that is not read has to open the episode itself; its closed reader is then
                        // retried like any failed optional open, under the same throttle and budget.
                        _pathRecovery.Begin(now);
                    }

                    if (!_pathRecovery.AttemptDue(now)) return;
                    // A previously failed optional open may be retried on the same plan; mere
                    // silence cannot justify discarding a still-listening decoder repeatedly.
                    var replace = next is not null && (changed || _pathReopenPending || pathStatus.OpenFailures > 0);
                    if (replace && !_pathRecovery.CanReplace(now))
                    {
                        _pathRecovery.WaitForReplacement();
                        return;
                    }
                    _pathRecovery.Attempted(now);
                    if (!replace) return;
                    _pathRecovery.Replaced(now);
                    _replacementStartPending = true;
                }

                _state = CaptureControllerState.Stopping;
            }
            // Ended as an error stop: whatever the pipeline still had open is closed as unobserved,
            // a matched run waiting for review, while capture restarts at once (A1-1).
            if (TeardownCore(CaptureEndReason.Unknown, endsAs: CaptureEndReason.Error))
                Publish(Snapshot(), quietly
                    ? "网络路径有变化，正在按新的路径重新监听。"
                    : CollectorTexts.CaptureHintPathRecovering().Chinese);
        }
    }

    /// <summary>
    /// Audit 2026-12-06, A1-1. At the title screen -- before the first login, or back there to switch
    /// characters after playing -- a session decodes nothing, so a recovery episode opened then
    /// could end only when the player logs in, after 「自动记录暂不可用」 and, past its two minutes,
    /// 「自动寻找网络路径未能恢复读取」: messages about a fault nobody has. A plan that changed, or paths
    /// that came back, are taken without an episode instead -- an added card was already taken in place
    /// by <see cref="TryExtendRunningPaths"/> -- under the global replacement throttle. A change that has
    /// to wait for the throttle is seen again at the next inspection, since its plan is recorded as
    /// discovered only once it is applied. A recovery that ran out earlier is over once the paths change:
    /// the replacement starts like any first start. Called with the state gate held.
    /// </summary>
    /// <param name="next">The plan discovery would make now; null when none can be made.</param>
    /// <param name="changed">The running session does not plan exactly these paths.</param>
    /// <param name="now">Process uptime, in milliseconds.</param>
    /// <returns>True when the session is to be replaced now.</returns>
    private bool QuietReplacementDue(CapturePathPlan? next, bool changed, long now)
    {
        if (next is null) return false;
        if (!changed && !_pathReopenPending)
        {
            _lastDiscoveredPlan = next;
            return false;
        }

        if (!_pathRecovery.CanReplace(now)) return false;
        // A FAILED episode would refuse the replacement's start as a plan it has already tried.
        if (_pathRecovery.State == PathRecoveryState.Failed)
            _pathRecovery.Reset(now, Interlocked.Read(ref _networkChangeRevision));
        _lastDiscoveredPlan = next;
        _pathRecovery.Replaced(now);
        return true;
    }

    /// <summary>
    /// Owner 2026-12-03. A session that has decoded the game takes the paths that appeared since it
    /// started -- the card an accelerator, VPN or 梯子 brings up mid-session -- in place, instead of
    /// being replaced: a replacement could never read the game's open connections again, so turning
    /// on an accelerator after login cost the game data the session was reading until the player
    /// logged in again. Done at the first inspection that sees the new card, usually before the game
    /// opens anything over it, so the next connection over it is read from its handshake.
    ///
    /// Only while the session still reads the game: some interface carrying it is a running path
    /// whose reader is open, or the connection table cannot say. A game that has already left every
    /// path the session reads -- it reconnected over the new card before this inspection -- is past
    /// saving: the replacement rules below apply, and the new session's late-attach verdict asks the
    /// player to log in again, where an extended session would read nothing and say nothing. Nor
    /// while those rules are already acting on a carrier whose reader is closed, a confirmed loss or
    /// a return of the paths. Only a purely additive change qualifies: every running path planned
    /// unchanged, no loopback path, the eight-path bound kept. A source that cannot extend, a card
    /// Npcap does not list yet (offered again at the next inspection), a session past the title
    /// screen that never decoded the game and every other change keep the replacement rules below.
    ///
    /// At the title screen -- the game holding no connection that can carry its own traffic, whether
    /// or not the session decoded it before the player logged out -- there is nothing to read and no
    /// carrier to check, so a purely additive change is taken in place too: it spares a replacement,
    /// and no recovery episode starts before login (audit 2026-12-06, A1-1; re-review RV-COL-1).
    ///
    /// The game's connections already on an added card when it opens had their handshakes missed;
    /// the source counts them with those it held at start, so the "log in again" warning stays while
    /// one of them is in use. Called with the lifecycle gate held and not the state gate: the source
    /// opens native readers.
    /// </summary>
    /// <param name="carriers">Normalised identities of the interfaces carrying the game; null when unknown.</param>
    /// <param name="closedCarriers">Those of them whose reader is closed.</param>
    /// <param name="carrierUnread">Every carrier's reader is closed.</param>
    /// <param name="titleScreen">The game holds no connection that can carry its own traffic.</param>
    /// <returns>True when the session now plans the new paths and this inspection is done.</returns>
    private bool TryExtendRunningPaths(CaptureRun run, ICaptureSource? source, long generation, CapturePathPlan? next,
        string[]? carriers, IReadOnlyCollection<string> closedCarriers, bool carrierUnread, bool titleScreen)
    {
        CapturePathPlan running;
        IReadOnlyList<CaptureInterfaceBinding> added;
        lock (_gate)
        {
            var readsGame = run.IpcMessagesDecoded > 0;
            if (_state != CaptureControllerState.Running || generation != _generation || !ReferenceEquals(run, _run) ||
                !FollowGameEnabled || source is null || next is null || (!readsGame && !titleScreen) || carrierUnread ||
                _pathReopenPending || _knownPathsUnavailable ||
                run.PathPlan is not { Automatic: true } current || AddedPaths(current, next) is not { } extra) return false;
            // The closed-carrier watch keeps its own record of this inspection (re-review 2026-11-26, RA-1);
            // the rules below call it again for the same inspection, which changes nothing further.
            if (GameMovedOntoClosedCarrier(run, carriers, closedCarriers, ProcessUptimeMs)) return false;
            if (readsGame && !titleScreen && carriers is not null && !carriers.Any(identity => Binding(current, identity) is not null &&
                    !closedCarriers.Contains(identity, StringComparer.OrdinalIgnoreCase))) return false;
            running = current;
            added = extra;
        }

        IReadOnlyList<CaptureInterfaceBinding>? planned;
        try
        {
            planned = source.ExtendPaths(added);
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            _services.Logger.WriteError("capture", "capture_path_extension_failed", ex);
            planned = null;
        }
        if (planned is not { Count: > 0 }) return false;
        var preexisting = SafePreexisting(source);

        lock (_gate)
        {
            if (_state != CaptureControllerState.Running || generation != _generation || !ReferenceEquals(run, _run))
                return true;
            run.PathPlan = running with { Bindings = running.Bindings.Concat(planned).ToArray() };
            _lastDiscoveredPlan = run.PathPlan;
            if (preexisting is not null) _preexistingConnections = preexisting;
            CompletePathRecoveryIfReadable(run);
        }
        return true;
    }

    private static int? SafePreexisting(ICaptureSource source)
    {
        try { return source.PreexistingTcpConnections; }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException) { return null; }
    }

    /// <summary>
    /// The paths <paramref name="next"/> adds to <paramref name="running"/> when that is all it
    /// changes: every running path planned unchanged (identity, loopback role, addresses), none of the
    /// new ones loopback, and no more than <see cref="CapturePathPlan.MaxInterfaces"/> in all. Null
    /// otherwise, and when nothing is added.
    /// </summary>
    private static IReadOnlyList<CaptureInterfaceBinding>? AddedPaths(CapturePathPlan running, CapturePathPlan next)
    {
        var kept = running.Bindings.All(binding =>
            Binding(next, CapturePathPlan.NormalizeIdentity(binding.AdapterId)) is { } planned &&
            planned.IsLoopback == binding.IsLoopback &&
            planned.LocalAddresses.ToHashSet().SetEquals(binding.LocalAddresses));
        if (!kept) return null;
        var added = next.Bindings
            .Where(binding => Binding(running, CapturePathPlan.NormalizeIdentity(binding.AdapterId)) is null).ToArray();
        return added.Length == 0 || added.Any(binding => binding.IsLoopback) ||
            running.Bindings.Count + added.Length > CapturePathPlan.MaxInterfaces ? null : added;
    }

    /// <summary>
    /// True when every interface carrying the game's connections now is planned in the running
    /// session exactly as it would be planned now: same identity, loopback role and addresses. When
    /// the connection table cannot say which interfaces carry the game, every path of the running
    /// plan must still be planned unchanged: an interface that appears cannot hold a connection the
    /// game already had (re-review 2026-11-03, RV1-4). At the title screen nothing is intact. A
    /// carrier whose reader is closed is not read by the session, so only the carriers it reads
    /// are judged; the caller has already refused the case where it reads none of them.
    /// </summary>
    /// <param name="running">The running session's plan.</param>
    /// <param name="next">The plan discovery would make now.</param>
    /// <param name="adapters">The interface inventory <paramref name="next"/> was made from.</param>
    /// <param name="carriersUnknown">No interface was found carrying the game because the table could not be read.</param>
    /// <param name="closed">Normalised identities of the interfaces whose reader is closed.</param>
    private static bool GamePathsIntact(CapturePathPlan? running, CapturePathPlan next,
        IReadOnlyList<CaptureAdapterView> adapters, bool carriersUnknown, IReadOnlyCollection<string> closed)
    {
        if (running is null) return false;
        var kept = carriersUnknown
            ? running.Bindings.Select(binding => CapturePathPlan.NormalizeIdentity(binding.AdapterId)).ToArray()
            : adapters.Where(IsGameCarrier).Select(adapter => CapturePathPlan.NormalizeIdentity(adapter.Id))
                .Where(identity => !closed.Contains(identity, StringComparer.OrdinalIgnoreCase)).ToArray();
        return kept.Length > 0 && kept.All(identity =>
            Binding(next, identity) is { } planned && Binding(running, identity) is { } current &&
            planned.IsLoopback == current.IsLoopback &&
            planned.LocalAddresses.ToHashSet().SetEquals(current.LocalAddresses));
    }

    /// <summary>
    /// A usable interface that one of the game's own connections runs over. Web connections are no
    /// such connection: at the title screen they made the routed card a carrier, so when that card
    /// could not be opened the game looked as if it talked over a card nobody read, and the session
    /// was replaced before login under a recovery that cannot end before login (audit 2026-12-06,
    /// A1-1). The recommendation keeps <see cref="CaptureAdapterView.CarriesGameTraffic"/>.
    /// </summary>
    private static bool IsGameCarrier(CaptureAdapterView adapter) =>
        adapter.CarriesOwnGameTraffic && CapturePathPlan.IsUsable(adapter);

    private static CaptureInterfaceBinding? Binding(CapturePathPlan plan, string identity) =>
        plan.Bindings.FirstOrDefault(binding => string.Equals(
            CapturePathPlan.NormalizeIdentity(binding.AdapterId), identity, StringComparison.OrdinalIgnoreCase));

    /// <summary>
    /// Whether a run is under way that a replacement would cut short. A hook that fails counts as
    /// yes: keeping a working reader costs less than closing a run the player is in.
    /// </summary>
    private bool SafeRunUnderWay()
    {
        try
        {
            return _services.RunUnderWay?.Invoke() ??
                _services.RunState() is RunState.MentorMatched or RunState.EnteredDuty;
        }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            return true;
        }
    }

    private static CapturePathStatus ReadPathStatus(ICaptureSource? source)
    {
        try { return source?.PathStatus ?? CapturePathStatus.Unmeasured; }
        catch (Exception ex) when (ex is not OutOfMemoryException and not StackOverflowException)
        {
            return CapturePathStatus.Unmeasured;
        }
    }

    private static bool AllBindingsUnavailable(CapturePathPlan? plan,
        IReadOnlyList<CaptureAdapterView> adapters) => plan is { Bindings.Count: > 0 } &&
        plan.Bindings.All(binding => !adapters.Any(adapter => adapter.IsUp &&
            string.Equals(CapturePathPlan.NormalizeIdentity(adapter.Id),
                CapturePathPlan.NormalizeIdentity(binding.AdapterId), StringComparison.OrdinalIgnoreCase)));

    /// <summary>
    /// A replacement whose start keeps failing must also exhaust its recovery budget. Once
    /// exhausted, bounded discovery can rearm only for a different effective path, a
    /// confirmed path loss and return, or a new game incarnation.
    /// </summary>
    private bool RecoveryAllowsStart(GameProcessDetection game)
    {
        var now = ProcessUptimeMs;
        CapturePathPlan? previous;
        long generation;
        long cancellation;
        lock (_gate)
        {
            if (_recoveryRun is { } last && !last.Observes(game))
            {
                ResetPathRecovery();
                _followRetryAtMs = -1;
                _faultRetryAtMs = -1;
                return true;
            }
            if (_pathRecovery.State == PathRecoveryState.None) return true;
            if (_pathRecovery.State == PathRecoveryState.Recovering)
            {
                // The discovery attempt already paid for the first replacement. Later
                // failed factories/starts consume the same budget before invoking either.
                if (_replacementStartPending)
                {
                    _replacementStartPending = false;
                    _pathRecovery.Replaced(now);
                    return true;
                }
                if (!_pathRecovery.AttemptDue(now) || !_pathRecovery.CanReplace(now)) return false;
                _pathRecovery.Attempted(now);
                _pathRecovery.Replaced(now);
                return true;
            }
            if (!_pathRecovery.ShouldInspect(now, Interlocked.Read(ref _networkChangeRevision))) return false;
            _pathRecovery.Inspected(now);
            previous = _lastDiscoveredPlan;
            generation = _generation;
            cancellation = _recoveryCancellation;
        }
        var adapters = _services.Adapters.List(game.ProcessId, ReadSettingString(AdapterSetting),
            out var inventoryKnown);
        var selected = adapters.FirstOrDefault(a => a.Recommended && CapturePathPlan.IsUsable(a));
        var next = selected is null ? null : CapturePathPlan.Create(adapters, selected, automatic: true);
        var pathsUnavailable = inventoryKnown && AllBindingsUnavailable(previous, adapters);
        lock (_gate)
        {
            if (_disposed || generation != _generation || _state != CaptureControllerState.Idle ||
                cancellation != _recoveryCancellation ||
                _game?.ProcessId != game.ProcessId || _game?.StartedAtUtc != game.StartedAtUtc) return false;
            // A failed factory can leave no running reader. Continue observing confirmed
            // loss/return here too, so the same interface can genuinely become new again.
            var pathsReturned = inventoryKnown && !pathsUnavailable && next is not null &&
                _knownPathsUnavailable;
            if (inventoryKnown && pathsUnavailable) _knownPathsUnavailable = true;
            if (next is null || (SamePaths(previous, next) && !pathsReturned) ||
                !_pathRecovery.CanReplace(now)) return false;
            _knownPathsUnavailable = false;
            _pathReopenPending = pathsReturned;
            _lastDiscoveredPlan = next;
            _pathRecovery.Begin(now, newPath: true);
            _pathRecovery.Attempted(now);
            _pathRecovery.Replaced(now);
            return true;
        }
    }

    private void StartFollowingWithRecovery(GameProcessDetection game)
    {
        long generation;
        long cancellation;
        lock (_gate) { generation = _generation; cancellation = _recoveryCancellation; }
        if (!RecoveryAllowsStart(game)) return;
        lock (_lifecycleGate)
        {
            lock (_gate)
            {
                if (_disposed || _state != CaptureControllerState.Idle || generation != _generation ||
                    cancellation != _recoveryCancellation) return;
            }
            if (!FollowGameEnabled) return;
            var current = DetectGame(force: true);
            if (current.ProcessId != game.ProcessId || current.StartedAtUtc != game.StartedAtUtc) return;
            StartOwned(null, null);
        }
    }
}
