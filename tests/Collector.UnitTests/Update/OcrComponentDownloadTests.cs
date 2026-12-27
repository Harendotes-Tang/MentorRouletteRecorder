using MentorRecorder.Collector.Update;

namespace MentorRecorder.Collector.UnitTests;

public sealed class OcrComponentDownloadTests : IDisposable
{
    private const string Version = "1.10.3";
    private const string Archive = "MentorRecorder-1.10.3-ocr-win-x64.zip";
    private readonly TempDirectory _root = new("OcrDownload", strict: true);
    private readonly UpdateTransport _transport = new();
    private readonly List<(long Bytes, long Total)> _progress = new();
    private string Destination => Path.Combine(_root.Path, "component.zip");
    private static Uri Primary => new(UpdateTransport.InstallerUri(Version), Archive);
    private static Uri Mirror => UpdateCheckClient.GitCodeAssetUri(Version, Archive);

    public void Dispose() => _root.Dispose();

    private Task Download(bool mirror = false, string version = Version, CancellationToken token = default,
        Func<string, string?>? readEnvironment = null, UpdateDownloadLimits? limits = null, Action<long, long>? onProgress = null) =>
        OcrComponentDownload.DownloadAsync(version, mirror, Destination, onProgress ?? ((bytes, total) => _progress.Add((bytes, total))),
            token, new UpdateCheckClient(_transport.Send, readEnvironment: readEnvironment ?? (_ => null)),
            limits ?? UpdateDownloadLimits.Default with { MaxBytes = OcrComponentDownload.MaxBytes });

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task FetchesOnlyTheChosenAssetAndFollowsItsReleaseRedirect(bool mirror)
    {
        var start = mirror ? Mirror : Primary;
        var target = mirror
            ? new Uri(new Uri(UpdateCheckClient.GitCodeInstallerUrl(Version)!), Archive)
            : new Uri($"https://{UpdateCheckClient.AssetHosts.First()}/opaque?sig=1");
        byte[] bytes = [1, 4, 9];
        _transport.OnRedirect(start, target).On(target, bytes);
        await Download(mirror);
        Assert.Equal(new[] { start, target }, _transport.Requests);
        Assert.Equal(bytes, File.ReadAllBytes(Destination));
        Assert.Equal(new[] { (0L, 3L), (3L, 3L) }, _progress);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task PrereleaseCanFetchItsOwnComponentWithoutEnablingInstallerUpdates(bool mirror)
    {
        const string tag = "1.10.3-beta.2";
        var uri = new Uri((mirror ? Mirror : Primary).AbsoluteUri.Replace(Version, tag, StringComparison.Ordinal));
        _transport.On(uri, "data");
        await Download(mirror, tag);
        Assert.Equal(uri, Assert.Single(_transport.Requests));
        Assert.Null(UpdateCheckClient.InstallerUrl(tag));
        Assert.Throws<ArgumentException>(() => UpdateCheckClient.GitCodeAssetUri(tag, $"MentorRecorder-{tag}-setup.exe"));
    }

    [Theory]
    [InlineData("1.10.3-preview/other")]
    [InlineData("1.10.3-%2f")]
    [InlineData("1.10.3-preview?x=1")]
    [InlineData("1.10.3-beta..1")]
    [InlineData("1.10.3+build")]
    [InlineData("1.10.3 ")]
    public async Task RefusesNonReleasePathElementsBeforeSending(string version)
    {
        await Assert.ThrowsAsync<ArgumentException>(() => Download(version: version));
        Assert.Empty(_transport.Requests);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task RedirectCannotChangeFileOrSwitchSources(bool mirror)
    {
        var start = mirror ? Mirror : Primary;
        var different = new Uri(start.AbsoluteUri.Replace(Archive, "MentorRecorder-1.10.3-setup.exe", StringComparison.Ordinal));
        _transport.OnRedirect(start, different).On(different, "wrong file");
        await Assert.ThrowsAsync<IOException>(() => Download(mirror));
        Assert.Equal(start, Assert.Single(_transport.Requests));
        Assert.False(File.Exists(Destination));
    }

    [Fact]
    public async Task PrimaryFailureRequiresExplicitMirrorSelection()
    {
        _transport.On(Primary, 404).On(Mirror, "data");
        await Assert.ThrowsAsync<IOException>(() => Download());
        Assert.Equal(Primary, Assert.Single(_transport.Requests));
        Assert.False(File.Exists(Destination));
    }

    [Theory]
    [InlineData(100, 0)]
    [InlineData(null, 6)]
    [InlineData(4, 3)]
    [InlineData(0, 0)]
    public async Task RefusesOversizeTruncatedOrEmptyBodiesAndCleansUp(int? declared, int actual)
    {
        var body = new MemoryStream(new byte[actual]);
        _transport.On(Primary, (uri, _) => Task.FromResult(new UpdateTransportResponse(200, uri, null, declared, body)));
        await Assert.ThrowsAsync<IOException>(() => Download(limits: UpdateDownloadLimits.Default with { MaxBytes = 5 }));
        Assert.False(body.CanRead);
        Assert.False(File.Exists(Destination));
        if (declared > 5) Assert.Empty(_progress);
    }

    [Fact]
    public async Task CallerCanCancelAfterFirstWriteWithoutLeavingPartialArchive()
    {
        using var stop = new CancellationTokenSource();
        _transport.On(Primary, new byte[200_000]);
        await Assert.ThrowsAnyAsync<OperationCanceledException>(() => Download(token: stop.Token, onProgress: (received, _) =>
        {
            if (received > 0) stop.Cancel();
        }));
        Assert.True(stop.IsCancellationRequested);
        Assert.False(File.Exists(Destination));
    }

    [Fact]
    public async Task DisabledBeforeOrDuringTransferNeverLeavesAFile()
    {
        _transport.On(Primary, new byte[200_000]);
        await Assert.ThrowsAsync<IOException>(() => Download(readEnvironment: _ => "1"));
        Assert.Empty(_transport.Requests);
        var disabled = false;
        await Assert.ThrowsAsync<IOException>(() => Download(readEnvironment: _ => disabled ? "1" : null,
            onProgress: (bytes, _) => disabled = bytes > 0));
        Assert.True(disabled);
        Assert.False(File.Exists(Destination));
    }

    [Fact]
    public async Task IdleTimeoutRefusesAStalledRequestWithoutSwitchingSources()
    {
        _transport.On(Primary, UpdateTransport.NeverAnswers);
        var limits = UpdateDownloadLimits.Default with { IdleTimeout = TimeSpan.FromMilliseconds(100) };
        await Assert.ThrowsAsync<IOException>(() => Download(limits: limits));
        Assert.Single(_transport.Requests);
        Assert.False(File.Exists(Destination));
    }

    [Fact]
    public async Task ExistingDestinationIsNeverReplacedOrDeleted()
    {
        File.WriteAllText(Destination, "keep");
        _transport.On(Primary, "data");
        await Assert.ThrowsAsync<IOException>(() => Download());
        Assert.Equal("keep", File.ReadAllText(Destination));
    }
}
