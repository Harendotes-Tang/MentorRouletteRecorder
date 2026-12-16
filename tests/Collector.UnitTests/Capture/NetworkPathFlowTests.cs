using System.Net;
using MentorRecorder.Collector.Capture;
using static MentorRecorder.Collector.UnitTests.CaptureValidationTestKit;

namespace MentorRecorder.Collector.UnitTests;

public sealed class NetworkPathFlowTests
{
    private static ProcessNetworkConnection Connection(string local, ushort localPort = 41000,
        string remote = "203.0.113.20", ushort remotePort = 55000) =>
        new(IPAddress.Parse(local), localPort, IPAddress.Parse(remote), remotePort);

    private static ProcessNetworkConnectionQuery Complete(params ProcessNetworkConnection[] connections) =>
        new(NetworkQueryStatus.Success, connections);

    private static CapturePathPlan Plan(params CaptureInterfaceBinding[] bindings) => new(bindings, true, false);

    private static CaptureInterfaceBinding Binding(string id, params string[] addresses) =>
        new(id, addresses.Select(IPAddress.Parse).ToArray(), CapturePathPlan.IsCanonicalLoopback(id));

    [Fact]
    public void PlannedConnectionCountDeduplicatesFullTuplesAcrossSharedAddressesAndIncludesLoopbackRange()
    {
        var tuple = Connection("192.0.2.10");
        var provider = new ScriptedConnections(Complete(tuple, tuple,
            tuple with { RemotePort = 55001 }, Connection("10.8.0.2"),
            Connection("127.0.0.8", remote: "127.0.0.1"), Connection("198.51.100.3")), Complete());
        var plan = Plan(Binding("physical", "192.0.2.10"), Binding("virtual", "10.8.0.2", "192.0.2.10"),
            Binding(CapturePathPlan.LoopbackDeviceId));

        Assert.Equal(4, GameTcpConnectionProbe.TryCountPaths(42, plan, provider));
        Assert.Equal(1, provider.Reads);
        Assert.Equal(42, provider.LastProcessId);
    }

    [Theory]
    [InlineData(NetworkQueryStatus.Failed, NetworkQueryStatus.Success)]
    [InlineData(NetworkQueryStatus.Truncated, NetworkQueryStatus.Success)]
    [InlineData(NetworkQueryStatus.Success, NetworkQueryStatus.Failed)]
    [InlineData(NetworkQueryStatus.Success, NetworkQueryStatus.Unmeasured)]
    public void IncompleteFamilyNeverClaimsZeroExistingConnections(NetworkQueryStatus ipv4, NetworkQueryStatus ipv6)
    {
        var provider = new ScriptedConnections(new(ipv4, Array.Empty<ProcessNetworkConnection>()),
            new(ipv6, Array.Empty<ProcessNetworkConnection>()));
        Assert.Null(GameTcpConnectionProbe.TryCountPaths(42, Plan(Binding("physical", "192.0.2.10")), provider));
        // Only an unreadable IPv4 table is worth waiting for; with IPv4 read, an IPv6 table that
        // cannot be read leaves the count unknown and the validation starts (audit 2026-11-10, A2-1).
        Assert.Equal(ipv4 == NetworkQueryStatus.Failed ? false : true,
            GameTcpConnectionProbe.ProbePaths(42, Plan(Binding("physical", "192.0.2.10")), provider).Unanswerable);
    }

    [Fact]
    public void Ipv6OnlyIsUnknownForTheIpv4ColdStartGuard()
    {
        var provider = new ScriptedConnections(Complete(), Complete(Connection("::1", remote: "::1")));
        Assert.Null(GameTcpConnectionProbe.TryCountPaths(42, Plan(Binding("physical", "192.0.2.10")), provider));
    }

    [Fact]
    public void CompleteEmptyQueriesAreZeroAndAProviderFailureRemainsUnknown()
    {
        var plan = Plan(Binding("physical", "192.0.2.10"));
        var provider = new ScriptedConnections(Complete(), Complete());
        Assert.Equal(0, GameTcpConnectionProbe.TryCountPaths(42, plan, provider));
        provider.Failure = new InvalidOperationException("synthetic query failure");
        Assert.Null(GameTcpConnectionProbe.TryCountPaths(42, plan, provider));
        Assert.Null(GameTcpConnectionProbe.TryCountPaths(0, plan, provider));
        Assert.Equal(2, provider.Reads);
    }

    [Fact]
    public void ManualPlanDoesNotCountConnectionsOnUnselectedInterfaces()
    {
        var provider = new ScriptedConnections(Complete(Connection("192.0.2.10"), Connection("10.8.0.2")), Complete());
        var manual = new CapturePathPlan(new[] { Binding("physical", "192.0.2.10") }, false, false);
        Assert.Equal(1, GameTcpConnectionProbe.TryCountPaths(42, manual, provider));
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void TraceReceivesTheSameBoundedAutomaticOrManualPlanAsItsColdStartQuery(bool manual)
    {
        using var db = new TestDatabase();
        var source = new TraceSource();
        var queries = new List<CapturePathPlan>();
        const string executable = @"D:\SdoA\game\ffxiv_dx11.exe";
        var result = CaptureTraceRunner.Run(new CaptureTraceOptions(
            Path.Combine(Path.GetDirectoryName(db.Path)!, "network-path-trace.jsonl"), AdapterId: manual ? "physical" : null),
            TraceServices(source) with
            {
                Game = new GameProcessLocator(new FakeGameProcessProvider().Add(GameProcessLocator.Dx11ProcessName, 42,
                    path: executable), new FakeGameFileReader().With(@"D:\SdoA\game\" + GameProcessLocator.VersionFileName, "2026.01")),
                TcpConnectionCounter = (_, _) => throw new InvalidOperationException("legacy must not override explicit path provider"),
                TcpPathConnectionCounter = (_, plan) => { queries.Add(plan); return 0; },
            });

        Assert.Equal(1, result); // The source ends this synthetic trace with a fault.
        var queried = Assert.Single(queries);
        Assert.Same(queried, source.LastOptions!.PathPlan);
        Assert.Equal(!manual, queried.Automatic);
        Assert.Equal(manual ? 1 : 3, queried.Bindings.Count);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void ValidationKeepsInitialAutomaticScopeAcrossItsSecondIdentityCheck(bool manual)
    {
        using var db = new TestDatabase();
        var source = new FakeCaptureSource();
        var queried = new List<CapturePathPlan>();
        using var controller = new CaptureValidationController(db.Path, new(), ValidationServices(source) with
        {
            Trace = TraceServices(source) with
            {
                TcpPathConnectionCounter = (_, plan) => { lock (queried) queried.Add(plan); return 0; },
            },
        });
        controller.Start(manual ? "physical" : null);
        Until(controller, "state", "RECORDING");
        var actual = source.LastOptions!.PathPlan!;
        Assert.Equal(!manual, actual.Automatic);
        Assert.Equal(manual ? 1 : 3, actual.Bindings.Count);
        lock (queried)
        {
            Assert.Equal(2, queried.Count);
            Assert.All(queried, plan => Assert.Equal(!manual, plan.Automatic));
            Assert.Same(queried[1], actual);
        }
        controller.Stop();
        Until(controller, "state", "COMPLETED");
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void RememberedAdapterIsAPreferenceAndAutomaticColdCheckIncludesVirtualPaths(bool virtualConnected)
    {
        using var db = new TestDatabase();
        var source = new FakeCaptureSource();
        var provider = new ScriptedConnections(
            virtualConnected ? Complete(Connection("10.8.0.2")) : Complete(), Complete());
        var queried = new List<CapturePathPlan>();
        using var controller = new CaptureValidationController(db.Path, new(), ValidationServices(source) with
        {
            RememberedAdapterId = "physical",
            Trace = TraceServices(source) with
            {
                TcpPathConnectionCounter = (pid, plan) =>
                {
                    lock (queried) queried.Add(plan);
                    return GameTcpConnectionProbe.TryCountPaths(pid, plan, provider);
                },
            },
        });
        controller.Start();
        Until(controller, virtualConnected ? "reason" : "state", virtualConnected ? "WAITING_RESTART" : "RECORDING");
        lock (queried)
        {
            Assert.NotEmpty(queried);
            Assert.All(queried, plan =>
            {
                Assert.True(plan.Automatic);
                Assert.Equal(new[] { "physical", "virtual", CapturePathPlan.LoopbackDeviceId }.Order(StringComparer.Ordinal),
                    plan.Bindings.Select(binding => binding.AdapterId).Order(StringComparer.Ordinal));
            });
        }
        Assert.Equal(virtualConnected ? 0 : 1, source.StartCount);
        if (virtualConnected)
            Assert.Null(controller.Snapshot()["trace_path"]);
        else
            Assert.True(source.LastOptions!.PathPlan!.Automatic);
        controller.Stop();
        Until(controller, "state", "COMPLETED");
    }

    [Fact]
    public void ValidationAcceptsCanonicalLoopbackWithoutAnEnumeratedAddress()
    {
        using var db = new TestDatabase();
        var source = new FakeCaptureSource();
        using var controller = new CaptureValidationController(db.Path, new(), ValidationServices(source));
        controller.Start(CapturePathPlan.LoopbackDeviceId);
        Until(controller, "state", "RECORDING");
        var binding = Assert.Single(source.LastOptions!.PathPlan!.Bindings);
        Assert.True(binding.IsLoopback);
        Assert.Contains(IPAddress.Loopback, binding.LocalAddresses);
        controller.Stop();
        Until(controller, "state", "COMPLETED");
    }

    [Fact]
    public void ValidationWaitsForUnknownPathQueryAndDoesNotCreateTraceOrSource()
    {
        using var db = new TestDatabase();
        var source = new FakeCaptureSource();
        var count = -1;
        using var controller = new CaptureValidationController(db.Path, new(), ValidationServices(source) with
        {
            Trace = TraceServices(source) with { TcpPathConnectionCounter = (_, _) => Volatile.Read(ref count) < 0 ? null : 0 },
        });
        controller.Start();
        Until(controller, "reason", "WAITING_CONNECTION_CHECK");
        Assert.Null(controller.Snapshot()["trace_path"]);
        Assert.Equal(0, source.StartCount);
        Volatile.Write(ref count, 0);
        Until(controller, "state", "RECORDING");
        controller.Stop();
        Until(controller, "state", "COMPLETED");
    }

    /// <summary>
    /// Audit 2026-11-03, A2-3. A game holding an IPv6 connection, or a system table too large to
    /// read whole, is not a query that will recover: waiting for it held the capture for the
    /// whole two-hour cap. The validation proceeds and records the count as unknown, as the
    /// command-line trace does; a failed query still waits.
    /// </summary>
    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public void ValidationProceedsWithAnUnknownCountWhenTheTablesCannotAnswer(bool ipv6)
    {
        var provider = new ScriptedConnections(ipv6
            ? new ProcessNetworkConnectionTables(Complete(), Complete(Connection("2001:db8::2", remote: "2001:db8::1")))
            : new ProcessNetworkConnectionTables(new(NetworkQueryStatus.Truncated, Array.Empty<ProcessNetworkConnection>()), Complete()));
        using var db = new TestDatabase();
        var source = new FakeCaptureSource();
        using var controller = new CaptureValidationController(db.Path, new(), ValidationServices(source) with
        {
            Trace = TraceServices(source) with
            {
                TcpConnectionCounter = GameTcpConnectionProbe.TryCount, ConnectionTables = provider,
            },
        });

        controller.Start();
        Until(controller, "state", "RECORDING");
        Assert.Equal(1, source.StartCount);
        controller.Stop();
        Until(controller, "state", "COMPLETED");

        var header = System.Text.Json.Nodes.JsonNode.Parse(
            File.ReadLines(controller.Snapshot()["trace_path"]!.GetValue<string>()).First())!;
        Assert.Null(header["preexisting_connections"]);
        Assert.Null(header["midstream"]);
        Assert.False(header["game_launched_just_now"]!.GetValue<bool>());

        provider.Failure = new InvalidOperationException("synthetic query failure");
        controller.Start();
        Until(controller, "reason", "WAITING_CONNECTION_CHECK");
        controller.Stop();
        Until(controller, "state", "COMPLETED");
    }

    /// <summary>
    /// Re-review 2026-11-03, RV1-6. IPv6 is never captured, so the IPv4 count over the plan is exact
    /// whatever IPv6 holds: a game already connected over IPv4 still asks for a restart, IPv6 or a
    /// truncated IPv6 table beside it notwithstanding.
    /// </summary>
    [Theory]
    [InlineData(NetworkQueryStatus.Success)]
    [InlineData(NetworkQueryStatus.Truncated)]
    public void AnIpv4ConnectionBesideIpv6StillAsksForARestart(NetworkQueryStatus ipv6)
    {
        var provider = new ScriptedConnections(Complete(Connection("192.0.2.10")),
            new(ipv6, ipv6 == NetworkQueryStatus.Success
                ? new[] { Connection("2001:db8::2", remote: "2001:db8::1") }
                : Array.Empty<ProcessNetworkConnection>()));
        using var db = new TestDatabase();
        var source = new FakeCaptureSource();
        using var controller = new CaptureValidationController(db.Path, new(), ValidationServices(source) with
        {
            Trace = TraceServices(source) with
            {
                TcpConnectionCounter = GameTcpConnectionProbe.TryCount, ConnectionTables = provider,
            },
        });

        controller.Start();
        Until(controller, "reason", "WAITING_RESTART");
        Assert.Equal(0, source.StartCount);
        Assert.Equal(1, GameTcpConnectionProbe.TryCountPaths(42, Plan(Binding("physical", "192.0.2.10")), provider));
        controller.Stop();
        Until(controller, "state", "COMPLETED");
    }

    [Fact]
    public void SourceQueriesEveryPlannedPathAfterPrepareAndForwardsNativeCoverage()
    {
        var monitor = new Monitor();
        var plan = Plan(Binding("physical", "192.0.2.10"), Binding("virtual", "10.8.0.2"));
        var calls = 0;
        using var source = new MachinaCaptureSource(_ => monitor, pathConnectionCounter: (pid, actual) =>
        {
            Assert.True(monitor.Prepared);
            Assert.Equal(42, pid);
            Assert.Same(plan, actual);
            calls++;
            return 3;
        });
        source.Start(Options(plan), new NullCaptureObserver());
        Assert.Equal(1, calls);
        Assert.Equal(3, source.PreexistingTcpConnections);
        Assert.Equal(monitor.PathStatus, source.PathStatus);
        source.Stop();
        Assert.Equal(CapturePathStatus.Unmeasured, source.PathStatus);
    }

    /// <summary>
    /// Audit 2026-12-06, A1-2. A capture that starts with a client launched moments ago counts none of
    /// its connections as already open: such a client is not in the world yet, and what it holds is web
    /// traffic the port rule keeps when a proxy on this computer carries it. Every launch then showed
    /// 「自动记录暂不可用」. A client that has run longer, or one whose start time is unknown, is counted.
    /// </summary>
    [Theory]
    [InlineData(0, 0)]
    [InlineData(300, 3)]
    [InlineData(null, 3)]
    public void SourceCountsNoConnectionOfAClientLaunchedMomentsAgo(int? launchedSecondsAgo, int expected)
    {
        var monitor = new Monitor();
        // A declared clock, not this machine's (R4, L-C10): a clock step during the test cannot move the launch out of
        // the window or into the future.
        var clock = new TestClock(new DateTimeOffset(2026, 12, 6, 12, 0, 0, TimeSpan.Zero));
        using var source = new MachinaCaptureSource(_ => monitor, pathConnectionCounter: (_, _) => 3, clock: clock);

        source.Start(Options(Plan(Binding("physical", "192.0.2.10"))) with
        {
            GameStartedAtUtc = launchedSecondsAgo is { } seconds ? clock.UtcNow.AddSeconds(-seconds) : null,
        }, new NullCaptureObserver());

        Assert.Equal(expected, source.PreexistingTcpConnections);
    }

    /// <summary>
    /// Audit 2026-12-06, A1-3. A connection the game already holds over a card added mid-session counts
    /// as one whose handshake was missed only when that card opened: over a card that could not be
    /// opened nothing is read at all, and logging in again, which the warning would ask for, changes
    /// nothing.
    /// </summary>
    [Fact]
    public void ACardAddedMidSessionThatCouldNotBeOpenedAddsNoConnectionAlreadyOpen()
    {
        var monitor = new Monitor
        {
            Extends = true,
            PathStatus = new(3, 2, 1, false, false, new[] { "closed" }),
        };
        var counted = new List<CapturePathPlan>();
        using var source = new MachinaCaptureSource(_ => monitor, pathConnectionCounter: (_, plan) =>
        {
            counted.Add(plan);
            return plan.Bindings.Count;
        });
        source.Start(Options(Plan(Binding("physical", "192.0.2.10"))), new NullCaptureObserver());
        Assert.Equal(1, source.PreexistingTcpConnections);

        source.ExtendPaths(new[] { Binding("closed", "10.8.0.2"), Binding("opened", "10.9.0.2") });
        Assert.Equal(new[] { "opened" }, counted[^1].Bindings.Select(binding => binding.AdapterId));
        Assert.Equal(2, source.PreexistingTcpConnections);

        source.ExtendPaths(new[] { Binding("closed", "10.8.0.2") });
        Assert.Equal(2, counted.Count);
        Assert.Equal(2, source.PreexistingTcpConnections);
    }

    /// <summary>
    /// Audit 2026-12-06, A1-2. A tester starts a 新区服采证 round with the game closed, then launches it.
    /// What the client holds moments after its launch is no game connection, so the round records rather
    /// than waits for a restart that a proxy carrying the client's web traffic would block every time.
    /// </summary>
    [Fact]
    public void ValidationRecordsAClientLaunchedMomentsAgoWhateverItHolds()
    {
        using var db = new TestDatabase();
        var source = new FakeCaptureSource();
        // The round's own clock, declared (R4, L-C10): "moments ago" is measured against it, not this machine's.
        var clock = new TestClock(new DateTimeOffset(2026, 12, 6, 12, 0, 0, TimeSpan.Zero));
        var launched = clock.UtcNow;
        using var controller = new CaptureValidationController(db.Path, new(), ValidationServices(source) with
        {
            LocateGame = () => Game() with { StartedAtUtc = launched },
            Trace = TraceServices(source) with { TcpPathConnectionCounter = (_, _) => 2, Clock = clock },
        });

        controller.Start();
        Until(controller, "state", "RECORDING");
        Assert.Equal<DateTimeOffset?>(launched, source.LastOptions!.GameStartedAtUtc);
        controller.Stop();
        Until(controller, "state", "COMPLETED");

        var header = System.Text.Json.Nodes.JsonNode.Parse(
            File.ReadLines(controller.Snapshot()["trace_path"]!.GetValue<string>()).First())!;
        Assert.Equal(0, header["preexisting_connections"]!.GetValue<int>());
        // The 0 is the rule's, not a measurement, and the evidence says so (re-review 2026-12-06, RV-COL-3).
        Assert.True(header["game_launched_just_now"]!.GetValue<bool>());
    }

    [Fact]
    public void SourceRetainsAnInjectedLegacyCounterEvenWhenPlanIsPresent()
    {
        var monitor = new Monitor();
        using var source = new MachinaCaptureSource(_ => monitor, (_, address) =>
        {
            Assert.True(monitor.Prepared);
            Assert.Equal(IPAddress.Parse("192.0.2.10"), address);
            return 2;
        }, (_, _) => throw new InvalidOperationException("legacy injection is authoritative"));
        source.Start(Options(Plan(Binding("physical", "192.0.2.10"))), new NullCaptureObserver());
        Assert.Equal(2, source.PreexistingTcpConnections);
    }

    private static CaptureStartOptions Options(CapturePathPlan plan) => new("flow", 42, IPAddress.Parse("192.0.2.10"),
        "physical", OodleMode.LibraryTcp, null, null) { PathPlan = plan };

    private static CaptureTraceServices TraceServices(ICaptureSource source) => new()
    {
        Npcap = new NpcapDetector(FakeNpcapEnvironment.Healthy()),
        Adapters = new AdapterEnumerator(new FakeAdapterProvider()
            .Add("physical", "Ethernet", hasDefaultRoute: true, addresses: "192.0.2.10")
            .Add("virtual", "Virtual", addresses: "10.8.0.2")
            .Add(CapturePathPlan.LoopbackDeviceId, "Loopback", isLoopback: true), new FakeProcessTcpTable()),
        SourceFactory = () => source,
        TcpConnectionCounter = (_, _) => 0,
        Markers = new StringReader(string.Empty), Output = new StringWriter(), Status = new StringWriter(),
        InstallCancelHandler = false,
    };

    private static CaptureValidationServices ValidationServices(ICaptureSource source) => new()
    {
        Trace = TraceServices(source), PollInterval = TimeSpan.FromMilliseconds(10), LocateGame = () => Game(),
    };

    private sealed class TraceSource : ICaptureSource
    {
        public string Kind => CaptureTraceRunner.LiveSourceKind;
        public bool IsRunning { get; private set; }
        public bool ReadsGameExecutable => false;
        public CaptureStartOptions? LastOptions;
        public void Start(CaptureStartOptions options, ICaptureSourceObserver observer)
        {
            LastOptions = options;
            IsRunning = true;
            observer.OnFault("synthetic trace completed", null);
        }
        public void Stop() => IsRunning = false;
        public void Dispose() => Stop();
    }

    private sealed class Monitor : IMachinaMonitor
    {
        public bool Prepared;

        /// <summary>Plans every added path, as the multi-card reader does whether or not it opened.</summary>
        public bool Extends;
        public CapturePathStatus PathStatus { get; init; } = new(2, 2, 0, false, false);
        public IReadOnlyList<CaptureInterfaceBinding>? ExtendPaths(IReadOnlyList<CaptureInterfaceBinding> added) =>
            Extends ? added : null;
        public void Prepare() => Prepared = true;
        public void Start() { }
        public void Stop() { }
        public void DetachCallbacks() { }
        public void Dispose() { }
    }
}
