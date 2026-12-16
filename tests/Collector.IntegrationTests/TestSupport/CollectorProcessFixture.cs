using System.Diagnostics;
using System.Text;

namespace MentorRecorder.Collector.IntegrationTests;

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
