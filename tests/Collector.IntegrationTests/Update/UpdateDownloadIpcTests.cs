using System.Diagnostics;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Update;

namespace MentorRecorder.Collector.IntegrationTests;

/// <summary>
/// 下载并安装 over the real pipe (docs/privacy-boundary.md section 8.6): <c>StartUpdateDownload</c>,
/// <c>CancelUpdateDownload</c> and the <c>download</c> object every <c>UpdateStatus</c> carries, each answer validated
/// against the contract. The transport is a fake that serves the three published files from memory; nothing here
/// reaches a release host.
/// </summary>
public sealed class UpdateDownloadIpcTests
{
    private const string Published = "9.8.7";

    private static readonly TimeSpan Patience = TimeSpan.FromSeconds(10);

    private static readonly byte[] Installer = Enumerable.Range(0, 150_000).Select(i => (byte)(i * 7 % 253)).ToArray();

    private static string Sha(byte[] bytes) => Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();

    private static JsonObject Download(JsonObject response) => response["update"]!["download"]!.AsObject();

    private static async Task<JsonObject> StatusAsync(PipeClient client)
    {
        var status = (await client.SendAsync("GetStatus")).Require();
        ContractSchema.Validate("$defs/Responses/GetStatus", status, "status with download");
        ContractSchema.Validate("$defs/UpdateDownload", status["update"]!["download"], "download in status");
        return status;
    }

    [Fact]
    public async Task EveryUpdateStatusCarriesTheDownloadIdleUntilOneIsAsked()
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();

        var status = await StatusAsync(client);
        var checkedNow = (await client.SendAsync("CheckUpdateNow")).Require();

        ContractSchema.Validate("$defs/Responses/CheckUpdateNow", checkedNow, "check now with download");
        foreach (var download in new[] { Download(status), Download(checkedNow) })
        {
            Assert.Equal("{\"state\":\"IDLE\"}", download.ToJsonString());
        }
    }

    /// <summary>
    /// What became of an answered GitCode offer is rendered as <c>mirror_outcome</c> with exactly the contract's values;
    /// a value outside them is refused (audit 2026-11-20, F-2).
    /// </summary>
    [Theory]
    [InlineData("switched", true)]
    [InlineData("declined", true)]
    [InlineData("not_switched_faster_primary", true)]
    [InlineData("not_switched_mirror_unavailable", true)]
    [InlineData("not_switched_primary_ended", true)]
    [InlineData("SWITCHED", false)]
    public void AnAnsweredMirrorOfferIsRenderedWithTheContractsValues(string outcome, bool valid)
    {
        var ready = UpdateDownloadSnapshot.Ready(Published, 3, 3, @"C:\data\updates\MentorRecorder-9.8.7-setup.exe",
            new string('a', 64)) with { MirrorOutcome = outcome };
        var failed = UpdateDownloadSnapshot.Failed(Published, UpdateDownloadFailure.Timeout) with { MirrorOutcome = outcome };
        foreach (var snapshot in new[] { ready, failed })
        {
            var wire = UpdateWire.Download(snapshot);
            Assert.Equal(outcome, wire["mirror_outcome"]!.GetValue<string>());
            Assert.Equal(valid, ContractSchema.Evaluate("$defs/UpdateDownload", wire).IsValid);
        }
    }

    /// <summary>
    /// The whole round: a check learns the version, the download is asked for, GetStatus is polled until it is
    /// READY, and every answer on the way validates. The three requests sent are the metadata, the checksum and the
    /// installer, in that order, and nothing else.
    /// </summary>
    [Fact]
    public async Task ADownloadOverThePipeEndsReadyAndEveryAnswerValidates()
    {
        var transport = new Transport();
        await using var fixture = ServerFixture.Start(updateCheckClient: transport.Client());
        await using var client = await fixture.ConnectAsync();
        Assert.Equal("CHECKED", (await client.SendAsync("CheckUpdateNow")).Require()["outcome"]!.GetValue<string>());

        var started = (await client.SendAsync("StartUpdateDownload")).Require();
        ContractSchema.Validate("$defs/Responses/StartUpdateDownload", started, "download started");
        Assert.Contains(Download(started)["state"]!.GetValue<string>(), new[] { "DOWNLOADING", "VERIFYING", "READY" });

        var download = await PollAsync(client, state => state == "READY");
        Assert.Equal(Published, download["version"]!.GetValue<string>());
        Assert.Equal(InstallerPath(fixture), download["file_path"]!.GetValue<string>());
        Assert.Equal(Sha(Installer), download["sha256"]!.GetValue<string>());
        Assert.Equal(Installer.Length, download["received_bytes"]!.GetValue<long>());
        Assert.Equal(Installer.Length, download["total_bytes"]!.GetValue<long>());
        Assert.Equal(Installer, await File.ReadAllBytesAsync(InstallerPath(fixture)));

        // Cancel has nothing to stop once the installer is ready.
        var cancelled = (await client.SendAsync("CancelUpdateDownload")).Require();
        ContractSchema.Validate("$defs/Responses/CancelUpdateDownload", cancelled, "cancel when ready");
        Assert.Equal("READY", Download(cancelled)["state"]!.GetValue<string>());

        Assert.Equal(
            new[]
            {
                UpdateCheckClient.MetadataUri().AbsoluteUri,
                UpdateCheckClient.ChecksumUrl(Published),
                UpdateCheckClient.InstallerUrl(Published),
            },
            transport.Requests.Select(uri => uri.AbsoluteUri));
    }

    [Fact]
    public async Task NothingToDownloadIsAFailureWithASentenceAndSendsNothing()
    {
        // The fixture's own client throws on any request, so a NO_UPDATE answer is also proof that none was sent.
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();

        foreach (var payload in new[] { new JsonObject(), new JsonObject { ["reinstall"] = true } })
        {
            var answer = (await client.SendAsync("StartUpdateDownload", payload)).Require();

            ContractSchema.Validate("$defs/Responses/StartUpdateDownload", answer, "nothing to download");
            var download = Download(answer);
            Assert.Equal("FAILED", download["state"]!.GetValue<string>());
            Assert.Equal("NO_UPDATE", download["failure"]!.GetValue<string>());
            Assert.False(string.IsNullOrWhiteSpace(download["message"]!.GetValue<string>()));
            Assert.False(download.ContainsKey("version"));
        }

        Assert.Equal("FAILED", Download(await StatusAsync(client))["state"]!.GetValue<string>());
    }

    [Fact]
    public async Task TheSettingOffIsDisabledOverThePipe()
    {
        var transport = new Transport();
        await using var fixture = ServerFixture.Start(updateCheckClient: transport.Client());
        await using var client = await fixture.ConnectAsync();
        (await client.SendAsync("CheckUpdateNow")).Require();
        (await client.SendAsync("UpdateCaptureSettings", new JsonObject { ["update_check_enabled"] = false })).Require();

        var answer = (await client.SendAsync("StartUpdateDownload")).Require();

        ContractSchema.Validate("$defs/Responses/StartUpdateDownload", answer, "download disabled");
        Assert.Equal("DISABLED", Download(answer)["failure"]!.GetValue<string>());
        Assert.Single(transport.Requests);
    }

    /// <summary>
    /// Switched off, nothing is offered (docs/privacy-boundary.md §8.4): turning the update check off in the settings
    /// stops a download in flight at once - the read abandoned, the partial file removed - and the status says why.
    /// </summary>
    [Fact]
    public async Task TurningTheCheckOffStopsARunningDownloadAndKeepsNothing()
    {
        var transport = new Transport { StallAfter = 40_000 };
        await using var fixture = ServerFixture.Start(updateCheckClient: transport.Client());
        await using var client = await fixture.ConnectAsync();
        (await client.SendAsync("CheckUpdateNow")).Require();
        (await client.SendAsync("StartUpdateDownload")).Require();
        await PollDownloadAsync(client, download => download["received_bytes"]?.GetValue<long>() > 0);
        var part = InstallerPath(fixture) + ".part";
        Assert.True(File.Exists(part));

        (await client.SendAsync("UpdateCaptureSettings", new JsonObject { ["update_check_enabled"] = false })).Require();
        var download = Download(await StatusAsync(client));

        Assert.Equal("FAILED", download["state"]!.GetValue<string>());
        Assert.Equal("DISABLED", download["failure"]!.GetValue<string>());
        Assert.False(string.IsNullOrWhiteSpace(download["message"]!.GetValue<string>()));
        await transport.BodyCancelled.WaitAsync(Patience);
        await Poll.UntilAsync(() => !File.Exists(part), "the partial file must be removed");
        Assert.False(File.Exists(InstallerPath(fixture)));
    }

    /// <summary>Turning the check off while an installer is READY withdraws it: no 立即安装 is left on offer.</summary>
    [Fact]
    public async Task TurningTheCheckOffWithdrawsAReadyInstaller()
    {
        var transport = new Transport();
        await using var fixture = ServerFixture.Start(updateCheckClient: transport.Client());
        await using var client = await fixture.ConnectAsync();
        (await client.SendAsync("CheckUpdateNow")).Require();
        (await client.SendAsync("StartUpdateDownload")).Require();
        await PollAsync(client, state => state == "READY");
        Assert.True(File.Exists(InstallerPath(fixture)));

        (await client.SendAsync("UpdateCaptureSettings", new JsonObject { ["update_check_enabled"] = false })).Require();
        var status = await StatusAsync(client);

        Assert.False(status["update"]!["enabled"]!.GetValue<bool>());
        Assert.Equal("FAILED", Download(status)["state"]!.GetValue<string>());
        Assert.Equal("DISABLED", Download(status)["failure"]!.GetValue<string>());
        Assert.False(File.Exists(InstallerPath(fixture)));
    }

    [Theory]
    [InlineData("StartUpdateDownload", "{\"reinstall\":\"yes\"}")]
    [InlineData("StartUpdateDownload", "{\"reinstall\":1}")]
    [InlineData("StartUpdateDownload", "{\"version\":\"9.8.7\"}")]
    [InlineData("StartUpdateDownload", "{\"expected_version\":\"1.2.3-beta.1\"}")]
    [InlineData("StartUpdateDownload", "{\"expected_version\":null}")]
    [InlineData("StartUpdateDownload", "{\"expected_version\":123}")]
    [InlineData("CancelUpdateDownload", "{\"reinstall\":true}")]
    [InlineData("ResolveUpdateMirrorOffer", "{\"offer_id\":\"missing\",\"use_gitcode\":true}")]
    [InlineData("ResolveUpdateMirrorOffer", "{\"offer_id\":\"+0000001-0000-0000-0000-000000000000\",\"use_gitcode\":true}")]
    [InlineData("ResolveUpdateMirrorOffer", "{\"offer_id\":\"0x000001-0000-0000-0000-000000000000\",\"use_gitcode\":true}")]
    [InlineData("ResolveUpdateMirrorOffer", "{\"offer_id\":\"aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee\\n\",\"use_gitcode\":true}")]
    [InlineData("ResolveUpdateMirrorOffer", "{\"offer_id\":\"11111111-2222-4333-8444-666666666706\"}")]
    public async Task APayloadTheContractDoesNotDeclareIsRefused(string messageType, string payload)
    {
        await using var fixture = ServerFixture.Start();

        var response = await fixture.CallAsync(messageType, JsonNode.Parse(payload)!.AsObject());

        Assert.Equal(ErrorCodes.BadRequest, response.ErrorCode);
    }

    /// <summary>
    /// Both messages answer at once: with the checksum request held open on the network side, a start, a status
    /// poll and a cancel on the same connection are all answered, each well inside an ordinary poll's deadline.
    /// </summary>
    [Fact]
    public async Task NeitherMessageHoldsUpOtherRequestsOnTheSameConnection()
    {
        var transport = new Transport { HoldChecksum = true };
        await using var fixture = ServerFixture.Start(updateCheckClient: transport.Client());
        await using var client = await fixture.ConnectAsync();
        try
        {
            (await client.SendAsync("CheckUpdateNow")).Require();
            var quick = TimeSpan.FromSeconds(3);
            var waited = Stopwatch.StartNew();

            var started = (await client.SendAsync("StartUpdateDownload", timeout: quick)).Require();
            await transport.ChecksumAsked.WaitAsync(Patience);
            var polled = (await client.SendAsync("GetStatus", timeout: quick)).Require();
            var cancelled = (await client.SendAsync("CancelUpdateDownload", timeout: quick)).Require();
            var after = (await client.SendAsync("GetStatus", timeout: quick)).Require();

            Assert.True(waited.Elapsed < Patience, "the answers must not wait for the download");
            Assert.Equal("DOWNLOADING", Download(started)["state"]!.GetValue<string>());
            Assert.Equal("DOWNLOADING", Download(polled)["state"]!.GetValue<string>());
            Assert.Equal("IDLE", Download(cancelled)["state"]!.GetValue<string>());
            Assert.Equal("IDLE", Download(after)["state"]!.GetValue<string>());
            ContractSchema.Validate("$defs/Responses/CancelUpdateDownload", cancelled, "cancel while downloading");
            ContractSchema.Validate("$defs/Responses/GetStatus", polled, "status while downloading");
            await transport.ChecksumReleased.WaitAsync(Patience);
        }
        finally
        {
            transport.Release();
        }
    }

    [Fact]
    public async Task AReplacementAndStatusAnswerBeforeThePreviousDownloadFinishesOnTheSamePipe()
    {
        var clock = new DownloadClock();
        var transport = new Transport { HoldChecksum = true, HoldCleanup = true };
        await using var fixture = ServerFixture.Start(updateCheckClient: transport.Client(), clock: clock);
        await using var client = await fixture.ConnectAsync();
        try
        {
            (await client.SendAsync("CheckUpdateNow")).Require();
            (await client.SendAsync("StartUpdateDownload")).Require();
            await transport.ChecksumAsked.WaitAsync(Patience);
            clock.Elapsed += UpdateDownloadLimits.Default.StartInterval;
            transport.Latest = "9.8.8";
            // Refresh the cache without a status read withdrawing the previous transfer before Start.
            await fixture.Host.Updates.CheckNowAsync();
            var start = (await client.SendAsync("StartUpdateDownload",
                new JsonObject { ["expected_version"] = transport.Latest })).Require();
            Assert.Equal("DOWNLOADING", Download(start)["state"]!.GetValue<string>());
            await transport.ChecksumReleased.WaitAsync(Patience);
            var status = Download(await StatusAsync(client));
            Assert.Equal(transport.Latest, status["version"]!.GetValue<string>());
            Assert.Equal("DOWNLOADING", status["state"]!.GetValue<string>());
            var cancelled = (await client.SendAsync("CancelUpdateDownload")).Require();
            Assert.Equal("IDLE", Download(cancelled)["state"]!.GetValue<string>());
            Assert.DoesNotContain(transport.Requests, uri => uri.AbsoluteUri == UpdateCheckClient.ChecksumUrl(transport.Latest));
        }
        finally
        {
            transport.Release();
        }
    }

    private sealed class DownloadClock : IClock
    {
        public DateTimeOffset UtcNow { get; } = DateTimeOffset.UtcNow;
        public TimeSpan Elapsed { get; set; }
    }

    /// <summary>
    /// Stopping the Collector mid-download is a cancel: the read in flight is abandoned and the partial file is
    /// removed before the host has finished closing.
    /// </summary>
    [Fact]
    public async Task StoppingTheCollectorMidDownloadLeavesNoPartialFile()
    {
        // Windows can hold a WAL handle briefly; the temp cleaner will get it.
        using var directory = new TempDirectory("IntegrationTests");
        var transport = new Transport { StallAfter = 40_000 };
        var host = ServerFixture.OpenHost(directory.Combine("test.db"), transport.Client());
        var part = directory.Combine("updates", "MentorRecorder-" + Published + "-setup.exe.part");
        try
        {
            Assert.Equal(UpdateCheckRequestOutcome.Checked, await host.Updates.CheckNowIfAllowedAsync());
            Assert.Equal(UpdateDownloadState.Downloading, host.UpdateDownloads.Start().State);
            var waited = Stopwatch.StartNew();
            while (host.UpdateDownloads.Snapshot().ReceivedBytes is not > 0)
            {
                Assert.True(waited.Elapsed < Patience, "the download must be under way");
                await Task.Delay(10);
            }

            Assert.True(File.Exists(part));
        }
        finally
        {
            host.Dispose();
        }

        Assert.True(transport.BodyCancelled.IsCompleted, "the read in flight must have been cancelled");
        Assert.False(File.Exists(part));
        Assert.False(File.Exists(part[..^".part".Length]));
    }

    private static Task<JsonObject> PollAsync(PipeClient client, Func<string, bool> until) =>
        PollDownloadAsync(client, download => until(download["state"]!.GetValue<string>()));

    private static async Task<JsonObject> PollDownloadAsync(PipeClient client, Func<JsonObject, bool> until)
    {
        var waited = Stopwatch.StartNew();
        while (true)
        {
            var download = Download(await StatusAsync(client));
            if (until(download))
            {
                return download;
            }

            Assert.True(waited.Elapsed < Patience, "download stuck in " + download.ToJsonString());
            await Task.Delay(20);
        }
    }

    private static string InstallerPath(ServerFixture fixture) =>
        Path.Combine(fixture.DataDirectory, "updates", "MentorRecorder-" + Published + "-setup.exe");

    // ---------------------------------------------------------------------------- test double

    /// <summary>Serves the metadata, the checksum and the installer of <see cref="Published"/> from memory.</summary>
    private sealed class Transport
    {
        private readonly List<Uri> _requests = new();
        private readonly TaskCompletionSource _checksumAsked = new(TaskCreationOptions.RunContinuationsAsynchronously);
        private readonly TaskCompletionSource _checksumReleased = new(TaskCreationOptions.RunContinuationsAsynchronously);
        private readonly TaskCompletionSource _release = new(TaskCreationOptions.RunContinuationsAsynchronously);
        private StallingStream? _body;

        /// <summary>Holds the checksum request until it is cancelled or <see cref="Release"/> is called.</summary>
        public bool HoldChecksum { get; init; }

        /// <summary>Keeps the cancelled request alive until the test releases it.</summary>
        public bool HoldCleanup { get; init; }

        public string Latest { get; set; } = Published;

        /// <summary>Serves this many installer bytes, then stalls until the read is cancelled.</summary>
        public int? StallAfter { get; init; }

        public Task ChecksumAsked => _checksumAsked.Task;

        /// <summary>Completes when the held checksum request has ended, cancelled or released.</summary>
        public Task ChecksumReleased => _checksumReleased.Task;

        /// <summary>Completes once the stalled installer read has been cancelled; never, if the installer was not asked for.</summary>
        public Task BodyCancelled => Volatile.Read(ref _body)?.Stalled ?? new TaskCompletionSource().Task;

        public IReadOnlyList<Uri> Requests
        {
            get
            {
                lock (_requests)
                {
                    return _requests.ToArray();
                }
            }
        }

        public UpdateCheckClient Client() => new(SendAsync, readEnvironment: _ => null);

        public void Release() => _release.TrySetResult();

        private async Task<UpdateTransportResponse> SendAsync(Uri uri, CancellationToken cancellationToken)
        {
            lock (_requests)
            {
                _requests.Add(uri);
            }

            var address = uri.AbsoluteUri;
            if (address == UpdateCheckClient.MetadataUri().AbsoluteUri)
            {
                return Body(uri, Encoding.UTF8.GetBytes(UpdateMetadataFixture.Universal(Latest)));
            }

            if (address == UpdateCheckClient.ChecksumUrl(Published))
            {
                return await ChecksumAsync(uri, cancellationToken).ConfigureAwait(false);
            }

            if (address == UpdateCheckClient.InstallerUrl(Published))
            {
                if (StallAfter is { } served)
                {
                    var stalling = new StallingStream(Installer[..served]);
                    Volatile.Write(ref _body, stalling);
                    return new UpdateTransportResponse(200, uri, null, Installer.Length, stalling);
                }

                return new UpdateTransportResponse(200, uri, null, Installer.Length, new MemoryStream(Installer));
            }

            return new UpdateTransportResponse(404, uri, null, 0, new MemoryStream());
        }

        private async Task<UpdateTransportResponse> ChecksumAsync(Uri uri, CancellationToken cancellationToken)
        {
            _checksumAsked.TrySetResult();
            if (HoldChecksum)
            {
                try
                {
                    await _release.Task.WaitAsync(cancellationToken).ConfigureAwait(false);
                }
                finally
                {
                    _checksumReleased.TrySetResult();
                    if (HoldCleanup)
                        await _release.Task.ConfigureAwait(false);
                }
            }

            return Body(uri, Encoding.ASCII.GetBytes(Sha(Installer) + "  MentorRecorder-" + Published + "-setup.exe\r\n"));
        }

        private static UpdateTransportResponse Body(Uri uri, byte[] bytes) =>
            new(200, uri, null, bytes.Length, new MemoryStream(bytes));
    }
}
