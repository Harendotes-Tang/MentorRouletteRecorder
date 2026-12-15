using System.Collections.Concurrent;
using System.Net;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;

namespace MentorRecorder.Collector.UnitTests;

public sealed class MultiPathReaderTests
{
    [Fact]
    public void OpensEachDeviceOnceAndPollsEveryDeviceWithItsOwnLinkType()
    {
        var readers = new Dictionary<string, Reader> { ["selected"] = new(101), ["virtual"] = new(1),
            [CapturePathPlan.LoopbackDeviceId] = new(0) };
        foreach (var reader in readers.Values) reader.Packets.Enqueue(new byte[] { 1 });
        using var multiplexed = new MultiplexedNpcapPacketReader(Options(), binding => readers[binding.AdapterId]);
        Assert.Equal(CapturePathStatus.Unmeasured, multiplexed.PathStatus);
        multiplexed.Open();
        var links = new List<int>();
        Assert.True(multiplexed.Read((_, link) => links.Add(link)));
        Assert.Equal(new[] { 101, 1, 0 }, links);
        Assert.False(multiplexed.Read((_, _) => Assert.Fail("No extra native packet exists.")));
        Assert.All(readers.Values, reader => { Assert.Equal(1, reader.Opens); Assert.Equal(2, reader.Reads); });
        Assert.Equal(new CapturePathStatus(3, 3, 0, false, true), multiplexed.PathStatus);
    }

    [Fact]
    public void OptionalFailureClosesItsPartialOpenAndReportsPartialCoverage()
    {
        var selected = new Reader(101);
        var optional = new Reader(1) { FailOpen = true };
        var loopback = new Reader(0);
        using var multiplexed = new MultiplexedNpcapPacketReader(Options(), binding => binding.AdapterId switch
        { "selected" => selected, "virtual" => optional, _ => loopback });

        multiplexed.Open();
        Assert.Equal(1, optional.Disposals);
        Assert.Equal(new CapturePathStatus(3, 2, 1, false, true,
            new[] { CapturePathPlan.NormalizeIdentity("virtual") }), multiplexed.PathStatus);
        multiplexed.Read((_, _) => { });
        Assert.Equal(0, optional.Reads);
        Assert.Equal(1, selected.Reads);
        Assert.Equal(1, loopback.Reads);
    }

    [Fact]
    public void FailedEthernetOpenFallsBackToWiFiAndReadsItsPackets()
    {
        var ethernet = new Reader(1) { FailOpen = true };
        var wifi = new Reader(1);
        wifi.Packets.Enqueue(new byte[] { 42 });
        var options = WiredAndWiFiOptions();
        using var multiplexed = new MultiplexedNpcapPacketReader(options, binding =>
        {
            if (binding.AdapterId == "ethernet") return ethernet;
            Assert.Equal(1, ethernet.Disposals);
            return wifi;
        });

        multiplexed.Open();

        var received = new List<byte>();
        Assert.True(multiplexed.Read((packet, _) => received.Add(packet[0])));
        Assert.Equal(new byte[] { 42 }, received);
        Assert.Equal(0, ethernet.Reads);
        Assert.Equal(1, wifi.Opens);
        Assert.Equal(new CapturePathStatus(2, 1, 1, false, false, new[] { "ethernet" }), multiplexed.PathStatus);
    }

    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public void AFailedStartOnlyTriesFallbacksInAutomaticMode(bool automatic)
    {
        var ethernet = new Reader(1) { FailOpen = true };
        var wifi = new Reader(1) { FailOpen = true };
        using var multiplexed = new MultiplexedNpcapPacketReader(WiredAndWiFiOptions(automatic),
            binding => binding.AdapterId == "ethernet" ? ethernet : wifi);

        if (automatic)
        {
            var error = Assert.Throws<CollectorException>(multiplexed.Open);
            Assert.Equal(ErrorCodes.BadRequest, error.Code);
            Assert.Equal("adapter_id", error.Field);
            Assert.Equal(CollectorTexts.CaptureStartAdapterCandidatesUnavailable().Key, error.Text?.Key);
            Assert.Equal(new CapturePathStatus(2, 0, 2, false, false, new[] { "ethernet", "wifi" }), multiplexed.PathStatus);
        }
        else
        {
            Assert.Throws<IOException>(multiplexed.Open);
        }

        Assert.Equal(1, ethernet.Disposals);
        Assert.Equal(automatic ? 1 : 0, wifi.Opens);
        Assert.Equal(wifi.Opens, wifi.Disposals);
    }

    /// <summary>
    /// Audit 2026-12-02, A1-1. The selected card missing from Npcap's device list is handed back as
    /// that refusal, in automatic mode too, so the controller retries the same card within a second;
    /// no other candidate is opened in its place. Another candidate missing from the list is only a
    /// path that could not be opened.
    /// </summary>
    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public void ASelectedCardNpcapDoesNotListRefusesTheStartWhileAnotherMissingCandidateIsSkipped(bool selectedMissing)
    {
        var ethernet = new Reader(1);
        var wifi = new Reader(1);
        (selectedMissing ? ethernet : wifi).OpenError = NpcapPacketReader.AdapterListChanged(selectedMissing ? "ethernet" : "wifi");
        using var multiplexed = new MultiplexedNpcapPacketReader(WiredAndWiFiOptions(),
            binding => binding.AdapterId == "ethernet" ? ethernet : wifi);

        if (selectedMissing)
        {
            var error = Assert.Throws<CollectorException>(multiplexed.Open);
            Assert.Equal(CollectorTexts.CaptureStartAdapterListChanged().Key, error.Text?.Key);
            Assert.Equal("adapter_id", error.Field);
            Assert.Equal(1, ethernet.Disposals);
            Assert.Equal(0, wifi.Opens);
        }
        else
        {
            multiplexed.Open();
            Assert.Equal(new CapturePathStatus(2, 1, 1, false, false, new[] { "wifi" }), multiplexed.PathStatus);
            Assert.Equal(1, wifi.Disposals);
        }
    }

    [Fact]
    public void FailedOptionalCleanupRefusesStartupAndRetainsEveryResourceForRetry()
    {
        var selected = new Reader(101);
        var optional = new Reader(1) { FailOpen = true, FailDisposeCount = 2 };
        var loopback = new Reader(0);
        var multiplexed = new MultiplexedNpcapPacketReader(Options(), binding => binding.AdapterId switch
        { "selected" => selected, "virtual" => optional, _ => loopback });
        Assert.Throws<AggregateException>(multiplexed.Open);
        Assert.Equal(0, selected.Disposals);
        Assert.Equal(0, loopback.Opens);
        Assert.Throws<AggregateException>(multiplexed.Dispose);
        Assert.Equal(1, selected.Disposals);
        Assert.Equal(2, optional.Disposals);
        multiplexed.Dispose();
        Assert.Equal(3, optional.Disposals);
        Assert.Equal(1, selected.Disposals); // Successfully closed resources are not closed again.
    }

    [Fact]
    public void ACloseFailureDoesNotPreventOtherPathsClosingAndOnlyTheRetainedPathIsRetried()
    {
        var readers = new[] { new Reader(101) { FailDisposeCount = 1 }, new Reader(1), new Reader(0) };
        var index = 0;
        var multiplexed = new MultiplexedNpcapPacketReader(Options(), _ => readers[index++]);
        multiplexed.Open();
        Assert.Throws<AggregateException>(multiplexed.Dispose);
        Assert.All(readers, reader => Assert.Equal(1, reader.Disposals));
        multiplexed.Dispose();
        Assert.Equal(new[] { 2, 1, 1 }, readers.Select(reader => reader.Disposals));
        multiplexed.Dispose();
        Assert.Equal(new[] { 2, 1, 1 }, readers.Select(reader => reader.Disposals));
    }

    [Fact]
    public void EveryPathOpensAndDrainsBeforeTheSingleOodleInitializer()
    {
        var readers = new[] { new Reader(101), new Reader(1), new Reader(0) };
        var index = 0;
        var initializeCalls = 0;
        var multiplexed = new MultiplexedNpcapPacketReader(Options(), _ => readers[index++]);
        using var monitor = new FirstPacketMonitor(Options(), (_, _, _, _) => { }, (_, _) => { }, multiplexed,
            () => Array.Empty<Machina.Infrastructure.TCPConnection>(), () =>
            {
                Interlocked.Increment(ref initializeCalls);
                Assert.All(readers, reader => { Assert.Equal(1, reader.Opens); Assert.True(reader.Reads > 0); });
            });

        monitor.Prepare();
        Assert.Equal(0, initializeCalls);
        monitor.Start();
        Assert.Equal(1, initializeCalls);
        Assert.Equal(new CapturePathStatus(3, 3, 0, false, true), monitor.PathStatus);
        monitor.Stop();
        Assert.All(readers, reader => Assert.Equal(0, reader.Disposals));
        monitor.Dispose();
        Assert.All(readers, reader => Assert.Equal(1, reader.Disposals));
    }

    [Fact]
    public void StopTimeoutRetainsEveryNativePathUntilTheOneReaderWorkerCanJoin()
    {
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        var readers = new[] { new Reader(101), new Reader(1), new Reader(0) };
        var index = 0;
        var multiplexed = new MultiplexedNpcapPacketReader(Options(), _ => readers[index++]);
        var monitor = new FirstPacketMonitor(Options(), (_, _, _, _) => { }, (_, _) => { }, multiplexed,
            () => Array.Empty<Machina.Infrastructure.TCPConnection>(), () => { }, TimeSpan.FromMilliseconds(100));
        try
        {
            monitor.Prepare(); monitor.Start();
            readers[1].OnRead = () => { entered.Set(); release.Wait(); };
            Assert.True(entered.Wait(TimeSpan.FromSeconds(2)));
            Assert.Throws<TimeoutException>(monitor.Dispose);
            Assert.All(readers, reader => Assert.Equal(0, reader.Disposals));
        }
        finally { release.Set(); monitor.Dispose(); }
        Assert.All(readers, reader => Assert.Equal(1, reader.Disposals));
    }

    /// <summary>
    /// Audit 2026-11-03, A1-2. An optional path that fails while reading -- a tunnel switched off,
    /// an adapter unplugged -- is closed and left out; the selected path keeps the capture alive.
    /// </summary>
    [Fact]
    public void AnOptionalPathThatFailsWhileReadingIsClosedAndTheOthersKeepReading()
    {
        var selected = new Reader(101);
        var optional = new Reader(1) { FailRead = true };
        var loopback = new Reader(0);
        using var multiplexed = new MultiplexedNpcapPacketReader(Options(), binding => binding.AdapterId switch
        { "selected" => selected, "virtual" => optional, _ => loopback });
        multiplexed.Open();
        var links = new List<int>();

        selected.Packets.Enqueue(new byte[] { 1 });
        Assert.True(multiplexed.Read((_, link) => links.Add(link)));
        Assert.Equal(1, optional.Disposals);
        Assert.Equal(new CapturePathStatus(3, 2, 1, false, true,
            new[] { CapturePathPlan.NormalizeIdentity("virtual") }), multiplexed.PathStatus);

        selected.Packets.Enqueue(new byte[] { 2 });
        Assert.True(multiplexed.Read((_, link) => links.Add(link)));
        Assert.Equal(1, optional.Reads);
        Assert.Equal(new[] { 101, 101 }, links);
    }

    [Fact]
    public void TheSelectedPathFailingWhileReadingStillEndsTheCapture()
    {
        var selected = new Reader(101) { FailRead = true };
        using var multiplexed = new MultiplexedNpcapPacketReader(Options(),
            binding => binding.AdapterId == "selected" ? selected : new Reader(1));
        multiplexed.Open();

        Assert.Throws<IOException>(() => multiplexed.Read((_, _) => { }));
        Assert.Equal(0, selected.Disposals);
    }

    [Fact]
    public void AFailureHandlingAnOptionalPathsPacketIsNotBlamedOnThatPath()
    {
        var optional = new Reader(1);
        optional.Packets.Enqueue(new byte[] { 1 });
        using var multiplexed = new MultiplexedNpcapPacketReader(Options(),
            binding => binding.AdapterId == "virtual" ? optional : new Reader(101));
        multiplexed.Open();

        Assert.Throws<InvalidOperationException>(() =>
            multiplexed.Read((_, _) => throw new InvalidOperationException("synthetic reassembly failure")));
        Assert.Equal(0, optional.Disposals);
        Assert.Equal(new CapturePathStatus(3, 3, 0, false, true), multiplexed.PathStatus);
    }

    [Fact]
    public void LostPacketsAreKeptPerPathAndOutliveAPathClosedWhileReading()
    {
        var selected = new Reader(101) { Dropped = 5 };
        var optional = new Reader(1) { Dropped = 7, FailRead = true };
        var loopback = new Reader(0) { Dropped = 11 };
        using var multiplexed = new MultiplexedNpcapPacketReader(Options(), binding => binding.AdapterId switch
        { "selected" => selected, "virtual" => optional, _ => loopback });
        multiplexed.Open();
        multiplexed.Read((_, _) => { });
        Assert.Equal(1, optional.Disposals);

        Assert.Equal(5, multiplexed.DroppedPacketsOn(binding => binding.AdapterId == "selected"));
        Assert.Equal(7, multiplexed.DroppedPacketsOn(binding => binding.AdapterId == "virtual"));
        Assert.Equal(0, multiplexed.DroppedPacketsOn(_ => false));
        Assert.Equal(23, multiplexed.DroppedPacketsOn(_ => true));
    }

    /// <summary>
    /// Audit 2026-11-03, A1-2. Loss on a path that never carried one of the game's connections --
    /// the loopback full of other programs' traffic, an idle tunnel -- says nothing about the game's
    /// stream, so it neither degrades the capture nor spoils its calibration evidence.
    /// </summary>
    [Fact]
    public void OnlyPathsThatCarriedAGameConnectionReportTheirLossAsTheCapturesLoss()
    {
        var readers = new Dictionary<string, Reader> { ["selected"] = new(101) { Dropped = 5 },
            ["virtual"] = new(1) { Dropped = 7 }, [CapturePathPlan.LoopbackDeviceId] = new(0) { Dropped = 11 } };
        var game = new Machina.Infrastructure.TCPConnection
        {
            LocalIP = FirstPacketTests.Address("192.0.2.10"), RemoteIP = FirstPacketTests.Address("203.0.113.5"),
            LocalPort = 50000, RemotePort = 55006, ProcessId = 42,
        };
        var multiplexed = new MultiplexedNpcapPacketReader(Options(), binding => readers[binding.AdapterId]);
        using var monitor = new FirstPacketMonitor(Options(), (_, _, _, _) => { }, (_, _) => { }, multiplexed,
            () => new[] { game }, () => { });

        monitor.Prepare();
        monitor.Start();

        // Waits on the figure itself: the counters are read lock-free (re-review 2026-11-03, RV1-7).
        Assert.True(SpinWait.SpinUntil(() => monitor.Ingress.AdapterDropped == 5, TimeSpan.FromSeconds(5)),
            monitor.Ingress.ToString());
        Assert.Equal(1, monitor.Ingress.GameConnections);
        Assert.Equal(CaptureLoss.From(monitor.Ingress), monitor.Loss);
        Volatile.Write(ref readers["selected"].Dropped, 13);
        Assert.Equal(13, monitor.Loss.AdapterDropped);
        monitor.Stop();
    }

    /// <summary>
    /// Re-review 2026-11-03, RV1-1. A path that is not the selected one but carries the game -- the
    /// game logged in over a split-tunnel adapter or a local proxy after capture started at the title
    /// screen -- is as essential as the selected one: closed after a read failure, it would leave the
    /// game unreadable with nothing to say so. Its failure ends the capture, which restarts with every
    /// path open.
    /// </summary>
    [Fact]
    public void AnOptionalPathThatCarriesTheGameEndsTheCaptureWhenItFailsWhileReading()
    {
        var readers = new Dictionary<string, Reader> { ["selected"] = new(101), ["virtual"] = new(1),
            [CapturePathPlan.LoopbackDeviceId] = new(0) };
        var game = new Machina.Infrastructure.TCPConnection
        {
            LocalIP = FirstPacketTests.Address("10.0.0.1"), RemoteIP = FirstPacketTests.Address("203.0.113.5"),
            LocalPort = 50000, RemotePort = 55006, ProcessId = 42,
        };
        using var faulted = new ManualResetEventSlim();
        var multiplexed = new MultiplexedNpcapPacketReader(Options(), binding => readers[binding.AdapterId]);
        using var monitor = new FirstPacketMonitor(Options(), (_, _, _, _) => { }, (_, _) => faulted.Set(), multiplexed,
            () => new[] { game }, () => { });

        monitor.Prepare();
        monitor.Start();
        Assert.True(SpinWait.SpinUntil(() => monitor.Ingress.GameConnections == 1, TimeSpan.FromSeconds(5)));
        readers["virtual"].FailRead = true;

        Assert.True(faulted.Wait(TimeSpan.FromSeconds(5)), "a failed path carrying the game was closed silently");
        Assert.Equal(0, readers["virtual"].Disposals);
        Assert.Equal(new CapturePathStatus(3, 3, 0, false, true), monitor.PathStatus);
    }

    /// <summary>
    /// Owner 2026-12-03. A card that comes up mid-session joins the running reader: the paths already
    /// open are neither closed nor reopened, the session is told the new path before it opens, and the
    /// new path is polled with its own link type.
    /// </summary>
    [Fact]
    public void ACardAddedMidSessionIsPolledBesideTheOpenPathsWithoutReopeningThem()
    {
        var ethernet = new Reader(1);
        var wifi = new Reader(1);
        var tunnel = new Reader(12);
        tunnel.Packets.Enqueue(new byte[] { 7 });
        using var multiplexed = new MultiplexedNpcapPacketReader(WiredAndWiFiOptions(), binding => binding.AdapterId switch
        { "ethernet" => ethernet, "wifi" => wifi, _ => tunnel });
        multiplexed.Open();
        var admittedBeforeOpen = false;

        var planned = multiplexed.Extend(new[] { Tunnel() }, accepted =>
            admittedBeforeOpen = tunnel.Opens == 0 && accepted.Single().AdapterId == "tunnel");

        Assert.True(admittedBeforeOpen);
        Assert.Equal("tunnel", Assert.Single(planned!).AdapterId);
        var links = new List<int>();
        Assert.True(multiplexed.Read((_, link) => links.Add(link)));
        Assert.Equal(new[] { 12 }, links);
        Assert.All(new[] { ethernet, wifi, tunnel }, reader => { Assert.Equal(1, reader.Opens); Assert.Equal(0, reader.Disposals); });
        Assert.Equal(new CapturePathStatus(3, 3, 0, false, false), multiplexed.PathStatus);
        multiplexed.Dispose();
        Assert.Equal(1, tunnel.Disposals);
    }

    /// <summary>
    /// Owner 2026-12-03. A card Npcap does not list yet is left out of the plan, so the next inspection
    /// offers it again; one that is listed and still fails to open is planned as a closed path, the way
    /// a candidate that failed at startup is.
    /// </summary>
    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public void AnAddedCardThatDoesNotOpenIsOfferedAgainOnlyWhenNpcapDidNotListIt(bool unlisted)
    {
        var tunnel = new Reader(12);
        if (unlisted) tunnel.OpenError = NpcapPacketReader.AdapterListChanged("tunnel");
        else tunnel.FailOpen = true;
        using var multiplexed = new MultiplexedNpcapPacketReader(WiredAndWiFiOptions(),
            binding => binding.AdapterId == "tunnel" ? tunnel : new Reader(1));
        multiplexed.Open();

        var planned = multiplexed.Extend(new[] { Tunnel() });

        Assert.Equal(1, tunnel.Disposals);
        if (unlisted)
        {
            Assert.Empty(planned!);
            Assert.Equal(new CapturePathStatus(2, 2, 0, false, false), multiplexed.PathStatus);
        }
        else
        {
            Assert.Single(planned!);
            Assert.Equal(new CapturePathStatus(3, 2, 1, false, false, new[] { "tunnel" }), multiplexed.PathStatus);
        }
    }

    [Fact]
    public void ACardIsOnlyAddedToAnOpenAutomaticReaderAndNeverAsADuplicateLoopbackOrNinthPath()
    {
        var creates = 0;
        INpcapPacketReader Create(CaptureInterfaceBinding _) { creates++; return new Reader(1); }
        using var manual = new MultiplexedNpcapPacketReader(WiredAndWiFiOptions(automatic: false), Create);
        Assert.Null(manual.Extend(new[] { Tunnel() }));
        manual.Open();
        Assert.Null(manual.Extend(new[] { Tunnel() }));
        var automatic = new MultiplexedNpcapPacketReader(WiredAndWiFiOptions(), Create);
        automatic.Open();
        var opened = creates;

        Assert.Null(automatic.Extend(new[] { new CaptureInterfaceBinding("WIFI", new[] { IPAddress.Parse("192.0.2.12") }, false) }));
        Assert.Null(automatic.Extend(new[] { new CaptureInterfaceBinding(CapturePathPlan.LoopbackDeviceId, new[] { IPAddress.Loopback }, true) }));
        Assert.Null(automatic.Extend(Enumerable.Range(0, 7).Select(index =>
            new CaptureInterfaceBinding($"card{index}", new[] { IPAddress.Parse($"10.9.{index}.1") }, false)).ToArray()));
        Assert.Null(automatic.Extend(new[] { new CaptureInterfaceBinding("tunnel", Array.Empty<IPAddress>(), false) }));
        automatic.Dispose();
        Assert.Null(automatic.Extend(new[] { Tunnel() }));
        Assert.Equal(opened, creates);
    }

    /// <summary>
    /// Owner 2026-12-03. Through the monitor, the added card's addresses reach the reassembler: a game
    /// connection over the new card is counted as the game's, which no frame of it could be before.
    /// </summary>
    [Fact]
    public void AMonitorAdmitsTheAddressesOfACardAddedMidSession()
    {
        var readers = new Dictionary<string, Reader> { ["ethernet"] = new(1), ["wifi"] = new(1), ["tunnel"] = new(12) };
        var game = new Machina.Infrastructure.TCPConnection
        {
            LocalIP = FirstPacketTests.Address("198.18.0.1"), RemoteIP = FirstPacketTests.Address("203.0.113.5"),
            LocalPort = 50000, RemotePort = 55006, ProcessId = 42,
        };
        var multiplexed = new MultiplexedNpcapPacketReader(WiredAndWiFiOptions(), binding => readers[binding.AdapterId]);
        using var monitor = new FirstPacketMonitor(WiredAndWiFiOptions(), (_, _, _, _) => { }, (_, _) => { }, multiplexed,
            () => new[] { game }, () => { });
        Assert.Null(monitor.ExtendPaths(new[] { Tunnel() }));

        monitor.Prepare();
        monitor.Start();
        Assert.Equal("tunnel", Assert.Single(monitor.ExtendPaths(new[] { Tunnel() })!).AdapterId);

        Assert.True(SpinWait.SpinUntil(() => monitor.Ingress.GameConnections == 1, TimeSpan.FromSeconds(5)),
            monitor.Ingress.ToString());
        Assert.Equal(new CapturePathStatus(3, 3, 0, false, false), monitor.PathStatus);
        monitor.Stop();
    }

    [Fact]
    public void DuplicateNativeIdentitiesAreRefusedBeforeAnyOpen()
    {
        var options = Options();
        var duplicate = options.PathPlan!.Bindings[0];
        options = options with { PathPlan = options.PathPlan with { Bindings = new[] { duplicate, duplicate } } };
        var creates = 0;
        using var multiplexed = new MultiplexedNpcapPacketReader(options, _ => { creates++; return new Reader(101); });
        Assert.Throws<InvalidOperationException>(multiplexed.Open);
        Assert.Equal(0, creates);
    }

    private static CaptureStartOptions WiredAndWiFiOptions(bool automatic = true) =>
        new("paths", 42, IPAddress.Parse("192.0.2.10"), "ethernet", OodleMode.LibraryTcp, null, null)
        {
            PathPlan = new(new[] {
                new CaptureInterfaceBinding("ethernet", new[] { IPAddress.Parse("192.0.2.10") }, false),
                new CaptureInterfaceBinding("wifi", new[] { IPAddress.Parse("192.0.2.11") }, false) }, automatic, false),
        };

    private static CaptureInterfaceBinding Tunnel() => new("tunnel", new[] { IPAddress.Parse("198.18.0.1") }, false);

    private static CaptureStartOptions Options() => new("paths", 42, IPAddress.Parse("192.0.2.10"),
        "selected", OodleMode.LibraryTcp, null, null)
    {
        PathPlan = new(new[] {
            new CaptureInterfaceBinding("selected", new[] { IPAddress.Parse("192.0.2.10") }, false),
            new CaptureInterfaceBinding("virtual", new[] { IPAddress.Parse("10.0.0.1"), IPAddress.Parse("10.0.0.2") }, false),
            new CaptureInterfaceBinding(CapturePathPlan.LoopbackDeviceId, new[] { IPAddress.Loopback }, true) }, true, false),
    };

    private sealed class Reader(int linkType) : INpcapPacketReader
    {
        public readonly ConcurrentQueue<byte[]> Packets = new();
        public int Opens, Reads, Disposals;
        public bool FailOpen;
        public Exception? OpenError;
        public volatile bool FailRead;
        public int FailDisposeCount;
        public long Dropped;
        public Action? OnRead;
        public long DroppedPackets => Volatile.Read(ref Dropped);
        public void Open()
        {
            Opens++;
            if (OpenError is { } error) throw error;
            if (FailOpen) throw new IOException("Synthetic partial open failure.");
        }
        public bool Read(NpcapPacketReceiver receive)
        {
            Interlocked.Increment(ref Reads);
            Volatile.Read(ref OnRead)?.Invoke();
            if (FailRead) throw new IOException("Synthetic adapter removed while reading.");
            if (!Packets.TryDequeue(out var bytes)) return false;
            receive(bytes, linkType);
            return true;
        }
        public void Dispose()
        {
            Disposals++;
            if (Disposals <= FailDisposeCount) throw new IOException("Synthetic close failure.");
        }
    }
}
