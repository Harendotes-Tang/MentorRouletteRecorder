using MentorRecorder.Collector.Capture;

namespace MentorRecorder.Collector.UnitTests;

public sealed class MachinaCleanupTests
{
    [Theory]
    [InlineData(true, false)]
    [InlineData(false, true)]
    [InlineData(true, true)]
    public void NativeCleanupFailuresAreObservableAndKeepTheSameMonitorForRetry(bool failStop, bool failDispose)
    {
        var native = new NativeMonitor { FailStop = failStop, FailDispose = failDispose };
        var created = 0;
        var source = new MachinaCaptureSource(_ => { created++; return native; });
        source.Start(new CaptureStartOptions("synthetic", 42, null, null, OodleMode.LibraryTcp, null, null), new NullCaptureObserver());
        // The native call itself failed, and it is that failure the caller sees (R4, L-M1): any exception thrown before
        // the native call would pass ThrowsAny. A stage that succeeded is not repeated; the failing one is retried.
        var fault = failStop ? "native stop fault" : "native dispose fault";
        try
        {
            Assert.Equal(fault, Assert.Throws<IOException>(source.Stop).Message);
            Assert.True(source.IsRunning);
            Assert.Equal(fault, Assert.Throws<IOException>(source.Dispose).Message);
            Assert.True(source.IsRunning);
            Assert.Equal(1, created);
        }
        finally { native.FailStop = native.FailDispose = false; source.Dispose(); }
        Assert.False(source.IsRunning);
        Assert.True(native.Released);
        Assert.Equal(failStop ? 3 : 1, native.StopCalls);
        Assert.Equal(failStop ? 1 : 3, native.DisposeCalls);
    }

    internal sealed class NativeMonitor : IMachinaMonitor
    {
        public bool FailStop, FailDispose, Released;
        public bool FailStart = false;
        public int StopCalls, DisposeCalls;
        public void Start() { if (FailStart) throw new IOException("start fault"); }
        public void Stop() { StopCalls++; if (FailStop) throw new IOException("native stop fault"); }
        public void Dispose() { DisposeCalls++; if (FailDispose) throw new IOException("native dispose fault"); Released = true; }
        public void DetachCallbacks() { }
    }
}
