using System.Net;
using MentorRecorder.Collector.Capture;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>Opt-in real Npcap lifecycle check; never sends traffic or retains/logs received bytes.</summary>
public sealed class NpcapPacketSmokeTests
{
    [NpcapSmokeFact]
    public void PlannedNativeInterfacesShareOnePollingReaderAndReleaseAllHandles()
    {
        var id = Environment.GetEnvironmentVariable("MR_NPCAP_SMOKE_ADAPTER")!;
        var adapters = new AdapterEnumerator().List(Environment.ProcessId, id);
        var selected = AdapterEnumerator.Find(adapters, id);
        Assert.NotNull(selected);
        var plan = CapturePathPlan.Create(adapters, selected, automatic: true);
        var options = new CaptureStartOptions("native-plan-smoke", Environment.ProcessId,
            selected.BindAddress, selected.Id, OodleMode.LibraryTcp, null, null) { PathPlan = plan };
        using var reader = new MultiplexedNpcapPacketReader(options);
        reader.Open();
        var status = reader.PathStatus;
        Assert.Equal(plan.Bindings.Count, status.CandidateInterfaces);
        Assert.True(status.OpenInterfaces > 0);
        Assert.Equal(status.CandidateInterfaces, status.OpenInterfaces + status.OpenFailures);
        if (CapturePathPlan.IsCanonicalLoopback(id)) Assert.True(status.LoopbackOpened);
        var until = Environment.TickCount64 + 250;
        while (Environment.TickCount64 < until)
        {
            reader.Read((_, _) => { });
            Thread.Sleep(5);
        }
        reader.Dispose();
        Assert.Equal(0, reader.PathStatus.OpenInterfaces);
    }

    [NpcapSmokeFact]
    public void ExactSelectedAdapterOpensReadsAndClosesWithoutGameOrOodle()
    {
        var ip = IPAddress.Parse(Environment.GetEnvironmentVariable("MR_NPCAP_SMOKE_IP")!);
        var id = Environment.GetEnvironmentVariable("MR_NPCAP_SMOKE_ADAPTER");
        var options = new CaptureStartOptions("native-lifecycle-smoke", Environment.ProcessId, ip, id,
            OodleMode.LibraryTcp, null, null);
        using var reader = new NpcapPacketReader(options);
        reader.Open();
        Assert.Equal(1, reader.PathStatus.OpenInterfaces);
        var until = Environment.TickCount64 + 250;
        while (Environment.TickCount64 < until)
        {
            reader.Read((_, _) => { });
            Thread.Sleep(5);
        }
        reader.Dispose();
        // Closed, not merely abandoned (R4, L-C11): nothing is open and the device can no longer be read.
        Assert.Equal(0, reader.PathStatus.OpenInterfaces);
        Assert.Throws<InvalidOperationException>(() => reader.Read((_, _) => { }));
    }

    private sealed class NpcapSmokeFactAttribute : FactAttribute
    {
        public NpcapSmokeFactAttribute()
        {
            if (string.IsNullOrWhiteSpace(Environment.GetEnvironmentVariable("MR_NPCAP_SMOKE_IP")) ||
                string.IsNullOrWhiteSpace(Environment.GetEnvironmentVariable("MR_NPCAP_SMOKE_ADAPTER")))
                Skip = "Requires explicit MR_NPCAP_SMOKE_IP and MR_NPCAP_SMOKE_ADAPTER; no adapter fallback.";
        }
    }
}
