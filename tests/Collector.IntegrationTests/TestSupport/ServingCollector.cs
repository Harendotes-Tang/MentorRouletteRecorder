using System.Diagnostics;
using System.Globalization;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Ipc;

namespace MentorRecorder.Collector.IntegrationTests;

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
