using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Storage.Repositories;
using static MentorRecorder.Collector.UnitTests.DeclaredCapture;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// What the CaptureController*Tests classes share: a controller on a declared machine (see
/// <see cref="DeclaredCapture"/>) with the game, the adapters and the profile a test sets, fake sources it can make
/// fail at start, and a sink and lifecycle listener of its choosing. Every source the factory made is disposed with
/// the test database.
/// </summary>
public abstract class CaptureControllerTestBase : IDisposable
{
    private protected readonly TestDatabase _database = new();
    protected readonly SettingsRepository _settings;
    private protected readonly List<FakeCaptureSource> _sources = new();
    private protected readonly RecordingStatusListener _status = new();
    private protected readonly RecordingLifecycleListener _lifecycle = new();
    private protected readonly FakeGameProcessProvider _processes = new();
    private protected readonly FakeProcessTcpTable _tcp = new();
    private protected readonly FakeAdapterProvider _adapters = new();
    private protected FakeNpcapEnvironment _npcap = FakeNpcapEnvironment.Healthy();
    private protected FakeProfileStatusProvider _profile = new(ProfileStatus.Verified);
    protected IDecodedMessageSink? _sink;
    protected CollectorException? _startFailure;
    protected string? _faultDuringStart;
    protected UserText? _faultTextDuringStart;

    protected CaptureControllerTestBase()
    {
        _settings = _database.Settings();
        _adapters.Add("wifi", "Wi-Fi", addresses: "192.168.31.77");
    }

    /// <summary>
    /// The most recently created source. The controller owns and disposes the source it was
    /// handed, so a restart legitimately gets a fresh one; the factory records them all.
    /// </summary>
    private protected FakeCaptureSource Source => _sources[^1];

    protected int StartCount => _sources.Sum(source => source.StartCount);

    protected int StopCount => _sources.Sum(source => source.StopCount);

    protected void AddSecondGame()
    {
        _processes.Add(GameProcessLocator.Dx11ProcessName, 9876, DateTimeOffset.UnixEpoch.AddMinutes(1),
            @"D:\SdoA\Other\game\ffxiv_dx11.exe");
        _tcp.With(9876, "192.168.31.77");
    }

    protected void WithGame(bool withTraffic = true)
    {
        _processes.Add(
            GameProcessLocator.Dx11ProcessName,
            4321,
            DateTimeOffset.UnixEpoch,
            CnExecutable);
        if (withTraffic)
        {
            _tcp.With(4321, "192.168.31.77");
        }
    }

    protected CaptureController Build() => new(Services());

    protected ICaptureSource CreateSource()
    {
        var source = new FakeCaptureSource
        {
            StartFailure = _startFailure,
            FaultDuringStart = _faultDuringStart,
            FaultTextDuringStart = _faultTextDuringStart,
        };
        _sources.Add(source);
        return source;
    }

    protected CaptureServices Services() =>
        DeclaredCapture.Services(_database, _settings, _processes, _adapters, _tcp, CreateSource) with
        {
            Npcap = new NpcapDetector(_npcap),
            Profile = _profile,
            Sink = _sink,
            Lifecycle = _lifecycle,
            StatusListener = _status,
        };

    public void Dispose()
    {
        foreach (var source in _sources)
        {
            source.Dispose();
        }

        _database.Dispose();
    }
}
