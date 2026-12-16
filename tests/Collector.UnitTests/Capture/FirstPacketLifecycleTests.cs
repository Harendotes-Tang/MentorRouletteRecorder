using System.Collections.Concurrent;
using System.Net;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Contracts.Texts;

namespace MentorRecorder.Collector.UnitTests;

public sealed class FirstPacketLifecycleTests
{
    private static CaptureStartOptions Options => new("synthetic", 42, IPAddress.Parse("192.0.2.10"),
        null, OodleMode.LibraryTcp, null, null);

    [Fact]
    public void RepeatedIngressExpiryDoesNotAllocateAConnectionSnapshot()
    {
        var buffer = new FirstPacketBuffer(FirstPacketTests.Local, 42, _ => new FirstPacketTests.Sink(),
            clock: () => TimeSpan.Zero);
        try
        {
            for (ushort port = 41000; port < 41128; port++)
                buffer.Offer(FirstPacketTests.Packet(false, 100, 2, port: port), 101);
            buffer.Pump(Array.Empty<Machina.Infrastructure.TCPConnection>());
            // Warm the real ingress/idle paths without payload allocation or advancing expiry.
            for (var i = 0; i < 100; i++)
            {
                buffer.Offer(ReadOnlySpan<byte>.Empty, 101);
                buffer.Tick();
            }
            var before = GC.GetAllocatedBytesForCurrentThread();
            for (var i = 0; i < 1000; i++)
            {
                buffer.Offer(ReadOnlySpan<byte>.Empty, 101);
                buffer.Tick();
            }
            var allocated = GC.GetAllocatedBytesForCurrentThread() - before;
            Assert.True(allocated <= 1024, $"Expiry scans allocated {allocated} bytes for unchanged connections.");
            Assert.Equal(128, buffer.Usage.Tuples);
            Assert.Equal(0, buffer.Counters.ExpiredStreams);
        }
        finally { buffer.Stop(); }
    }

    [Fact]
    public void OneExpiryScanRemovesAllExpiredConnectionsAndRetainsFreshAndOwnedConnections()
    {
        var now = TimeSpan.Zero;
        var buffer = new FirstPacketBuffer(FirstPacketTests.Local, 42, _ => new FirstPacketTests.Sink(),
            clock: () => now);
        try
        {
            for (ushort port = 41000; port < 41004; port++)
                buffer.Offer(FirstPacketTests.Packet(false, 100, 2, port: port), 101);
            buffer.Pump(new[] { FirstPacketTests.Owned(41003) });
            now = TimeSpan.FromSeconds(25);
            for (ushort port = 41004; port < 41006; port++)
                buffer.Offer(FirstPacketTests.Packet(false, 100, 2, port: port), 101);

            now = TimeSpan.FromSeconds(30);
            buffer.Tick();
            Assert.Equal(3, buffer.Counters.ExpiredStreams);
            Assert.Equal(3, buffer.Usage.Tuples);

            now = TimeSpan.FromSeconds(55);
            buffer.Tick();
            Assert.Equal(5, buffer.Counters.ExpiredStreams);
            Assert.Equal(1, buffer.Usage.Tuples);
            Assert.Null(buffer.Failure);
        }
        finally { buffer.Stop(); }
    }

    [Fact]
    public void PrepareDrainsBeforeOodleAndStartReplaysTheRealBundleExactlyOnce()
    {
        using var delivered = new ManualResetEventSlim();
        using var readAll = new ManualResetEventSlim();
        var reader = new Reader();
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 100, 2));
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 101, 24, FirstPacketTests.Bundle(0x1234)));
        reader.OnEmpty = readAll.Set;
        var count = 0;
        using var monitor = new FirstPacketMonitor(Options, (_, _, _, _) =>
            { Interlocked.Increment(ref count); delivered.Set(); }, (_, _) => { }, reader,
            () => new[] { FirstPacketTests.Owned() }, () =>
            {
                Assert.True(readAll.Wait(TimeSpan.FromSeconds(2)));
                Assert.Equal(0, Volatile.Read(ref count));
                Assert.True(reader.Reads > 0);
            });
        monitor.Prepare();
        Assert.Equal(0, Volatile.Read(ref count));
        monitor.Start();
        Assert.True(delivered.Wait(TimeSpan.FromSeconds(2)));
        monitor.Stop();
        Assert.Equal(1, count);
        Assert.False(reader.Disposed);
        monitor.Dispose();
        Assert.True(reader.Disposed);
    }

    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public void SourceRollsBackPreparedReaderWhenOpenOrOodleInitializationFails(bool openFailure)
    {
        var reader = new Reader { FailOpen = openFailure };
        FirstPacketMonitor? monitor = null;
        using var source = new MachinaCaptureSource(options => monitor = new FirstPacketMonitor(options,
            (_, _, _, _) => { }, (_, _) => { }, reader, () => Array.Empty<Machina.Infrastructure.TCPConnection>(),
            () => throw new IOException("synthetic Oodle initialization failure")));
        // The double's own failure, translated: any exception at all passed for it, a NullReferenceException before the
        // reader was ever opened included (R4, L-M1).
        var refusal = Assert.Throws<CollectorException>(() => source.Start(Options, new NullCaptureObserver()));
        Assert.Equal(openFailure ? "open failure" : "synthetic Oodle initialization failure",
            Assert.IsType<IOException>(refusal.InnerException).Message);
        Assert.False(source.IsRunning);
        Assert.True(reader.Disposed);
        var reads = reader.Reads;
        Assert.True(reader.OpenCalled);
        if (!openFailure) Assert.True(reads > 0);
        Assert.NotNull(monitor);
    }

    /// <summary>
    /// Audit 2026-10-03, OA-9. "Connections the game already held" means connections whose
    /// handshake this capture cannot have seen. Counted before the device is open, a connection
    /// opened in between is neither counted nor captured, and the capture claims a clean start.
    /// </summary>
    [Fact]
    public void PreexistingConnectionsAreCountedOnlyOnceTheDeviceIsOpen()
    {
        var monitor = new PreparingMonitor();
        bool? openWhenCounted = null;
        using var source = new MachinaCaptureSource(_ => monitor,
            (_, _) => { openWhenCounted = monitor.Prepared; return 3; });

        source.Start(Options, new NullCaptureObserver());

        Assert.True(openWhenCounted);
        Assert.Equal(3, source.PreexistingTcpConnections);
    }

    private sealed class PreparingMonitor : IMachinaMonitor
    {
        public bool Prepared;
        public void Prepare() => Prepared = true;
        public void Start() { }
        public void Stop() { }
        public void DetachCallbacks() { }
        public void Dispose() { }
    }

    [Fact]
    public void StopTimeoutRetainsNativeResourcesAndBlocksRestartUntilReaderJoins()
    {
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        var reader = new Reader();
        reader.OnEmpty = () => { if (reader.Reads > 1) { entered.Set(); release.Wait(); } };
        var monitor = new FirstPacketMonitor(Options, (_, _, _, _) => { }, (_, _) => { }, reader,
            () => Array.Empty<Machina.Infrastructure.TCPConnection>(), () => { }, TimeSpan.FromMilliseconds(100));
        var source = new MachinaCaptureSource(_ => monitor);
        try
        {
            source.Start(Options, new NullCaptureObserver());
            Assert.True(entered.Wait(TimeSpan.FromSeconds(2)));
            Assert.Throws<TimeoutException>(source.Stop);
            Assert.True(source.IsRunning);
            Assert.False(reader.Disposed);
            // Refused because the retained monitor still runs, not because of whatever else went wrong (R4, L-M1).
            Assert.Equal(ErrorCodes.CaptureAlreadyRunning,
                Assert.Throws<CollectorException>(() => source.Start(Options, new NullCaptureObserver())).Code);
        }
        finally { release.Set(); source.Dispose(); }
        Assert.False(source.IsRunning);
        Assert.True(reader.Disposed);
    }

    [Fact]
    public void StopTimeoutAlsoRetainsResourcesWhileDecoderWorkerIsActive()
    {
        using var entered = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim();
        var reader = new Reader();
        var monitor = new FirstPacketMonitor(Options, (_, _, _, _) => { }, (_, _) => { }, reader,
            () => { entered.Set(); release.Wait(); return Array.Empty<Machina.Infrastructure.TCPConnection>(); },
            () => { }, TimeSpan.FromMilliseconds(100));
        try
        {
            monitor.Prepare(); monitor.Start();
            Assert.True(entered.Wait(TimeSpan.FromSeconds(2)));
            Assert.Throws<TimeoutException>(monitor.Dispose);
            Assert.False(reader.Disposed);
        }
        finally { release.Set(); monitor.Dispose(); }
        Assert.True(reader.Disposed);
    }

    [Fact]
    public void ReaderFailureStopsFutureDecodingAndReportsOneSanitizedFault()
    {
        using var failed = new ManualResetEventSlim();
        var reader = new Reader();
        var faults = new ConcurrentQueue<(string Reason, Exception? Error)>();
        using var monitor = new FirstPacketMonitor(Options, (_, _, _, _) => { }, (reason, error) =>
            { faults.Enqueue((reason.Chinese, error)); failed.Set(); }, reader,
            () => Array.Empty<Machina.Infrastructure.TCPConnection>(), () => { });
        monitor.Prepare(); monitor.Start();
        reader.FailRead = true;
        Assert.True(failed.Wait(TimeSpan.FromSeconds(2)));
        monitor.Stop();
        var fault = Assert.Single(faults);
        Assert.DoesNotContain("192.0.2.10", fault.Reason);
        Assert.DoesNotContain("deadbeef", fault.Reason);
        // Review 2026-12-14, item 9: the sentence stays fixed, and what failed reaches the local log beside it.
        Assert.IsType<IOException>(fault.Error);
    }

    /// <summary>
    /// Review 2026-12-14, item 9. A connection table that cannot be read faults the capture only after a run of
    /// failures; the first of the run is logged with its reason, so one that clears by itself is not silent, and the
    /// fault that ends the run carries the exception.
    /// </summary>
    [Fact]
    public void AnUnreadableConnectionTableIsLoggedAtOnceAndItsFaultCarriesTheReason()
    {
        using var root = new TempDirectory("ConnectionTable");
        using var logger = new MentorRecorder.Collector.Diagnostics.RotatingFileLogger(
            root.Combine("logs"), new TestClock(DateTimeOffset.UnixEpoch.AddYears(56)));
        using var failed = new ManualResetEventSlim();
        Exception? faultError = null;
        using var monitor = new FirstPacketMonitor(Options, (_, _, _, _) => { }, (_, error) =>
            { faultError = error; failed.Set(); }, new Reader(),
            () => throw new InvalidOperationException("synthetic table failure"), () => { }, logger: logger);
        monitor.Prepare(); monitor.Start();

        Assert.True(failed.Wait(TimeSpan.FromSeconds(10)));
        monitor.Stop();

        Assert.IsType<InvalidOperationException>(faultError);
        Assert.Single(File.ReadAllLines(logger.CurrentPath), line =>
            line.Contains("connection_table_read_failed", StringComparison.Ordinal) &&
            line.Contains("InvalidOperationException", StringComparison.Ordinal));
    }

    /// <summary>
    /// Review finding R-2. The CN client keeps three decoded connections open at once -- lobby,
    /// zone and chat -- and the chat server drops and reconnects on its own schedule. Only the
    /// end of the last connection still delivering may be reported: treating any connection
    /// that ever delivered a message as a loss turns an ordinary cleared duty into a permanent
    /// DISCONNECTED record while the zone connection is undisturbed.
    /// </summary>
    [Fact]
    public void OnlyTheEndOfTheLastDeliveringConnectionIsReportedAsALostConnection()
    {
        var reader = new Reader();
        var closures = 0;
        var delivered = 0;
        using var monitor = new FirstPacketMonitor(
            Options,
            (_, _, _, _) => Interlocked.Increment(ref delivered),
            (_, _) => { },
            reader,
            () => new[] { FirstPacketTests.Owned(), FirstPacketTests.Owned(41001) },
            () => { },
            connectionClosed: () => Interlocked.Increment(ref closures));

        // Two owned connections, each decoding something.
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 100, 2));
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 101, 24, FirstPacketTests.Bundle(0x1111)));
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 200, 2, port: 41001));
        reader.Packets.Enqueue(
            FirstPacketTests.Packet(false, 201, 24, FirstPacketTests.Bundle(0x2222), port: 41001));

        monitor.Prepare();
        monitor.Start();
        Poll.Until(() => Volatile.Read(ref delivered) >= 2, "both connections deliver");

        // The chat connection goes away. The zone connection is still carrying the run, so
        // nothing about the run has been lost.
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 277, 1, port: 41001));
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 177, 24, FirstPacketTests.Bundle(0x3333)));
        Poll.Until(() => Volatile.Read(ref delivered) >= 3, "the surviving connection keeps decoding");
        Assert.Equal(0, Volatile.Read(ref closures));

        // The last one ends: the game has stopped talking.
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 253, 1));
        Poll.Until(() => Volatile.Read(ref closures) == 1, "the last connection ending is reported");

        monitor.Stop();
        Assert.Equal(1, Volatile.Read(ref closures));
    }

    /// <summary>
    /// 2026-12-06: the game process's own HTTP and HTTPS connections (components inside the client
    /// open them at the title screen already) are not the game's connections. Listed as the game's,
    /// they counted towards game_connections before the player had logged in, which the health
    /// verdicts read as a client that is talking (NetworkPathDiagnosticsTests has the table side).
    /// </summary>
    [Fact]
    public void WebConnectionsOfTheGameProcessAreNotCountedAsTheGamesConnections()
    {
        Machina.Infrastructure.TCPConnection Web(ushort localPort, ushort remotePort) => new()
        {
            LocalIP = FirstPacketTests.Local, LocalPort = localPort,
            RemoteIP = FirstPacketTests.Remote, RemotePort = remotePort, ProcessId = 42,
        };
        using var monitor = new FirstPacketMonitor(Options, (_, _, _, _) => { }, (_, _) => { }, new Reader(),
            () => new[] { Web(41001, 443), FirstPacketTests.Owned(), Web(41002, 80) }, () => { });

        monitor.Prepare();
        monitor.Start();
        Poll.Until(() => monitor.Ingress.GameConnectionsNow > 0, "the decode loop reads the connection table");

        Assert.Equal(1, monitor.Ingress.GameConnectionsNow);
        Assert.Equal(1, monitor.Ingress.GameConnections);
        monitor.Stop();
    }

    /// <summary>
    /// A connection a server inside the game process accepted (its local port is one the game
    /// listens on, here a listener on 0.0.0.0 that only the system table shows) and a socket that
    /// is not connected at all are not the game's connections either (review 2026-12-06).
    /// </summary>
    [Fact]
    public void ConnectionsAcceptedByAServerInsideTheGameAreNotCountedAsTheGamesConnections()
    {
        Machina.Infrastructure.TCPConnection Row(ushort localPort, uint remote, ushort remotePort) => new()
        {
            LocalIP = FirstPacketTests.Local, LocalPort = localPort,
            RemoteIP = remote, RemotePort = remotePort, ProcessId = 42,
        };
        using var monitor = new FirstPacketMonitor(Options, (_, _, _, _) => { }, (_, _) => { }, new Reader(),
            () => new[] { Row(10501, FirstPacketTests.Remote, 52001), FirstPacketTests.Owned(), Row(41009, 0, 0) },
            () => { }, listeningPorts: () => new ushort[] { 10501 });

        monitor.Prepare();
        monitor.Start();
        Poll.Until(() => monitor.Ingress.GameConnectionsNow > 0, "the decode loop reads the connection table");

        Assert.Equal(1, monitor.Ingress.GameConnectionsNow);
        Assert.Equal(1, monitor.Ingress.GameConnections);
        monitor.Stop();
    }

    /// <summary>
    /// A server a plugin starts at the title screen can accept its first connection within the
    /// second between two readings of the listening ports, and one pump that counts it as the
    /// game's keeps it counted for the session (review 2026-12-06). A connection the loop has not
    /// seen before has the ports read again in the same tick. When that very reading fails, the last
    /// answer cannot know the new server: the connection waits for the next reading rather than
    /// being counted on the stale one (audit 2026-12-06, A3-1).
    /// </summary>
    /// <param name="triggerReadingFails">Whether the reading taken on the tick the connection appears throws.</param>
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void AConnectionToAServerStartedBetweenReadingsIsNeverCounted(bool triggerReadingFails)
    {
        var accepted = new Machina.Infrastructure.TCPConnection
        {
            LocalIP = FirstPacketTests.Local, LocalPort = 10501,
            RemoteIP = FirstPacketTests.Remote, RemotePort = 52001, ProcessId = 42,
        };
        var started = 0;
        var listed = 0;
        var failed = 0;
        var tablesRead = 0;
        IReadOnlyCollection<ushort> Listening()
        {
            // The server starts when its first connection is listed, never before.
            if (Volatile.Read(ref listed) == 0) return Array.Empty<ushort>();
            if (triggerReadingFails && Interlocked.Exchange(ref failed, 1) == 0)
                throw new InvalidOperationException("System IPv4 TCP table is not available.");
            return new ushort[] { 10501 };
        }
        using var monitor = new FirstPacketMonitor(Options, (_, _, _, _) => { }, (_, _) => { }, new Reader(), () =>
        {
            Interlocked.Increment(ref tablesRead);
            if (Volatile.Read(ref started) == 0) return new[] { FirstPacketTests.Owned() };
            Volatile.Write(ref listed, 1);
            return new[] { FirstPacketTests.Owned(), accepted };
        }, () => { }, listeningPorts: Listening);

        monitor.Prepare();
        monitor.Start();
        Poll.Until(() => monitor.Ingress.GameConnectionsNow > 0, "the decode loop reads the connection table");
        Volatile.Write(ref started, 1);
        var after = Volatile.Read(ref tablesRead);
        Poll.Until(() => Volatile.Read(ref tablesRead) >= after + 3, "a few more pumps after the server started");

        Assert.Equal(1, monitor.Ingress.GameConnections);
        monitor.Stop();
    }

    /// <summary>
    /// Re-review 2026-12-06, RV-COL-2. Once the bounded list of seen connections is cleared, every row
    /// is listed as new again, the game's decoding stream too. When the listening-port readings fail
    /// from then on, that stream -- handed to the buffer at the previous tick -- is not held back:
    /// held back for the twenty failed readings, it would stay unclaimed past the second after which
    /// the buffer counts it as ended, and it would never decode again in that session.
    /// </summary>
    [Fact]
    public void ADecodingStreamIsNotHeldBackWhenTheListOfSeenConnectionsIsCleared()
    {
        var reader = new Reader();
        var delivered = 0;
        var closures = 0;
        var churn = 0;
        var failing = 0;
        var tablesRead = 0;
        // Web connections (port 443) the client churned through: never the game's, but listed all the same.
        var churned = Enumerable.Range(0, FirstPacketMonitor.MaxListedConnections)
            .Select(index => new Machina.Infrastructure.TCPConnection
            {
                LocalIP = FirstPacketTests.Local, LocalPort = (ushort)(20000 + index),
                RemoteIP = FirstPacketTests.Remote, RemotePort = 443, ProcessId = 42,
            }).ToArray();
        IReadOnlyCollection<ushort> Listening()
        {
            if (Volatile.Read(ref failing) == 0) return Array.Empty<ushort>();
            // A slow failed reading, as of a table still growing: twenty held-back ticks outlast the second.
            Thread.Sleep(20);
            throw new InvalidOperationException("System IPv4 TCP table is growing.");
        }
        using var monitor = new FirstPacketMonitor(
            Options,
            (_, _, _, _) => Interlocked.Increment(ref delivered),
            (_, _) => { },
            reader,
            () =>
            {
                Interlocked.Increment(ref tablesRead);
                return Interlocked.Exchange(ref churn, 0) == 1
                    ? new[] { FirstPacketTests.Owned() }.Concat(churned).ToArray()
                    : new[] { FirstPacketTests.Owned() };
            },
            () => { },
            connectionClosed: () => Interlocked.Increment(ref closures),
            listeningPorts: Listening);
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 100, 2));
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 101, 24, FirstPacketTests.Bundle(0x1111)));
        monitor.Prepare();
        monitor.Start();
        Poll.Until(() => Volatile.Read(ref delivered) >= 1, "the stream decodes");

        Volatile.Write(ref failing, 1);
        Volatile.Write(ref churn, 1);
        Poll.Until(() => Volatile.Read(ref churn) == 0, "the churned table was read");
        var after = Volatile.Read(ref tablesRead);
        Poll.Until(() => Volatile.Read(ref tablesRead) >= after + 30, "well past twenty failed readings");

        Assert.Equal(0, Volatile.Read(ref closures));
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 177, 24, FirstPacketTests.Bundle(0x2222)));
        Poll.Until(() => Volatile.Read(ref delivered) >= 2, "the stream keeps decoding");
        monitor.Stop();
    }

    /// <summary>
    /// Audit 2026-10-03, OA-3. Machina's ProcessTCPInfo throws when GetExtendedTcpTable fails.
    /// One such reading must neither end the capture -- that ends the duty in flight and the
    /// restart attaches mid-connection -- nor end the game's stream; only a table that stays
    /// unreadable is a fault.
    /// </summary>
    [Fact]
    public void OneUnreadableConnectionTableNeitherFaultsTheCaptureNorEndsTheStream()
    {
        var reader = new Reader();
        var faults = new ConcurrentQueue<string>();
        var closures = 0;
        var delivered = 0;
        var failNext = 0;
        using var monitor = new FirstPacketMonitor(
            Options,
            (_, _, _, _) => Interlocked.Increment(ref delivered),
            (reason, _) => faults.Enqueue(reason.Chinese),
            reader,
            () => Interlocked.Exchange(ref failNext, 0) == 1
                ? throw new System.ComponentModel.Win32Exception(122, "simulated TCP table failure")
                : new[] { FirstPacketTests.Owned() },
            () => { },
            connectionClosed: () => Interlocked.Increment(ref closures));
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 100, 2));
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 101, 24, FirstPacketTests.Bundle(0x1111)));
        monitor.Prepare();
        monitor.Start();
        Poll.Until(() => Volatile.Read(ref delivered) >= 1, "the stream decodes");

        Interlocked.Exchange(ref failNext, 1);
        Poll.Until(() => Volatile.Read(ref failNext) == 0, "the failing reading was taken");
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 177, 24, FirstPacketTests.Bundle(0x2222)));
        Poll.Until(() => Volatile.Read(ref delivered) >= 2, "the stream keeps decoding");

        monitor.Stop();
        Assert.Empty(faults);
        Assert.Equal(0, Volatile.Read(ref closures));
    }

    /// <summary>
    /// Audit 2026-10-03, CS3a-X1. A direction the buffer gives up is forwarded with its own
    /// connection, whichever connection that is and while the others still decode: whether the
    /// loss touches the run is the parser's question, and it needs to know which connection to ask
    /// it about.
    /// </summary>
    [Fact]
    public void AnAbandonedDirectionIsForwardedWithItsOwnConnection()
    {
        var reader = new Reader();
        var delivered = new ConcurrentQueue<(string Key, ushort Opcode)>();
        var damaged = new ConcurrentQueue<(string Key, bool Inbound)>();
        using var monitor = new FirstPacketMonitor(
            Options,
            (stream, _, bytes, _) => delivered.Enqueue((stream.Key, FirstPacketTests.Opcode(bytes))),
            (_, _) => { },
            reader,
            () => new[] { FirstPacketTests.Owned(), FirstPacketTests.Owned(41001) },
            () => { },
            directionDamaged: (key, inbound) => damaged.Enqueue((key, inbound)));
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 100, 2));
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 101, 24, FirstPacketTests.Bundle(0x1111)));
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 200, 2, port: 41001));
        reader.Packets.Enqueue(
            FirstPacketTests.Packet(false, 201, 24, FirstPacketTests.Bundle(0x2222), port: 41001));
        monitor.Prepare();
        monitor.Start();
        Poll.Until(() => delivered.Count >= 2, "both connections deliver");

        // Half the sequence space ahead of what the second connection expects next (277): that
        // direction cannot be followed any more. The first connection is untouched.
        reader.Packets.Enqueue(
            FirstPacketTests.Packet(false, 0x80000115u, 24, FirstPacketTests.Bundle(0x3333), port: 41001));
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 177, 24, FirstPacketTests.Bundle(0x4444)));
        Poll.Until(() => !damaged.IsEmpty && delivered.Count >= 3, "the loss is reported, the rest decodes");

        monitor.Stop();
        var (firstKey, _) = Assert.Single(delivered, item => item.Opcode == 0x1111);
        var (secondKey, _) = Assert.Single(delivered, item => item.Opcode == 0x2222);
        Assert.NotEqual(firstKey, secondKey);
        Assert.Equal(firstKey, Assert.Single(delivered, item => item.Opcode == 0x4444).Key);
        Assert.Equal((secondKey, false), Assert.Single(damaged));
    }

    /// <summary>A table that stays unreadable is still a fault: ownership can no longer be confirmed.</summary>
    [Fact]
    public void AConnectionTableThatStaysUnreadableStillFaultsTheCapture()
    {
        using var failed = new ManualResetEventSlim();
        var reader = new Reader();
        using var monitor = new FirstPacketMonitor(Options, (_, _, _, _) => { }, (_, _) => failed.Set(), reader,
            () => throw new System.ComponentModel.Win32Exception(122, "simulated TCP table failure"), () => { });
        monitor.Prepare();
        monitor.Start();
        Assert.True(failed.Wait(TimeSpan.FromSeconds(10)));
        monitor.Stop();
    }

    /// <summary>
    /// Review 2026-12-16, M2. A stack honours a reset only at exactly the sequence it expects next (RFC 5961): one
    /// behind what the direction has delivered, or half the sequence space away, the game ignores and goes on talking;
    /// accelerators and firewalls inject such resets. Taken as the end of the stream it ended the duty in flight, and one
    /// far enough away gave its direction up. It is ignored and counted, and the stream keeps decoding.
    /// </summary>
    /// <param name="resetAt">Wire sequence of the reset; the direction expects 177 next.</param>
    [Theory]
    [InlineData(150u)] // inside what the direction has already delivered
    [InlineData(177u + 0x80000000u)] // half the sequence space away
    public void AResetBehindTheExpectedSequenceIsIgnoredAndCounted(uint resetAt)
    {
        var messages = new List<ushort>();
        var ended = 0;
        var buffer = DecodingStream(messages, () => ended++);

        buffer.Offer(FirstPacketTests.Packet(false, resetAt, 0x14), 101);
        buffer.Pump(new[] { FirstPacketTests.Owned() });
        buffer.Offer(FirstPacketTests.Packet(false, 177, 24, FirstPacketTests.Bundle(2)), 101);
        buffer.Pump(new[] { FirstPacketTests.Owned() });

        Assert.Equal(new ushort[] { 1, 2 }, messages);
        Assert.Equal(0, ended);
        Assert.Equal(1, buffer.Counters.DroppedNoStream);
        Assert.Equal(0, buffer.Counters.DamagedGameDirections);
    }

    /// <summary>
    /// Review 2026-12-16, M2. A reset ahead of the expected sequence waits its turn. Once the segment in front of it is
    /// decoded it is either exactly the sequence expected - a reset the capture saw before the last segment, which ends
    /// the stream - or the data has gone past it, which the game's stack would not have honoured either.
    /// </summary>
    /// <param name="resetAt">Wire sequence of the reset; the direction expects 177 next, and 253 after one more bundle.</param>
    /// <param name="ends">Whether the reset is exact when its turn comes.</param>
    [Theory]
    [InlineData(253u, true)] // just after the segment in front of it
    [InlineData(200u, false)] // inside that segment
    public void AResetAheadOfTheExpectedSequenceEndsTheStreamOnlyIfItIsExactWhenItsTurnComes(uint resetAt, bool ends)
    {
        var messages = new List<ushort>();
        var ended = 0;
        var buffer = DecodingStream(messages, () => ended++);

        buffer.Offer(FirstPacketTests.Packet(false, resetAt, 0x14), 101);
        buffer.Offer(FirstPacketTests.Packet(false, 177, 24, FirstPacketTests.Bundle(2)), 101);
        buffer.Pump(new[] { FirstPacketTests.Owned() });
        if (!ends)
        {
            buffer.Offer(FirstPacketTests.Packet(false, 253, 24, FirstPacketTests.Bundle(3)), 101);
            buffer.Pump(new[] { FirstPacketTests.Owned() });
        }

        Assert.Equal(ends ? new ushort[] { 1, 2 } : new ushort[] { 1, 2, 3 }, messages);
        Assert.Equal(ends ? 1 : 0, ended);
        Assert.Equal(ends ? 0 : 1, buffer.Counters.DroppedNoStream);
        Assert.Equal(0, buffer.Counters.DamagedGameDirections);
    }

    /// <summary>
    /// Review 2026-12-16, M2. A reset ahead of the expected sequence that the data never reaches - the game simply went
    /// on - is dropped and counted once it has waited out the gap tolerance. It used to give its direction up, as a lost
    /// segment does, and to lock out everything the direction sent after it.
    /// </summary>
    [Fact]
    public void AResetTheDataNeverReachesIsDroppedWithoutGivingUpItsDirection()
    {
        var time = TimeSpan.Zero;
        var messages = new List<ushort>();
        var ended = 0;
        var buffer = DecodingStream(messages, () => ended++, () => time);

        buffer.Offer(FirstPacketTests.Packet(false, 253, 0x14), 101);
        buffer.Pump(new[] { FirstPacketTests.Owned() });
        time = TimeSpan.FromSeconds(5);
        buffer.Pump(new[] { FirstPacketTests.Owned() });

        Assert.Equal(1, buffer.Counters.DroppedNoStream);
        Assert.Equal(0, buffer.Counters.DamagedGameDirections);

        buffer.Offer(FirstPacketTests.Packet(false, 177, 24, FirstPacketTests.Bundle(2)), 101);
        buffer.Offer(FirstPacketTests.Packet(false, 253, 24, FirstPacketTests.Bundle(3)), 101);
        buffer.Pump(new[] { FirstPacketTests.Owned() });

        Assert.Equal(new ushort[] { 1, 2, 3 }, messages);
        Assert.Equal(0, ended);
    }

    /// <summary>
    /// Review 2026-12-16. A FIN closes its own direction only: until it is consumed the other direction of the
    /// half-closed connection still delivers, the retransmission that fills a hole there included. What follows the FIN
    /// in its own direction is dropped and counted. Both used to be dropped in silence.
    /// </summary>
    [Fact]
    public void AfterAFinTheOtherDirectionStillDecodesAndWhatFollowsTheFinIsCounted()
    {
        var messages = new List<(bool Inbound, ushort Opcode)>();
        var ended = 0;
        var buffer = new FirstPacketBuffer(FirstPacketTests.Local, 42, FirstPacketTests.Decoding(messages),
            ownedStreamEnded: _ => ended++);
        buffer.Offer(FirstPacketTests.Packet(false, 100, 2), 101);
        buffer.Offer(FirstPacketTests.Packet(true, 500, 18), 101);
        buffer.Pump(new[] { FirstPacketTests.Owned() });

        // Each direction's first segment is missing; the client's FIN waits behind its hole.
        buffer.Offer(FirstPacketTests.Packet(true, 577, 24, FirstPacketTests.Bundle(3)), 101);
        buffer.Offer(FirstPacketTests.Packet(false, 177, 17), 101);
        buffer.Offer(FirstPacketTests.Packet(false, 178, 24, FirstPacketTests.Bundle(4)), 101); // nothing may follow a FIN
        buffer.Offer(FirstPacketTests.Packet(true, 501, 24, FirstPacketTests.Bundle(9)), 101); // the server's retransmission
        buffer.Pump(new[] { FirstPacketTests.Owned() });

        Assert.Equal(new[] { (true, (ushort)9), (true, (ushort)3) }, messages);
        Assert.Equal(1, buffer.Counters.DroppedNoStream);
        Assert.Equal(0, ended);

        buffer.Offer(FirstPacketTests.Packet(false, 101, 24, FirstPacketTests.Bundle(1)), 101);
        buffer.Pump(new[] { FirstPacketTests.Owned() });

        Assert.Equal((false, (ushort)1), messages[^1]);
        Assert.Equal(1, ended);
    }

    /// <summary>
    /// Review 2026-12-16, M3. A decoder that throws - Machina meeting a bundle it cannot handle - leaves that
    /// direction's state unknown, so the direction is given up like one behind an unfillable gap: counted, and reported
    /// with its connection and the exception. The other direction and every other connection go on; it used to fault
    /// the whole capture. Running out of memory is still not recovered from.
    /// </summary>
    /// <param name="outOfMemory">Whether the decoder runs out of memory rather than failing on the data.</param>
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void ADecoderThatThrowsGivesUpOnlyItsDirection(bool outOfMemory)
    {
        var messages = new List<ushort>();
        var damaged = new List<bool>();
        var failures = new List<Exception>();
        Exception thrown = outOfMemory ? new OutOfMemoryException() : new InvalidDataException("synthetic bundle failure");
        var buffer = new FirstPacketBuffer(FirstPacketTests.Local, 42,
            stream => new ThrowingDecoder(FirstPacketTests.Decoding(messages)(stream), thrown),
            directionDamaged: (_, inbound) => damaged.Add(inbound), decoderFailed: failures.Add);
        buffer.Offer(FirstPacketTests.Packet(false, 100, 2), 101);
        buffer.Offer(FirstPacketTests.Packet(true, 500, 18), 101);
        buffer.Pump(new[] { FirstPacketTests.Owned() });

        buffer.Offer(FirstPacketTests.Packet(true, 501, 24, FirstPacketTests.Bundle(9)), 101);
        if (outOfMemory)
        {
            Assert.Throws<OutOfMemoryException>(() => buffer.Pump(new[] { FirstPacketTests.Owned() }));
            return;
        }

        buffer.Pump(new[] { FirstPacketTests.Owned() });
        buffer.Offer(FirstPacketTests.Packet(true, 577, 24, FirstPacketTests.Bundle(8)), 101);
        buffer.Offer(FirstPacketTests.Packet(false, 101, 24, FirstPacketTests.Bundle(1)), 101);
        buffer.Pump(new[] { FirstPacketTests.Owned() });

        Assert.Null(buffer.Failure);
        Assert.Equal(new ushort[] { 1 }, messages);
        Assert.Equal(new[] { true }, damaged);
        Assert.Same(thrown, Assert.Single(failures));
        Assert.Equal(1, buffer.Counters.DamagedGameDirections);
    }

    /// <summary>
    /// Review 2026-12-16, CR C1. The decoder hands each message on while it decodes, so what takes it - the queue, the
    /// pipeline and the state machine behind them - throws from inside the decode as well. That is not the decoder
    /// failing: it still faults the capture, with the sentence and the exception it always had, and is neither logged
    /// as a decoder failure nor counted as a direction given up.
    /// </summary>
    [Fact]
    public void AConsumerThatThrowsStillFaultsTheCapture()
    {
        using var root = new TempDirectory("ConsumerFailure");
        using var logger = new MentorRecorder.Collector.Diagnostics.RotatingFileLogger(
            root.Combine("logs"), new TestClock(DateTimeOffset.UnixEpoch.AddYears(56)));
        using var failed = new ManualResetEventSlim();
        var thrown = new InvalidOperationException("synthetic consumer failure");
        UserText? reason = null;
        Exception? faultError = null;
        var reader = new Reader();
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 100, 2));
        reader.Packets.Enqueue(FirstPacketTests.Packet(false, 101, 24, FirstPacketTests.Bundle(0x1234)));
        using var monitor = new FirstPacketMonitor(Options, (_, _, _, _) => throw thrown, (text, error) =>
            { reason = text; faultError = error; failed.Set(); }, reader,
            () => new[] { FirstPacketTests.Owned() }, () => { }, logger: logger);
        monitor.Prepare(); monitor.Start();

        Assert.True(failed.Wait(TimeSpan.FromSeconds(10)), "a consumer failure must fault the capture");
        monitor.Stop();

        Assert.Equal(CollectorTexts.CaptureFaultOwnershipDecode(), reason);
        Assert.Same(thrown, faultError);
        Assert.Equal(0, monitor.Loss.DamagedGameDirections);
        Assert.DoesNotContain(File.Exists(logger.CurrentPath) ? File.ReadAllLines(logger.CurrentPath) : [],
            line => line.Contains("decoder_failed", StringComparison.Ordinal));
    }

    /// <summary>Throws instead of decoding any inbound frame that carries data; hands everything else on.</summary>
    private sealed class ThrowingDecoder(IFirstPacketDecoder inner, Exception error) : IFirstPacketDecoder
    {
        public void Feed(byte[] ipv4, bool inbound)
        {
            if (inbound && ipv4.Length > 40) throw error;
            inner.Feed(ipv4, inbound);
        }
    }

    /// <summary>A decoding game stream: both handshakes seen and one outbound bundle (opcode 1) decoded, so 177 is next.</summary>
    private static FirstPacketBuffer DecodingStream(List<ushort> messages, Action ended, Func<TimeSpan>? clock = null)
    {
        var buffer = new FirstPacketBuffer(FirstPacketTests.Local, 42, FirstPacketTests.Decoding(messages),
            clock: clock, ownedStreamEnded: _ => ended());
        buffer.Offer(FirstPacketTests.Packet(false, 100, 2), 101);
        buffer.Offer(FirstPacketTests.Packet(true, 500, 18), 101);
        buffer.Offer(FirstPacketTests.Packet(false, 101, 24, FirstPacketTests.Bundle(1)), 101);
        buffer.Pump(new[] { FirstPacketTests.Owned() });
        return buffer;
    }

    internal sealed class Reader : INpcapPacketReader
    {
        internal readonly ConcurrentQueue<byte[]> Packets = new();
        internal bool FailOpen, OpenCalled, Disposed;
        internal volatile bool FailRead;
        internal int Reads;
        internal Action? OnEmpty;
        public void Open() { OpenCalled = true; if (FailOpen) throw new IOException("open failure"); }
        public bool Read(NpcapPacketReceiver receive)
        {
            Interlocked.Increment(ref Reads);
            if (FailRead) throw new IOException("192.0.2.10 deadbeef");
            if (Packets.TryDequeue(out var packet)) { receive(packet, 101); return true; }
            OnEmpty?.Invoke(); return false;
        }
        public void Dispose() => Disposed = true;
    }
}
