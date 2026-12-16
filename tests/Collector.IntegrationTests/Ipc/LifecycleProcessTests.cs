using MentorRecorder.Collector.Capture;
using System.Diagnostics;
using System.Globalization;
using System.IO.Pipes;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Text;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Storage;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.IntegrationTests;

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
    /// <summary>How long the Collector gets to notice its parent is gone and exit.</summary>
    private static readonly TimeSpan ExitBudget = TimeSpan.FromSeconds(15);

    private readonly CollectorProcessFixture _collector;
    private readonly TempDirectory _directory = new("Lifecycle");
    private readonly List<Process> _started = new();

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

    // -------------------------------------------------------------------------- orphans ----
    // What happens to a Collector when the process that launched it is killed outright.
    //
    // The Desktop stops its child on the way out, but a hard kill (Task Manager,
    // `Stop-Process -Force`, a session that goes away) runs none of that code. An orphan
    // would keep serving a pipe nobody is connected to and keep holding the per-user serve lease,
    // so the next Desktop launch "reuses" an instance the user cannot see or stop and the
    // recording silently stops.
    //
    // The kill is performed for real. A plain child process stands in for the Desktop: the
    // Collector is told a process id and watches that id, and nothing about the watching is
    // specific to Qt. The database is asserted intact as well as the process gone, because a
    // watchdog that avoids orphans by killing the writer mid-transaction is a worse bug.

    [Fact]
    public async Task KillingTheParentOutrightEndsTheCollectorAndLeavesTheDatabaseIntact()
    {
        var databasePath = _directory.Combine("orphan.db");
        var parent = StartIdleParent();

        await using var collector = await ServingCollector.StartAsync(
            databasePath, "--parent-pid", parent.Id.ToString(CultureInfo.InvariantCulture),
            "--pipe", CollectorProcessFixture.TestPipeName());
        Assert.Equal(parent.Id, collector.Startup["parent_pid"]!.GetValue<int>());
        Assert.False(string.IsNullOrWhiteSpace(collector.PipeName));

        // No warning and no chance to clean up: the condition the watchdog exists for.
        parent.Kill(entireProcessTree: true);
        await parent.WaitForExitAsync(new CancellationTokenSource(ExitBudget).Token);

        Assert.True(
            await collector.WaitForExitAsync(ExitBudget),
            $"the Collector was still running {ExitBudget.TotalSeconds:F0}s after its parent was " +
            "killed; a Desktop that is force-killed must not leave a Collector behind");

        // Zero, not merely some exit code: a watchdog stop is a successful outcome like Ctrl+C,
        // and a non-zero code would mean the process fell over rather than stopped.
        Assert.Equal(0, collector.ExitCode);

        // ---- and it went out cleanly ------------------------------------------------
        using var database = SqliteDatabase.Open(databasePath, SystemClock.Instance);

        var integrity = database.Read(connection =>
        {
            using var command = connection.CreateCommand();
            command.CommandText = "PRAGMA integrity_check;";
            return command.ExecuteScalar() as string;
        });
        Assert.Equal("ok", integrity);

        // A capture session row still open would mean the process was cut down before it
        // closed its own bookkeeping, and the next start would read it as a crash.
        var open = new CaptureSessionRepository(database).ListOpen(null);
        Assert.True(
            open.Count == 0,
            "the Collector left " + open.Count.ToString(CultureInfo.InvariantCulture) +
            " capture session(s) open; a watchdog stop has to close them the way Ctrl+C does");
    }

    [Fact]
    public async Task ACollectorWhoseParentIsAlreadyGoneDoesNotKeepServing()
    {
        // The parent can die between spawning the Collector and the Collector first looking at
        // it. Arriving late must not mean never noticing.
        var databasePath = _directory.Combine("already-gone.db");
        var parent = StartIdleParent();
        var deadPid = parent.Id;
        // With its start time, so a reused PID cannot pass for the parent (review R4, L-A4): Windows may hand the dead
        // parent's PID to a new process before the Collector looks, and without the time it would watch that one.
        var startedAt = parent.StartTime.ToUniversalTime().Ticks;
        parent.Kill(entireProcessTree: true);
        await parent.WaitForExitAsync(new CancellationTokenSource(ExitBudget).Token);

        // The serve lease is per user, so another instance can block the start for reasons
        // unrelated to the watchdog. Retry through that case rather than reading it as a pass:
        // a lease refusal otherwise looks like "noticed the dead parent and stopped".
        var deadline = DateTime.UtcNow + ServingCollector.LeaseWait;
        while (true)
        {
            var collector = CollectorProcessFixture.Start(
                "--serve",
                "--db",
                databasePath,
                "--parent-pid",
                deadPid.ToString(CultureInfo.InvariantCulture),
                "--parent-start-time",
                startedAt.ToString(CultureInfo.InvariantCulture),
                "--pipe",
                CollectorProcessFixture.TestPipeName(),
                "--json");
            _started.Add(collector);

            var stdout = collector.StandardOutput.ReadToEndAsync();
            var stderr = collector.StandardError.ReadToEndAsync();

            Assert.True(
                collector.WaitForExit((int)ExitBudget.TotalMilliseconds),
                "a Collector told to watch a process that no longer exists must stop, not serve");

            // The child is gone, so both readers see end of stream; the timeout is only there
            // so a lost pipe cannot hang the suite.
            await stdout.WaitAsync(TimeSpan.FromSeconds(15));
            var error = await stderr.WaitAsync(TimeSpan.FromSeconds(15));

            if (collector.ExitCode == 0)
            {
                return;
            }

            if (!error.Contains(ServingCollector.LeaseRefusalMarker, StringComparison.Ordinal) ||
                DateTime.UtcNow >= deadline)
            {
                Assert.Fail(
                    "the Collector exited with " +
                    collector.ExitCode.ToString(CultureInfo.InvariantCulture) +
                    " rather than stopping cleanly after noticing its parent was gone. stderr: " +
                    error);
            }

            await Task.Delay(TimeSpan.FromMilliseconds(500));
        }
    }

    /// <summary>
    /// Starts a child that stays alive until it is killed, standing in for the Desktop.
    ///
    /// <c>cmd.exe</c> with its input redirected and never written to blocks on its first read:
    /// alive on demand, gone on demand, with no timing race.
    /// </summary>
    private Process StartIdleParent()
    {
        var info = new ProcessStartInfo(
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "cmd.exe"))
        {
            RedirectStandardInput = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            UseShellExecute = false,
            CreateNoWindow = true,
        };

        var parent = Process.Start(info)
            ?? throw new InvalidOperationException("could not start the stand-in parent");
        _started.Add(parent);
        return parent;
    }

    public void Dispose()
    {
        foreach (var process in _started)
        {
            ServingCollector.TryKill(process);
            process.Dispose();
        }

        // Windows can hold a WAL handle briefly; the temp cleaner will get it.
        _directory.Dispose();
    }
}
