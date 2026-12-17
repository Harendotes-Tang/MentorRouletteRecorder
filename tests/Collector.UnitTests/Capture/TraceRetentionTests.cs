using System.Globalization;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Diagnostics;
using static MentorRecorder.Collector.UnitTests.CaptureValidationTestKit;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Retention of the forensic traces a validation session saves: the newest ten are kept, none
/// older than seven days (docs/privacy-boundary.md section 5, docs/capture-diagnostics.md
/// section 9.2), and only folders this service named are ever touched.
/// </summary>
public sealed class TraceRetentionTests
{
    private static readonly DateTimeOffset Now = new(2026, 11, 3, 4, 5, 6, TimeSpan.Zero);

    [Fact]
    public void KeepsTheNewestTenSessionsAndLeavesForeignFoldersAlone()
    {
        using var db = new TestDatabase();
        using var controller = new CaptureValidationController(db.Path, new(), Services(new TestClock(Now)));
        var sessions = Enumerable.Range(0, 12).Select(hours => Session(controller, Now.AddHours(-hours))).ToArray();
        var foreign = Directory.CreateDirectory(Path.Combine(controller.TraceDirectory, "notes")).FullName;

        controller.SweepTraces();

        Assert.All(sessions.Take(10), path => Assert.True(Directory.Exists(path), path));
        Assert.All(sessions.Skip(10), path => Assert.False(Directory.Exists(path), path));
        Assert.True(Directory.Exists(foreign));
    }

    [Fact]
    public void RemovesSessionsOlderThanSevenDaysEvenWhenFewerThanTenAreKept()
    {
        using var db = new TestDatabase();
        using var controller = new CaptureValidationController(db.Path, new(), Services(new TestClock(Now)));
        var recent = Session(controller, Now.AddDays(-6));
        var aged = Session(controller, Now.AddDays(-8));

        controller.SweepTraces();

        Assert.True(Directory.Exists(recent));
        Assert.False(Directory.Exists(aged));
    }

    /// <summary>
    /// Audit 2026-11-03, A2-2. The folder name of a saved session is written in the invariant
    /// calendar whatever the user's culture. Named in the Umm al-Qura or Persian calendar it read
    /// as the year 1448 or 1405, and the sweep that follows every session deleted the evidence it
    /// had just saved; named in the Thai Buddhist calendar it never aged at all.
    /// </summary>
    [Theory]
    [InlineData("ar-SA")]
    [InlineData("fa-IR")]
    [InlineData("th-TH")]
    public void ASavedSessionIsNamedAndAgedInOneCalendarWhateverTheUsersCulture(string culture)
    {
        var original = CultureInfo.CurrentCulture;
        try
        {
            CultureInfo.CurrentCulture = CultureInfo.GetCultureInfo(culture);
            using var db = new TestDatabase();
            var clock = new TestClock(Now);
            using var controller = new CaptureValidationController(db.Path, new(), Services(clock));

            controller.Start("wifi");
            Until(controller, "state", "RECORDING");
            controller.Stop();
            Until(controller, "state", "COMPLETED");

            var trace = controller.Snapshot()["trace_path"]!.GetValue<string>();
            Assert.True(File.Exists(trace), trace);
            Assert.StartsWith("20261103T040506", Path.GetFileName(Path.GetDirectoryName(trace)), StringComparison.Ordinal);

            clock.UtcNow = Now.AddDays(8);
            controller.SweepTraces();
            Assert.False(File.Exists(trace), trace);
        }
        finally
        {
            CultureInfo.CurrentCulture = original;
        }
    }

    /// <summary>
    /// docs/privacy-boundary.md section 4.4. Elevated, the sweep deletes plain session folders as before, but nothing
    /// through a junction: neither inside a session folder that is one nor through a <c>traces</c> folder that is one,
    /// and a session saved through such a <c>traces</c> fails instead of writing there. A session the sweep has to leave
    /// is said once in the local log (review 2026-12-16, CR S3), not at every sweep.
    /// </summary>
    [Fact]
    public void ElevatedNeitherTheSweepNorASessionReachesThroughAJunction()
    {
        using var root = new PinnedDataRoot("TraceRetention");
        var aged = Now.AddDays(-8);
        var protectedSession = Directory.CreateDirectory(Path.Combine(root.Protected, SessionName(aged))).FullName;
        File.WriteAllText(Path.Combine(protectedSession, "trace.jsonl"), "not the sweep's");
        var before = root.ProtectedContents();

        using var logs = new TempDirectory("TraceRetentionLog");
        using var logger = new RotatingFileLogger(logs.Path, new TestClock(Now));
        var services = Services(new TestClock(Now));
        using (var plain = new CaptureValidationController(root.Combine("mentor_recorder.db"), new(),
                   services with { Trace = services.Trace with { Logger = logger } }))
        {
            var deleted = Session(plain, aged);
            File.WriteAllText(Path.Combine(deleted, "trace.jsonl"), "{}");
            Directory.CreateDirectory(Path.Combine(deleted, "inner"));
            var linked = Path.Combine(plain.TraceDirectory, SessionName(aged.AddHours(1)));
            Junction.Create(linked, protectedSession);

            plain.SweepTraces();
            plain.SweepTraces();

            Assert.False(Directory.Exists(deleted), deleted);
            Assert.True(Directory.Exists(linked), linked);
            Assert.Single(File.ReadAllLines(logger.CurrentPath), line =>
                line.Contains("trace_retention_refused", StringComparison.Ordinal));
        }

        var data = Directory.CreateDirectory(root.Combine("linked")).FullName;
        Junction.Create(Path.Combine(data, "traces"), root.Protected);
        using (var controller = new CaptureValidationController(
                   Path.Combine(data, "mentor_recorder.db"), new(), Services(new TestClock(Now))))
        {
            controller.SweepTraces();
            controller.Start("wifi");
            Until(controller, "state", "FAILED");
        }

        Assert.Equal(before, root.ProtectedContents());
        Assert.Equal(new[] { protectedSession }, Directory.GetDirectories(root.Protected, "*", SearchOption.AllDirectories));
    }

    private static string SessionName(DateTimeOffset written) =>
        written.UtcDateTime.ToString("yyyyMMdd'T'HHmmssfff", CultureInfo.InvariantCulture) + "-" + Guid.NewGuid().ToString("D");

    private static string Session(CaptureValidationController controller, DateTimeOffset written) =>
        Directory.CreateDirectory(Path.Combine(controller.TraceDirectory, SessionName(written))).FullName;

    private static CaptureValidationServices Services(TestClock clock)
    {
        var services = CaptureValidationTestKit.Services();
        return services with { Trace = services.Trace with { Clock = clock } };
    }
}
