using MentorRecorder.Collector.Capture;
using System.Diagnostics;
using System.Globalization;
using System.IO.Pipes;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Text;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Ipc;

namespace MentorRecorder.Collector.IntegrationTests;

/// <summary>
/// Marks every test class that starts a real <c>MentorRecorder.Collector.exe</c>.
///
/// The serving process claims the current user's pipe name and single-instance lease, both per
/// user rather than per database, so two such classes running at once would fight over them.
/// </summary>
[CollectionDefinition(Name, DisableParallelization = true)]
public sealed class CollectorProcessCollection : ICollectionFixture<CollectorProcessFixture>
{
    /// <summary>Name shared by every test class in this collection.</summary>
    public const string Name = "collector-process";
}

/// <summary>Starts and stops the real Collector executable.</summary>
public sealed class CollectorProcessFixture
{
    /// <summary>Path of the executable the tests drive.</summary>
    public static string ExecutablePath { get; } =
        Path.Combine(AppContext.BaseDirectory, "MentorRecorder.Collector.exe");

    /// <summary>
    /// How the Collector's redirected console output has to be decoded.
    ///
    /// UTF-8 unconditionally, because <c>Program.UseUtf8Console</c> makes the Collector write
    /// UTF-8 unconditionally regardless of the machine's ANSI code page. Decoding it here the
    /// way a real consumer must is what makes these tests evidence for that guarantee.
    /// </summary>
    public static Encoding ConsoleEncoding { get; } = new UTF8Encoding(false);

    /// <summary>Output of a Collector process that ran to completion.</summary>
    /// <param name="ExitCode">Process exit code.</param>
    /// <param name="StandardOutput">Everything written to standard output.</param>
    /// <param name="StandardError">Everything written to standard error.</param>
    public sealed record ProcessResult(int ExitCode, string StandardOutput, string StandardError);

    /// <summary>Runs the Collector with <paramref name="arguments"/> and waits for it to exit.</summary>
    /// <param name="arguments">Command line arguments.</param>
    public static ProcessResult RunToCompletion(params string[] arguments) => RunToCompletion(null, arguments);

    /// <summary>
    /// Runs the Collector with <paramref name="arguments"/>, and these <paramref name="environment"/> variables on top of
    /// the test run's own, and waits for it to exit.
    /// </summary>
    /// <param name="environment">Variables to set (null value: remove) for the child only.</param>
    /// <param name="arguments">Command line arguments.</param>
    public static ProcessResult RunToCompletion(IReadOnlyDictionary<string, string?>? environment, params string[] arguments)
    {
        using var process = Start(environment, arguments);

        // Both pipes must be drained concurrently. Reading one to the end first deadlocks as
        // soon as the child fills the other: the child blocks on write, the test blocks on
        // read. The replay modes print a large JSON document, so this is not hypothetical.
        var stdout = process.StandardOutput.ReadToEndAsync();
        var stderr = process.StandardError.ReadToEndAsync();

        if (!process.WaitForExit(60_000))
        {
            process.Kill(entireProcessTree: true);
            process.WaitForExit(15_000);
            throw new TimeoutException(
                "the Collector did not exit within 60s: " + string.Join(' ', arguments));
        }

        // WaitForExit(int) does not wait for the redirected readers to finish; give them a
        // bounded moment to observe end of stream now that the child is gone. A reader still open
        // after that (a grandchild holding the pipe) fails the test rather than blocking on .Result
        // for ever (review R4, L-A3).
        if (!Task.WaitAll(new Task[] { stdout, stderr }, TimeSpan.FromSeconds(15)))
        {
            throw new TimeoutException(
                "the Collector's output did not end within 15s of its exit: " + string.Join(' ', arguments));
        }

        return new ProcessResult(process.ExitCode, stdout.Result, stderr.Result);
    }

    /// <summary>
    /// A pipe name of the test's own. The serve lease is per pipe name, so a Collector or Desktop the user is running
    /// on the per-user default pipe cannot hold it up or make it fail (review R4, L-A7).
    /// </summary>
    public static string TestPipeName() => "MentorRecorder.test." + Guid.NewGuid().ToString("N") + ".v1";

    /// <summary>Starts <c>--serve --json</c> and waits for its startup line.</summary>
    /// <param name="databasePath">Database the server should open.</param>
    /// <param name="defaultPipe">
    /// Serve the per-user default pipe, for the tests about that pipe itself; a pipe of the test's own otherwise
    /// (<see cref="TestPipeName"/>).
    /// </param>
    public async Task<ServingCollector> ServeAsync(string databasePath, bool defaultPipe = false)
    {
        ArgumentException.ThrowIfNullOrEmpty(databasePath);
        return await (defaultPipe
            ? ServingCollector.StartAsync(databasePath)
            : ServingCollector.StartAsync(databasePath, "--pipe", TestPipeName())).ConfigureAwait(false);
    }

    internal static Process Start(params string[] arguments) => Start(null, arguments);

    internal static Process Start(IReadOnlyDictionary<string, string?>? environment, params string[] arguments)
    {
        Assert.True(
            File.Exists(ExecutablePath),
            "the Collector executable must sit next to the test binaries: " + ExecutablePath);

        var info = new ProcessStartInfo(ExecutablePath)
        {
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            UseShellExecute = false,
            CreateNoWindow = true,
            WorkingDirectory = AppContext.BaseDirectory,
            StandardOutputEncoding = ConsoleEncoding,
            StandardErrorEncoding = ConsoleEncoding,
        };

        foreach (var argument in arguments)
        {
            info.ArgumentList.Add(argument);
        }

        foreach (var (name, value) in environment ?? new Dictionary<string, string?>())
        {
            info.Environment[name] = value;
        }

        return Process.Start(info)
            ?? throw new InvalidOperationException("could not start " + ExecutablePath);
    }
}

/// <summary>A Collector process that is serving its Named Pipe right now.</summary>
public sealed class ServingCollector : IAsyncDisposable
{
    private readonly Process _process;
    private readonly Task<string> _stderrDrain;
    private bool _stopped;

    private ServingCollector(Process process, JsonObject startup, Task<string> stderrDrain)
    {
        _process = process;
        Startup = startup;
        _stderrDrain = stderrDrain;
    }

    /// <summary>Everything the served process wrote to stderr, once it has exited.</summary>
    public string StandardError =>
        _stderrDrain.IsCompletedSuccessfully ? _stderrDrain.Result : string.Empty;

    /// <summary>Fragment of the refusal a second instance prints; see Program.AcquireServeLease.</summary>
    public const string LeaseRefusalMarker = "已在本机运行";

    /// <summary>The <c>--serve --json</c> startup line, parsed.</summary>
    public JsonObject Startup { get; }

    /// <summary>Operating system process id, for the listener check.</summary>
    public int ProcessId => _process.Id;

    /// <summary>Pipe name the server reported.</summary>
    public string PipeName => Startup["pipe_name"]!.GetValue<string>();

    /// <summary>Number of unfinished runs the startup recovery pass repaired.</summary>
    public int RecoveredRuns => Startup["recovered_runs"]!.GetValue<int>();

    /// <summary>True while the process is still running.</summary>
    public bool IsRunning => !_process.HasExited;

    /// <summary>Exit code, once the process has ended.</summary>
    public int ExitCode => _process.ExitCode;

    /// <summary>Waits for the process to end on its own.</summary>
    /// <param name="timeout">Longest wait before giving up.</param>
    /// <returns>True when it ended within the timeout.</returns>
    public async Task<bool> WaitForExitAsync(TimeSpan timeout)
    {
        using var deadline = new CancellationTokenSource(timeout);
        try
        {
            await _process.WaitForExitAsync(deadline.Token).ConfigureAwait(false);
            _stopped = true;
            return true;
        }
        catch (OperationCanceledException)
        {
            return false;
        }
    }

    /// <summary>How long to keep trying when the single-instance lease is held by someone else.</summary>
    public static readonly TimeSpan LeaseWait = TimeSpan.FromSeconds(30);

    /// <summary>Starts <c>--serve --db … --json</c> and waits for its startup line.</summary>
    /// <param name="databasePath">Database the server should open.</param>
    /// <param name="extraArguments">Further command-line arguments, such as <c>--parent-pid</c>.</param>
    internal static async Task<ServingCollector> StartAsync(string databasePath, params string[] extraArguments)
    {
        // The lease is per user, not per database, so anything else serving as this user blocks
        // this start. A short wait absorbs the transient case, the previous test's process
        // finishing its shutdown; anything else is not ours to kill and fails with a message
        // naming the holder.
        var deadline = DateTime.UtcNow + LeaseWait;
        while (true)
        {
            var attempt = await TryStartAsync(databasePath, extraArguments).ConfigureAwait(false);
            if (attempt.Serving is not null)
            {
                return attempt.Serving;
            }

            if (!attempt.LeaseHeld || DateTime.UtcNow >= deadline)
            {
                throw new InvalidOperationException(attempt.Failure!);
            }

            await Task.Delay(TimeSpan.FromMilliseconds(500)).ConfigureAwait(false);
        }
    }

    private static async Task<(ServingCollector? Serving, bool LeaseHeld, string? Failure)> TryStartAsync(
        string databasePath, string[] extraArguments)
    {
        var process = CollectorProcessFixture.Start(["--serve", "--db", databasePath, "--json", .. extraArguments]);
        try
        {
            var line = await ReadLineAsync(process, TimeSpan.FromSeconds(30)).ConfigureAwait(false);
            if (line is null)
            {
                // Killed first: a child that hung before its startup line never ends its stderr by itself, and reading
                // to its end first hung the whole collection instead of failing this start (review R4, L-A3).
                TryKill(process);
                string error;
                try
                {
                    error = await process.StandardError.ReadToEndAsync().WaitAsync(TimeSpan.FromSeconds(15)).ConfigureAwait(false);
                }
                catch (TimeoutException)
                {
                    error = "(stderr did not end within 15s of the kill)";
                }

                if (error.Contains(LeaseRefusalMarker, StringComparison.Ordinal))
                {
                    return (null, true, DescribeLeaseHolder());
                }

                return (null, false, "the Collector never printed its startup line. stderr: " + error);
            }

            var startup = JsonNode.Parse(line)?.AsObject();
            if (startup is null)
            {
                TryKill(process);
                return (null, false, "startup line was not a JSON object: " + line);
            }

            // Keep draining both pipes for the rest of this process's life. The serve path writes
            // diagnostics to the rotating log instead, but an undrained pipe stalls the child
            // the moment anything does write to it.
            var drain = process.StandardError.ReadToEndAsync();
            _ = process.StandardOutput.ReadToEndAsync();
            return (new ServingCollector(process, startup, drain), false, null);
        }
        catch
        {
            TryKill(process);
            throw;
        }
    }

    /// <summary>Names whoever is holding the lease, so the failure is actionable.</summary>
    private static string DescribeLeaseHolder()
    {
        var holders = new List<string>();
        try
        {
            foreach (var process in Process.GetProcessesByName("MentorRecorder.Collector"))
            {
                using (process)
                {
                    holders.Add(string.Create(
                        CultureInfo.InvariantCulture,
                        $"pid {process.Id} started {process.StartTime:HH:mm:ss}"));
                }
            }
        }
        catch (Exception ex) when (ex is InvalidOperationException or System.ComponentModel.Win32Exception)
        {
            // Enumerating processes is best effort; the message below still stands.
        }

        return
            "another MentorRecorder.Collector.exe is already serving as this user and still held " +
            $"the single-instance lease after {LeaseWait.TotalSeconds:F0}s" +
            (holders.Count > 0 ? " (" + string.Join(", ", holders) + ")" : string.Empty) +
            ". These tests drive the real executable, and the lease is per user rather than per " +
            "database, so nothing else may be serving while they run. Stop it and run again: " +
            "Get-Process MentorRecorder.Collector | Stop-Process -Force";
    }

    /// <summary>Opens a client connected to this server's pipe.</summary>
    public async Task<PipeClient> ConnectAsync()
    {
        var client = new PipeClient(PipeName);
        await client.ConnectAsync(TimeSpan.FromSeconds(15)).ConfigureAwait(false);
        return client;
    }

    /// <summary>
    /// Kills the process outright. An abrupt death is the condition crash recovery exists for;
    /// a graceful stop would not exercise it.
    /// </summary>
    public Task KillAsync()
    {
        if (!_stopped)
        {
            _stopped = true;
            TryKill(_process);
        }

        return Task.CompletedTask;
    }

    /// <summary>Local TCP endpoints owned by this process, as the operating system sees them.</summary>
    public IReadOnlyList<string> ListeningTcpEndpoints()
    {
        // netstat is what docs/privacy-boundary.md section 9 tells a user to run, so the test
        // checks exactly what the documentation promises they will see.
        using var netstat = Process.Start(new ProcessStartInfo("netstat", "-ano")
        {
            RedirectStandardOutput = true,
            UseShellExecute = false,
            CreateNoWindow = true,
        }) ?? throw new InvalidOperationException("could not run netstat");

        var output = netstat.StandardOutput.ReadToEnd();
        netstat.WaitForExit(30_000);

        var pid = ProcessId.ToString(CultureInfo.InvariantCulture);
        var owned = new List<string>();
        foreach (var raw in output.Split('\n'))
        {
            var line = raw.Trim();
            if (line.Length == 0)
            {
                continue;
            }

            var columns = line.Split(' ', StringSplitOptions.RemoveEmptyEntries);
            if (columns.Length < 4 || columns[^1] != pid)
            {
                continue;
            }

            owned.Add(line);
        }

        return owned;
    }

    private static async Task<string?> ReadLineAsync(Process process, TimeSpan timeout)
    {
        var read = process.StandardOutput.ReadLineAsync();
        var completed = await Task.WhenAny(read, Task.Delay(timeout)).ConfigureAwait(false);
        return completed == (Task)read ? await read.ConfigureAwait(false) : null;
    }

    /// <summary>Kills <paramref name="process"/> and its children unless it is already gone, and waits for it.</summary>
    /// <param name="process">A process this suite started.</param>
    internal static void TryKill(Process process)
    {
        try
        {
            if (!process.HasExited)
            {
                process.Kill(entireProcessTree: true);
            }

            process.WaitForExit(30_000);
        }
        catch (InvalidOperationException)
        {
            // Already gone.
        }
        catch (System.ComponentModel.Win32Exception)
        {
            // Already exiting.
        }
    }

    /// <inheritdoc />
    public async ValueTask DisposeAsync()
    {
        await KillAsync().ConfigureAwait(false);
        _process.Dispose();
    }
}

/// <summary>
/// What the shipping executable does about being started twice, and what the operating system
/// says it is listening on.
///
/// docs/privacy-boundary.md sections 8 and 9 invite a user to verify both claims, so they are
/// tested against the real process rather than an in-process object graph.
/// </summary>
[Collection(CollectorProcessCollection.Name)]
public sealed class LifecycleProcessTests : IDisposable
{
    private readonly CollectorProcessFixture _collector;
    private readonly TempDirectory _directory = new("Lifecycle");

    public LifecycleProcessTests(CollectorProcessFixture collector)
    {
        _collector = collector;
    }

    [Theory]
    [InlineData("case")]
    [InlineData("junction")]
    [InlineData("hardlink")]
    public async Task AnotherPipeCannotRecoverTheServingCollectorsDatabase(string alias)
    {
        var folder = Directory.CreateDirectory(_directory.Combine("data")).FullName;
        var database = Path.Combine(folder, "shared.db");
        var alternatePath = Path.Combine(folder, ".", "SHARED.DB");
        if (alias == "junction")
        {
            // First start creates the file. The second reaches that new identity through a junction.
            var link = _directory.Combine("linked");
            await UnitTests.Junction.CreateAsync(link, folder);
            alternatePath = Path.Combine(link, "shared.db");
        }
        else if (alias == "hardlink")
        {
            // Give an existing file two distinct names before either process handles it.
            Storage.SqliteDatabase.Open(database, Domain.Time.SystemClock.Instance).Dispose();
            alternatePath = Path.Combine(folder, "alias.db");
            await UnitTests.HardLink.CreateAsync(alternatePath, database);
        }

        await using var serving = await _collector.ServeAsync(database);
        var pipe = "MentorRecorder.test." + Guid.NewGuid().ToString("N") + ".v1";

        var refused = CollectorProcessFixture.RunToCompletion(
            "--serve", "--db", alternatePath, "--pipe", pipe, "--json");

        Assert.Equal(3, refused.ExitCode);
        Assert.Contains(ErrorCodes.DbBusy, refused.StandardError, StringComparison.Ordinal);
        AssertStartupTextRef(refused.StandardError, "startup.db_locked");
        Assert.False(File.Exists(Path.Combine(folder, "logs", Program.ServePidFileNameFor(pipe))));
        await using var client = await serving.ConnectAsync();
        (await client.SendAsync("GetVersion", new JsonObject())).Require();
    }

    [Fact]
    public void ADirectoryInPlaceOfTheDatabaseStillUsesTheTypedStartupRefusal()
    {
        var directory = Directory.CreateDirectory(_directory.Combine("invalid.db")).FullName;
        var refused = CollectorProcessFixture.RunToCompletion(
            "--serve", "--db", directory, "--pipe", CollectorProcessFixture.TestPipeName(), "--json");

        Assert.Equal(3, refused.ExitCode);
        Assert.Contains(ErrorCodes.DbIntegrity, refused.StandardError, StringComparison.Ordinal);
        AssertStartupTextRef(refused.StandardError, "startup.db_open_access");
        Assert.Empty(Directory.EnumerateFileSystemEntries(directory));
    }

    [Fact]
    public async Task ASecondServeIsRefusedAndTheFirstKeepsServing()
    {
        var first = _directory.Combine("first.db");
        var second = _directory.Combine("second.db");

        await using var serving = await _collector.ServeAsync(first);
        Assert.True(serving.IsRunning);

        // A different database on the same pipe, so nothing but the lease can refuse it.
        var refused = CollectorProcessFixture.RunToCompletion("--serve", "--db", second, "--pipe", serving.PipeName, "--json");

        // A distinct exit code, not merely a non-zero one: a launcher answers "already serving"
        // by connecting to the running instance, but must not answer a corrupt database or an
        // unwritable path (3) that way, and cannot parse text to tell them apart
        // (review finding M3).
        Assert.Equal(Program.ExitCodeAlreadyRunning, refused.ExitCode);
        Assert.Contains(ErrorCodes.AlreadyRunning, refused.StandardError, StringComparison.Ordinal);
        Assert.Contains(ServingCollector.LeaseRefusalMarker, refused.StandardError, StringComparison.Ordinal);
        Assert.Contains("请复用现有实例", refused.StandardError, StringComparison.Ordinal);
        AssertStartupTextRef(refused.StandardError, "startup.already_running");

        // The refusal must not have created the second database: a Collector that cannot run
        // must not leave a half-initialised file behind.
        Assert.False(File.Exists(second), "a refused instance must not create its database");

        Assert.True(serving.IsRunning, "the refusal must not disturb the instance already serving");
        await using (var client = await serving.ConnectAsync())
        {
            var version = (await client.SendAsync("GetVersion", new JsonObject())).Require();
            Assert.Equal(Program.Version, version["collector_version"]!.GetValue<string>());
        }

        await serving.KillAsync();

        // Once the first process is gone the kernel drops its lease, so the next start works.
        // A lease that outlived its owner would make a crash unrecoverable without a reboot. The same pipe, so it is
        // that lease the next start takes.
        await using var afterwards = await ServingCollector.StartAsync(second, "--pipe", serving.PipeName);
        Assert.True(afterwards.IsRunning);
        await afterwards.KillAsync();
    }

    [Fact]
    public async Task AServingCollectorOwnsNoTcpEndpointAtAll()
    {
        var databasePath = _directory.Combine("listeners.db");

        await using var serving = await _collector.ServeAsync(databasePath);

        // Prove the process really is serving before concluding anything from an empty list:
        // a dead process trivially owns no sockets.
        await using (var client = await serving.ConnectAsync())
        {
            (await client.SendAsync("GetVersion", new JsonObject())).Require();
        }

        var endpoints = serving.ListeningTcpEndpoints();

        Assert.True(
            endpoints.Count == 0,
            "the Collector must own no TCP endpoint, listening or established; netstat -ano " +
            "reported:" + Environment.NewLine + string.Join(Environment.NewLine, endpoints));

        await serving.KillAsync();
    }

    /// <summary>
    /// A Collector with no console can still be asked to stop.
    ///
    /// The Desktop launches it with <c>CREATE_NO_WINDOW</c> and stops it with
    /// <c>QProcess::terminate()</c>, which posts <c>WM_CLOSE</c> to top-level windows that a
    /// console-less child pumping no messages does not have, then kills it half a second later.
    /// The named stop event is therefore the only path on which graceful shutdown runs on a real
    /// machine (review finding H-2).
    /// </summary>
    [Fact]
    public async Task ANamedStopEventEndsAConsolelessCollectorGracefully()
    {
        var databasePath = _directory.Combine("stop-event.db");

        await using var serving = await _collector.ServeAsync(databasePath);
        await using (var client = await serving.ConnectAsync())
        {
            (await client.SendAsync("GetVersion", new JsonObject())).Require();
        }

        Assert.True(EventWaitHandle.TryOpenExisting(
            Program.StopEventName(serving.PipeName), out var stop),
            "a serving Collector must publish its graceful-stop event");

        using (stop)
        {
            stop.Set();
        }

        Assert.True(await serving.WaitForExitAsync(TimeSpan.FromSeconds(30)),
            "setting the stop event must end the process");
        Assert.Equal(0, serving.ExitCode);
    }

    /// <summary>
    /// The serving process writes its own id where a launcher can find it, and takes the file
    /// away again on a clean shutdown. Without it a launcher that finds the holder hung has
    /// nothing to act on (review finding H-5).
    /// </summary>
    [Fact]
    public async Task TheServingProcessNamesItselfInServePidAndRemovesItOnAGracefulStop()
    {
        var databasePath = _directory.Combine("pid.db");
        var pidFile = _directory.Combine("logs", Program.ServePidFileName);

        // The per-user default pipe on purpose: its pid file keeps the bare name the Desktop reads.
        await using var serving = await _collector.ServeAsync(databasePath, defaultPipe: true);
        await using (var client = await serving.ConnectAsync())
        {
            (await client.SendAsync("GetVersion", new JsonObject())).Require();
        }

        Assert.True(File.Exists(pidFile), "the serving process must name itself in " + pidFile);
        Assert.Equal(
            serving.ProcessId.ToString(CultureInfo.InvariantCulture),
            File.ReadAllText(pidFile).Trim());

        using (var stop = EventWaitHandle.OpenExisting(Program.StopEventName(serving.PipeName)))
        {
            stop.Set();
        }

        Assert.True(await serving.WaitForExitAsync(TimeSpan.FromSeconds(30)));
        Assert.False(File.Exists(pidFile), "a clean shutdown must not leave a stale pid file");
    }

    /// <summary>
    /// Audit 2026-12-02, G1-2: serve.pid is taken away only after the lease is released. A Desktop reads a missing
    /// serve.pid as a vacant lease and starts its own Collector, which a lease still held refuses. Sampled throughout
    /// the shutdown: the file first, then the lease, so a sample can only see "no file, lease held" when the file
    /// really went first.
    /// </summary>
    [Fact]
    public async Task ServePidIsRemovedOnlyAfterTheServeLeaseIsReleased()
    {
        await using var serving = await _collector.ServeAsync(_directory.Combine("pid-order.db"));
        var pidFile = _directory.Combine("logs", Program.ServePidFileNameFor(serving.PipeName));
        var leaseName = Program.MachineServeLeaseName(serving.PipeName);
        Assert.True(EventWaitHandle.TryOpenExisting(Program.ServeLeaseName(serving.PipeName), out var local));
        local.Dispose();
        Assert.True(File.Exists(pidFile), "the serving process must name itself in " + pidFile);
        Assert.True(EventWaitHandle.TryOpenExisting(leaseName, out var held), "the serving process must hold its lease");
        held.Dispose();

        using (var stop = EventWaitHandle.OpenExisting(Program.StopEventName(serving.PipeName)))
        {
            stop.Set();
        }

        var exited = serving.WaitForExitAsync(TimeSpan.FromSeconds(30));
        var samples = 0;
        var vacantWhileHeld = 0;
        while (!exited.IsCompleted)
        {
            var pidPresent = File.Exists(pidFile);
            if (EventWaitHandle.TryOpenExisting(leaseName, out var lease))
            {
                lease.Dispose();
                if (!pidPresent)
                {
                    vacantWhileHeld++;
                }
            }

            samples++;
        }

        Assert.True(await exited);
        Assert.True(samples > 0);
        Assert.Equal(0, vacantWhileHeld);
        Assert.False(File.Exists(pidFile), "a clean shutdown must not leave a stale pid file");
    }

    /// <summary>
    /// A holder that never answers needs the opposite response from a holder to reuse, so it
    /// gets its own exit code. Reporting plain "already running" for both leaves the launcher
    /// restarting a child that exits the same way every time (review finding H-5).
    /// </summary>
    [Fact]
    public void APipeHeldBySomethingThatNeverAnswersExitsWithItsOwnCode()
    {
        var databasePath = _directory.Combine("unresponsive.db");
        var pipeName = "MentorRecorder.test." + Guid.NewGuid().ToString("N") + ".v1";

        // A pipe instance in the listening state that will never read a frame, let alone
        // answer one. This is what a wedged Collector looks like from outside.
        using var squatter = new NamedPipeServerStream(
            pipeName, PipeDirection.InOut, 1, PipeTransmissionMode.Byte, PipeOptions.Asynchronous);

        var refused = CollectorProcessFixture.RunToCompletion(
            "--serve", "--db", databasePath, "--pipe", pipeName, "--json");

        Assert.Equal(Program.ExitCodeAlreadyRunningUnresponsive, refused.ExitCode);
        Assert.NotEqual(Program.ExitCodeAlreadyRunning, refused.ExitCode);
        Assert.Contains("没有响应", refused.StandardError, StringComparison.Ordinal);
        // The advice names the pid file that belongs to this pipe, not the per-user default a
        // harness Collector never writes (review finding R-10).
        Assert.Contains(
            Program.ServePidFileNameFor(pipeName), refused.StandardError, StringComparison.Ordinal);
        var reference = AssertStartupTextRef(refused.StandardError, "startup.collector_unresponsive");
        Assert.Equal(Program.ServePidFileNameFor(pipeName), reference["args"]!["file"]!.GetValue<string>());
        Assert.False(File.Exists(databasePath), "a refused instance must not create its database");
    }

    /// <summary>
    /// Audit 2026-10-03 OF-2. A pipe of this name held by a process of another account - or by
    /// one this account runs elevated - refuses this client's connection. That is not a hung
    /// Collector of ours: exit 6 would have the Desktop ask it to stop and then end the process
    /// named in our own serve.pid. It is a refusal to start (3) that says what holds the name.
    /// The squatter here grants the pipe to SYSTEM alone, so this user is refused exactly as
    /// another account's Collector would refuse it.
    /// </summary>
    [Fact]
    public void APipeHeldByAnotherAccountIsReportedAsSuchNotAsAHungCollector()
    {
        var databasePath = _directory.Combine("foreign.db");
        var pipeName = "MentorRecorder.test." + Guid.NewGuid().ToString("N") + ".v1";
        var security = new PipeSecurity();
        security.AddAccessRule(new PipeAccessRule(
            new SecurityIdentifier(WellKnownSidType.LocalSystemSid, null),
            PipeAccessRights.FullControl,
            AccessControlType.Allow));
        using var squatter = NamedPipeServerStreamAcl.Create(
            pipeName, PipeDirection.InOut, 1, PipeTransmissionMode.Byte, PipeOptions.Asynchronous,
            0, 0, security);

        var refused = CollectorProcessFixture.RunToCompletion(
            "--serve", "--db", databasePath, "--pipe", pipeName, "--json");

        Assert.Equal(3, refused.ExitCode);
        Assert.Contains("另一个 Windows 账户", refused.StandardError, StringComparison.Ordinal);
        Assert.DoesNotContain("没有响应", refused.StandardError, StringComparison.Ordinal);
        AssertStartupTextRef(refused.StandardError, "startup.pipe_other_account");
        Assert.False(File.Exists(databasePath), "a refused instance must not create its database");
        var log = ReadLogs();
        Assert.Contains("\"event\":\"already_running\"", log, StringComparison.Ordinal);
        Assert.Contains("\"holder\":\"OTHER_ACCOUNT\"", log, StringComparison.Ordinal);
    }

    /// <summary>
    /// Audit 2026-10-03 OF-1 / OF-4. A file that is not a database fails inside SQLite on the
    /// first statement. That exception used to leave Main unhandled (0xE0434352), and no refusal
    /// to open reached the rotating log, which is where the Desktop's message sends the user.
    /// Now it exits 3, the last line on stderr is a Chinese sentence naming the file, and the log
    /// has the reason.
    /// </summary>
    [Fact]
    public void AFileThatIsNotADatabaseRefusesToStartWithExitCodeThreeAndALogLine()
    {
        var databasePath = _directory.Combine("not-a-database.db");
        File.WriteAllText(databasePath, new string('x', 4096));

        var refused = CollectorProcessFixture.RunToCompletion(
            "--serve", "--db", databasePath, "--pipe", CollectorProcessFixture.TestPipeName(), "--json");

        Assert.Equal(3, refused.ExitCode);
        var lastLine = LastLine(refused.StandardError);
        Assert.StartsWith(ErrorCodes.DbIntegrity + ":", lastLine, StringComparison.Ordinal);
        Assert.Contains("无法启动", lastLine, StringComparison.Ordinal);
        Assert.Contains(databasePath, lastLine, StringComparison.Ordinal);
        var reference = AssertStartupTextRef(refused.StandardError, "startup.db_open_damaged");
        Assert.Equal(databasePath, reference["args"]!["path"]!.GetValue<string>());
        var log = ReadLogs();
        Assert.Contains("\"event\":\"open_failed\"", log, StringComparison.Ordinal);
        Assert.Contains(ErrorCodes.DbIntegrity, log, StringComparison.Ordinal);
    }

    /// <summary>
    /// The refusals that were already mapped to exit 3 - here a schema written by a newer build -
    /// reach the rotating log too, not only stderr (audit 2026-10-03 OF-1).
    /// </summary>
    [Fact]
    public void ARefusedDatabaseIsRecordedInTheRotatingLog()
    {
        var databasePath = _directory.Combine("newer.db");
        using (var database = Storage.SqliteDatabase.Open(databasePath, Domain.Time.SystemClock.Instance))
        using (var command = database.CreateCommand())
        {
            command.CommandText =
                "INSERT INTO schema_migrations (version, name, checksum, applied_at_utc) " +
                "VALUES (9999, '9999_from_a_newer_build.sql', 'unread', '2026-09-21T00:00:00.000Z');";
            command.ExecuteNonQuery();
        }

        var refused = CollectorProcessFixture.RunToCompletion(
            "--serve", "--db", databasePath, "--pipe", CollectorProcessFixture.TestPipeName(), "--json");

        Assert.Equal(3, refused.ExitCode);
        Assert.Contains(databasePath, LastLine(refused.StandardError), StringComparison.Ordinal);
        AssertStartupTextRef(refused.StandardError, "startup.schema_too_new");
        var log = ReadLogs();
        Assert.Contains("\"event\":\"open_failed\"", log, StringComparison.Ordinal);
        Assert.Contains("\"code\":\"" + ErrorCodes.DbIntegrity + "\"", log, StringComparison.Ordinal);
    }

    /// <summary>
    /// A database another program holds a write lock on opens, and the first write of the opening
    /// work then waits out its budget. That refusal used to reach the user with the sentence meant
    /// for an IPC client ("用相同的请求编号重试"); it is the startup refusal like any other, naming
    /// the file, and it is in the log.
    /// </summary>
    [Fact]
    public void ADatabaseLockedByAnotherProgramRefusesToStartAndSaysSo()
    {
        var databasePath = _directory.Combine("locked.db");
        Storage.SqliteDatabase.Open(databasePath, Domain.Time.SystemClock.Instance).Dispose();
        using var holder = new Microsoft.Data.Sqlite.SqliteConnection(
            new Microsoft.Data.Sqlite.SqliteConnectionStringBuilder
            {
                DataSource = databasePath,
                Mode = Microsoft.Data.Sqlite.SqliteOpenMode.ReadWrite,
                Pooling = false,
            }.ConnectionString);
        holder.Open();
        using (var command = holder.CreateCommand())
        {
            command.CommandText = "BEGIN IMMEDIATE;";
            command.ExecuteNonQuery();
        }

        var refused = CollectorProcessFixture.RunToCompletion(
            "--serve", "--db", databasePath, "--pipe", CollectorProcessFixture.TestPipeName(), "--json");

        Assert.Equal(3, refused.ExitCode);
        var lastLine = LastLine(refused.StandardError);
        Assert.StartsWith(ErrorCodes.DbBusy + ":", lastLine, StringComparison.Ordinal);
        Assert.Contains("无法启动", lastLine, StringComparison.Ordinal);
        Assert.Contains(databasePath, lastLine, StringComparison.Ordinal);
        AssertStartupTextRef(refused.StandardError, "startup.db_locked");
        Assert.Contains("\"code\":\"" + ErrorCodes.DbBusy + "\"", ReadLogs(), StringComparison.Ordinal);
    }

    private static string LastLine(string text) =>
        text.Split('\n', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)[^1];

    /// <summary>
    /// The refusal's catalogue reference (contracts/collector-texts.md §2.2): the <c>MR-TEXT</c> line
    /// right before the last line of stderr, one compact JSON object, which renders to exactly the
    /// Chinese that last line carries after its <c>ERR_XXX: </c> prefix.
    /// </summary>
    /// <param name="stderr">Everything the refused process wrote to standard error.</param>
    /// <param name="key">The catalogue key the refusal must name.</param>
    private static JsonObject AssertStartupTextRef(string stderr, string key)
    {
        var lines = stderr.Split('\n', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        Assert.True(lines.Length >= 2, "stderr: " + stderr);
        var textLine = lines[^2];
        Assert.StartsWith(Program.StartupTextPrefix, textLine, StringComparison.Ordinal);
        var reference = JsonNode.Parse(textLine[Program.StartupTextPrefix.Length..])!.AsObject();
        Assert.Equal(key, reference["key"]!.GetValue<string>());
        var last = lines[^1];
        Assert.Equal(last[(last.IndexOf(": ", StringComparison.Ordinal) + 2)..], Tests.CollectorTextCatalogue.Render(reference));
        return reference;
    }

    /// <summary>Everything the Collector logged beside the databases of this test.</summary>
    private string ReadLogs()
    {
        var folder = _directory.Combine("logs");
        return Directory.Exists(folder)
            ? string.Concat(Directory.GetFiles(folder, "*.log").Select(File.ReadAllText))
            : string.Empty;
    }

    /// <summary>
    /// An unusable log folder refuses to start rather than discarding every line in silence,
    /// which is indistinguishable from a quiet session (review finding L-2).
    /// </summary>
    [Fact]
    public void AnUnwritableLogFolderRefusesToStartTheSameWayAnUnwritableDatabaseDoes()
    {
        var databasePath = _directory.Combine("logdir.db");
        var occupied = _directory.Combine("not-a-folder");
        File.WriteAllText(occupied, "this is a file, not a log directory");

        var refused = CollectorProcessFixture.RunToCompletion(
            "--serve", "--db", databasePath, "--log-dir", occupied, "--pipe", CollectorProcessFixture.TestPipeName(), "--json");

        Assert.Equal(3, refused.ExitCode);
        Assert.False(File.Exists(databasePath), "a refused instance must not create its database");

        // The sentence names the folder and no command-line option, which the player never typed (audit 2026-11-03, G-4).
        var reference = AssertStartupTextRef(refused.StandardError, "startup.log_dir_unwritable");
        Assert.Equal(occupied, reference["args"]!["path"]!.GetValue<string>());
        var lastLine = LastLine(refused.StandardError);
        Assert.Contains(occupied, lastLine, StringComparison.Ordinal);
        Assert.DoesNotContain("--log-dir", lastLine, StringComparison.Ordinal);
    }

    /// <summary>
    /// Neither mode opens or creates anything: both run on a data folder of their own that is still empty afterwards -
    /// no database, settings, log or pid file (review R4, H4: the child used to share the run-wide data folder, where a
    /// regression that opened the database or the log could not be seen).
    /// </summary>
    [Fact]
    public void TheVersionAndDoctorModesRunWithoutOpeningAnythingAtAll()
    {
        using var untouched = new TempDirectory("NothingOpened");
        var environment = new Dictionary<string, string?> { [Storage.DatabasePaths.DataDirectoryVariable] = untouched.Path };

        var version = CollectorProcessFixture.RunToCompletion(environment, "--version");
        Assert.Equal(0, version.ExitCode);
        Assert.Contains(Program.Version, version.StandardOutput, StringComparison.Ordinal);

        // The doctor reports 1 on a machine with no Npcap and no game, which is the correct
        // answer: it must degrade rather than crash.
        var doctor = CollectorProcessFixture.RunToCompletion(environment, "--capture-doctor", "--json");
        Assert.InRange(doctor.ExitCode, 0, 1);

        var report = JsonNode.Parse(doctor.StandardOutput)!.AsObject();
        Assert.Equal(CaptureDiagnosticsSnapshot.LiveCaptureStatus, report["live_capture_status"]!.GetValue<string>());
        Assert.Equal("WinPCap", report["boundary"]!["monitor_type"]!.GetValue<string>());
        Assert.False(report["boundary"]!["injected_hook_enabled"]!.GetValue<bool>());
        Assert.Equal(0, report["boundary"]!["listening_ports"]!.GetValue<int>());
        // Doctor mode opens no settings, so the setting reads as its default; the kill switch
        // follows this process's environment, and nothing was ever sent.
        Assert.False(report["boundary"]!.AsObject().ContainsKey("outbound_connections"));
        var outbound = report["boundary"]!["outbound"]!;
        Assert.True(outbound["shared_calibration_enabled"]!.GetValue<bool>());
        _ = outbound["kill_switch"]!.GetValue<bool>();
        Assert.Null(outbound["last_fetch_utc"]);
        Assert.Null(outbound["last_fetch_status"]);

        Assert.Empty(Directory.EnumerateFileSystemEntries(untouched.Path));
    }

    [Fact]
    public void AFailedFirstPipeDoesNotAnnounceAServingProcess()
    {
        // The BCL reserves this name for anonymous pipes. Parsing accepts a bare name,
        // so the refusal comes from creating the actual first server instance.
        var result = CollectorProcessFixture.RunToCompletion("--serve", "--json", "--pipe", "anonymous",
            "--db", _directory.Combine("initial-pipe-refused.db"),
            "--log-dir", _directory.Combine("initial-pipe-refused-logs"));
        // An orderly refusal, not an unhandled exception (0xE0434352): exit code 3 and a last
        // stderr refusal saying it failed (audit 2026-11-20, G-2).
        Assert.Equal(3, result.ExitCode);
        Assert.True(string.IsNullOrWhiteSpace(result.StandardOutput), result.StandardOutput);
        Assert.Contains("failed: ", result.StandardError, StringComparison.Ordinal);
        Assert.DoesNotContain("Unhandled exception", result.StandardError, StringComparison.Ordinal);
    }

    // Windows can hold a WAL handle briefly; the temp cleaner will get it.
    public void Dispose() => _directory.Dispose();
}
