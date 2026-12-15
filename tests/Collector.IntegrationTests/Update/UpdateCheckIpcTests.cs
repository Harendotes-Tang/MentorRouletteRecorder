using System.Text;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Update;

namespace MentorRecorder.Collector.IntegrationTests;

/// <summary>
/// The update check over the real pipe: what <c>GetStatus</c> says about it, and the switch that
/// governs it. The fixture's update client refuses to send, so a status frame that somehow reached
/// a release host would fail here rather than in the field.
/// </summary>
public sealed class UpdateCheckIpcTests
{
    [Fact]
    public async Task AutomaticAndManualChecksExposeOnlyTheApplicableSecurityRelease()
    {
        var requests = 0;
        var client = new UpdateCheckClient((uri, _) =>
        {
            Interlocked.Increment(ref requests);
            var body = Encoding.UTF8.GetBytes("""
                {"version":"9.8.7","update_policy":{"all":"9.8.5","CN":"9.8.5","TC":"9.8.7","GLOBAL":"9.8.5","security":"9.8.4"}}
                """);
            return Task.FromResult(new UpdateTransportResponse(200, uri, null, body.Length, new MemoryStream(body)));
        }, readEnvironment: _ => null);
        await using var fixture = ServerFixture.Start(updateCheckClient: client);
        foreach (var method in new[] { "CheckUpdateNow", "GetStatus" })
        {
            var update = (await fixture.CallAsync(method)).Require()["update"]!.AsObject();
            ContractSchema.Validate("$defs/UpdateStatus", update, "regional security status");
            Assert.Equal("9.8.5", update["latest_version"]!.GetValue<string>());
            Assert.Equal("9.8.4", update["security_version"]!.GetValue<string>());
            Assert.Equal(UpdateCheckClient.InstallerUrl("9.8.5"), update["installer_url"]!.GetValue<string>());
        }
        var stale = (await fixture.CallAsync("StartUpdateDownload", new JsonObject { ["expected_version"] = "9.8.7" })).Require();
        Assert.Equal("NO_UPDATE", stale["update"]!["download"]!["failure"]!.GetValue<string>());
        Assert.Equal(1, requests);
    }

    [Fact]
    public async Task GetStatusCarriesTheUpdateObject()
    {
        await using var fixture = ServerFixture.Start();

        var status = (await fixture.CallAsync("GetStatus")).Require();
        ContractSchema.Validate("$defs/Responses/GetStatus", status, "status with update");
        var update = status["update"]!.AsObject();

        Assert.True(update["enabled"]!.GetValue<bool>());
        Assert.False(update["update_available"]!.GetValue<bool>());
        Assert.Equal(UpdateCheckClient.ReleaseUrl, update["release_url"]!.GetValue<string>());
        Assert.False(update.ContainsKey("installer_url"));
        ContractSchema.Validate("$defs/UpdateStatus", update, "update status");
    }

    /// <summary>
    /// Once a check has read a version, the status names that version's installer for the user's browser,
    /// in the answer to CheckUpdateNow and in GetStatus alike, and both still validate. The Collector only
    /// reports the address: the one request it sent was for the metadata document.
    /// </summary>
    [Fact]
    public async Task AfterASuccessfulCheckTheStatusNamesTheInstallerOfThatVersion()
    {
        var requested = new List<Uri>();
        var client = new UpdateCheckClient(
            (uri, _) =>
            {
                lock (requested)
                {
                    requested.Add(uri);
                }

                var body = Encoding.UTF8.GetBytes(UpdateMetadataFixture.Universal("9.8.7"));
                return Task.FromResult(new UpdateTransportResponse(200, uri, null, body.Length, new MemoryStream(body)));
            },
            readEnvironment: _ => null);
        await using var fixture = ServerFixture.Start(updateCheckClient: client);
        Assert.Null(fixture.Host.Updates.Snapshot().InstallerUrl);

        var checkedNow = (await fixture.CallAsync("CheckUpdateNow")).Require();
        var status = (await fixture.CallAsync("GetStatus")).Require();

        ContractSchema.Validate("$defs/Responses/CheckUpdateNow", checkedNow, "check now with installer");
        ContractSchema.Validate("$defs/Responses/GetStatus", status, "status with installer");
        var expected = UpdateCheckClient.InstallerUrl("9.8.7");
        Assert.NotNull(expected);
        foreach (var update in new[] { checkedNow["update"]!.AsObject(), status["update"]!.AsObject() })
        {
            ContractSchema.Validate("$defs/UpdateStatus", update, "update status with installer");
            Assert.Equal("9.8.7", update["latest_version"]!.GetValue<string>());
            Assert.Equal(expected, update["installer_url"]!.GetValue<string>());
        }

        lock (requested)
        {
            Assert.NotEmpty(requested);
            Assert.All(requested, uri => Assert.Equal(UpdateCheckClient.MetadataUri(), uri));
        }
    }

    [Fact]
    public async Task AnswersFromTheCacheEvenWhenNoCheckCanSucceed()
    {
        await using var fixture = ServerFixture.Start();

        // The transport throws on every attempt; the status must still answer, every time.
        for (var i = 0; i < 3; i++)
        {
            var update = (await fixture.CallAsync("GetStatus")).Require()["update"]!.AsObject();
            Assert.False(update.ContainsKey("latest_version"));
            Assert.True(update["enabled"]!.GetValue<bool>());
        }
    }

    [Fact]
    public async Task TheSwitchRoundTripsThroughTheSettings()
    {
        await using var fixture = ServerFixture.Start();

        var initial = (await fixture.CallAsync("GetCaptureSettings")).Require();
        Assert.True(initial["update_check_enabled"]!.GetValue<bool>());

        var off = (await fixture.CallAsync(
            "UpdateCaptureSettings", new JsonObject { ["update_check_enabled"] = false })).Require();
        ContractSchema.Validate("$defs/Responses/UpdateCaptureSettings", off, "update switch off");
        Assert.False(off["update_check_enabled"]!.GetValue<bool>());
        Assert.False(fixture.Host.Updates.Snapshot().Enabled);
        Assert.False((await fixture.CallAsync("GetStatus")).Require()["update"]!["enabled"]!.GetValue<bool>());

        // A settings write that names nothing else leaves the other switches alone.
        Assert.True(off["shared_calibration_enabled"]!.GetValue<bool>());
        Assert.Equal(
            initial["follow_game"]!.GetValue<bool>(), off["follow_game"]!.GetValue<bool>());

        var on = (await fixture.CallAsync(
            "UpdateCaptureSettings", new JsonObject { ["update_check_enabled"] = true })).Require();
        Assert.True(on["update_check_enabled"]!.GetValue<bool>());
        Assert.True(fixture.Host.Updates.Snapshot().Enabled);
    }

    [Fact]
    public void TheSwitchSurvivesAReopen()
    {
        // Windows can hold a WAL handle briefly; the temp cleaner will get it.
        using var directory = new TempDirectory("IntegrationTests");
        var databasePath = directory.Combine("test.db");
        using (var host = ServerFixture.OpenHost(databasePath))
        {
            CaptureSettingsStore.Apply(host.Settings, new CaptureSettingsUpdate { UpdateCheckEnabled = false });
        }

        using var reopened = ServerFixture.OpenHost(databasePath);

        Assert.False(CaptureSettingsStore.Read(reopened.Settings).UpdateCheckEnabled);
        Assert.False(reopened.Updates.Snapshot().Enabled);
        Assert.False(reopened.Updates.Observe().Enabled);
    }

    [Theory]
    [InlineData("null")]
    [InlineData("1")]
    [InlineData("\"true\"")]
    public async Task TheSwitchRequiresABoolean(string value)
    {
        await using var fixture = ServerFixture.Start();

        var response = await fixture.CallAsync(
            "UpdateCaptureSettings", new JsonObject { ["update_check_enabled"] = JsonNode.Parse(value) });

        Assert.Equal(ErrorCodes.BadRequest, response.ErrorCode);
    }

    [Fact]
    public async Task TheExportedReportStatesTheCheckWithoutSayingWhereItGoes()
    {
        await using var fixture = ServerFixture.Start();
        using var workspace = new TempDirectory("UpdateReport", strict: true);
        var target = workspace.Combine("report.json");
        Assert.True((await fixture.CallAsync(
            "ExportDiagnosticsReport", new JsonObject { ["target_path"] = target })).Ok);

        var report = JsonNode.Parse(await File.ReadAllTextAsync(target))!.AsObject();
        var update = report["boundary"]!["outbound"]!["update_check"]!;

        Assert.True(update["enabled"]!.GetValue<bool>());
        Assert.False(update["kill_switch"]!.GetValue<bool>());
        Assert.DoesNotContain(
            UpdateCheckClient.Repository, report.ToJsonString(), StringComparison.OrdinalIgnoreCase);
    }
}
