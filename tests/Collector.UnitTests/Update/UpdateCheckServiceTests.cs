using System.Diagnostics;
using System.Text;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Storage.Repositories;
using MentorRecorder.Collector.Update;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The poll-driven update check: what <c>GetStatus</c> reads, when a request is actually sent, and
/// what survives a restart. A real settings repository over a throwaway database and a clock the
/// test moves, so nothing here waits on wall time and nothing reaches a network.
/// </summary>
public sealed class UpdateCheckServiceTests : IDisposable
{
    private const string Local = "1.0.0";
    private const string Published = "2.0.0";

    private static readonly DateTimeOffset T0 = new(2026, 9, 17, 8, 0, 0, TimeSpan.Zero);

    private readonly TestDatabase _database = new();
    private readonly TestClock _clock;
    private readonly SettingsRepository _settings;

    public UpdateCheckServiceTests()
    {
        _clock = _database.Clock;
        _clock.UtcNow = T0;
        _settings = new SettingsRepository(_database.Database, _clock);
    }

    public void Dispose() => _database.Dispose();

    private UpdateCheckService Service(
        Transport transport, string local = Local, Func<TimeSpan>? jitter = null, Func<string, string?>? environment = null) =>
        new(
            _settings,
            new UpdateCheckClient(transport.Send, TimeSpan.FromSeconds(5), environment ?? (_ => null)),
            local,
            _clock,
            jitter ?? (() => TimeSpan.Zero));

    /// <summary>Waits for the background check <see cref="UpdateCheckService.Observe"/> scheduled, if any.</summary>
    private static async Task SettleAsync(UpdateCheckService service)
    {
        if (service.Pending is { } pending)
        {
            await pending.WaitAsync(TimeSpan.FromSeconds(10)).ConfigureAwait(false);
        }
    }

    /// <summary>Observes, waits for the check that may have scheduled, and returns the state it left.</summary>
    private static async Task<UpdateCheckSnapshot> ObserveAndSettleAsync(UpdateCheckService service)
    {
        service.Observe();
        await SettleAsync(service);
        return service.Snapshot();
    }

    // ------------------------------------------------------------------------- scheduling

    [Fact]
    public async Task TheFirstObserveSchedulesOneCheckAndStampsIt()
    {
        var gate = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var transport = new Transport { Gate = gate };
        var service = Service(transport);

        var observed = service.Observe();
        gate.SetResult();
        await SettleAsync(service);
        var settled = service.Snapshot();

        Assert.True(observed.Enabled);
        Assert.Equal(UpdateCheckClient.ReleaseUrl, observed.ReleaseUrl);
        Assert.Equal(UpdateCheckClient.GitHubReleaseUrl(Published), settled.ReleaseUrl);
        Assert.Equal(1, transport.Calls);
        Assert.Equal(T0, settled.LastCheckedAtUtc);
        Assert.Equal(Published, settled.LatestVersion);
        Assert.Equal("OK", settled.LastOutcome);
        Assert.True(settled.UpdateAvailable);
    }

    [Fact]
    public async Task ASecondObserveInsideTheWindowSendsNothing()
    {
        var transport = new Transport();
        var service = Service(transport);

        await ObserveAndSettleAsync(service);
        _clock.UtcNow = T0.AddHours(23).AddMinutes(59);
        await ObserveAndSettleAsync(service);

        Assert.Equal(1, transport.Calls);
        Assert.Equal(T0, service.Snapshot().LastCheckedAtUtc);
    }

    [Fact]
    public async Task ADayLaterOneMoreCheckIsSent()
    {
        var transport = new Transport();
        var service = Service(transport);

        await ObserveAndSettleAsync(service);
        _clock.UtcNow = T0 + UpdateCheckService.CheckInterval;
        await ObserveAndSettleAsync(service);

        Assert.Equal(2, transport.Calls);
        Assert.Equal(T0 + UpdateCheckService.CheckInterval, service.Snapshot().LastCheckedAtUtc);
    }

    /// <summary>A crash loop must not become a request per restart: inside the grace the persisted stamp stands.</summary>
    [Fact]
    public async Task ARestartInsideTheGraceSendsNothing()
    {
        var transport = new Transport();
        var first = Service(transport);
        await ObserveAndSettleAsync(first);

        _clock.UtcNow = T0.AddMinutes(30);
        var restarted = Service(transport);
        var snapshot = restarted.Observe();
        await SettleAsync(restarted);

        Assert.Equal(1, transport.Calls);
        Assert.Equal(T0, snapshot.LastCheckedAtUtc);
        Assert.Equal(Published, snapshot.LatestVersion);
        Assert.Equal("OK", snapshot.LastOutcome);
    }

    /// <summary>A user who restarts the software expects it to look: once per process start, past the grace.</summary>
    [Fact]
    public async Task ARestartPastTheGraceChecksOnceAndThenWaitsForTheDay()
    {
        var transport = new Transport();
        var first = Service(transport);
        await ObserveAndSettleAsync(first);

        _clock.UtcNow = T0.AddHours(2);
        var restarted = Service(transport);
        await ObserveAndSettleAsync(restarted);
        Assert.Equal(2, transport.Calls);
        Assert.Equal(T0.AddHours(2), restarted.Snapshot().LastCheckedAtUtc);

        // The same process, hours later: the startup check was the one for today.
        _clock.UtcNow = T0.AddHours(10);
        await ObserveAndSettleAsync(restarted);
        Assert.Equal(2, transport.Calls);
    }

    // ------------------------------------------------------------------------- 立即检查

    [Fact]
    public async Task AManualCheckSendsWhateverIsDueAndReportsChecked()
    {
        var transport = new Transport();
        var service = Service(transport);
        await ObserveAndSettleAsync(service);
        _clock.UtcNow = T0.AddMinutes(5);

        var outcome = await service.CheckNowIfAllowedAsync();

        Assert.Equal(UpdateCheckRequestOutcome.Checked, outcome);
        Assert.Equal(2, transport.Calls);
        Assert.Equal(T0.AddMinutes(5), service.Snapshot().LastCheckedAtUtc);
    }

    [Fact]
    public async Task AManualCheckWithTheSettingOffSendsNothingAndSaysDisabled()
    {
        var transport = new Transport();
        var service = Service(transport);
        service.ApplySetting(false);

        Assert.Equal(UpdateCheckRequestOutcome.Disabled, await service.CheckNowIfAllowedAsync());
        Assert.Equal(0, transport.Calls);
    }

    [Fact]
    public async Task AManualCheckUnderTheKillSwitchSendsNothingAndSaysBlocked()
    {
        var transport = new Transport();
        var service = Service(transport, environment: name => name == UpdateCheckClient.DisableVariable ? "1" : null);

        Assert.Equal(UpdateCheckRequestOutcome.Blocked, await service.CheckNowIfAllowedAsync());
        Assert.Equal(0, transport.Calls);
    }

    [Fact]
    public async Task AManualCheckWhileOneIsInFlightWaitsForItInsteadOfSendingTwice()
    {
        var gate = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var transport = new Transport { Gate = gate };
        var service = Service(transport);
        service.Observe();
        await transport.Invoked.WaitAsync(TimeSpan.FromSeconds(10));

        var manual = service.CheckNowIfAllowedAsync();
        Assert.False(manual.IsCompleted);
        gate.SetResult();

        Assert.Equal(UpdateCheckRequestOutcome.Checked, await manual.WaitAsync(TimeSpan.FromSeconds(10)));
        Assert.Equal(1, transport.Calls);
        Assert.Equal(Published, service.Snapshot().LatestVersion);
    }

    [Fact]
    public async Task AManualCheckWhileAnotherManualOneIsInFlightWaitsForThatOne()
    {
        var gate = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var transport = new Transport { Gate = gate };
        var service = Service(transport);

        // Nothing scheduled this one: the first 立即检查 claimed it itself. While claiming the check
        // and publishing the task to wait on were two steps, a claim could be taken with Pending
        // still holding the previous check - null here, the first of this process - and the second
        // call then reported 已检查 without waiting for anything, leaving its caller to read the
        // state from before the check (2026-09-21 full audit, finding 22).
        var first = service.CheckNowIfAllowedAsync();
        await transport.Invoked.WaitAsync(TimeSpan.FromSeconds(10));
        Assert.NotNull(service.Pending);

        var second = service.CheckNowIfAllowedAsync();
        Assert.False(second.IsCompleted);
        gate.SetResult();

        Assert.Equal(UpdateCheckRequestOutcome.Checked, await second.WaitAsync(TimeSpan.FromSeconds(10)));
        Assert.Equal(Published, service.Snapshot().LatestVersion);
        Assert.Equal(UpdateCheckRequestOutcome.Checked, await first.WaitAsync(TimeSpan.FromSeconds(10)));
        Assert.Equal(1, transport.Calls);
    }

    [Fact]
    public async Task DisposeWaitsForTheScheduledCheckAndClaimsNothingAfterwards()
    {
        var gate = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var transport = new Transport { Gate = gate };
        var service = Service(transport);

        // A scheduled check is parked inside the transport when the host stops.
        service.Observe();
        await transport.Invoked.WaitAsync(TimeSpan.FromSeconds(10));
        var pending = service.Pending;
        Assert.NotNull(pending);
        Assert.False(pending.IsCompleted);

        // Dispose reads the check in flight under the same lock that published it, cancels it,
        // and returns only once it has run to its end - nothing of it may still be running when
        // the host goes on to close the settings store.
        service.Dispose();
        Assert.True(pending.IsCompleted);

        // Nothing is claimed after that, however the request arrives.
        Assert.Equal(UpdateCheckRequestOutcome.Blocked, await service.CheckNowIfAllowedAsync());
        service.Observe();
        Assert.Same(pending, service.Pending);
        Assert.Equal(1, transport.Calls);
        gate.TrySetResult();
    }

    [Fact]
    public async Task AClockMovedBackIsDue()
    {
        var transport = new Transport();
        var service = Service(transport);
        await ObserveAndSettleAsync(service);

        // A stamp in the future can only be a clock that was wrong or has been moved back;
        // waiting a further day for it to come round would leave the check dead until then.
        _clock.UtcNow = T0.AddHours(-3);
        await ObserveAndSettleAsync(service);

        Assert.Equal(2, transport.Calls);
        Assert.Equal(T0.AddHours(-3), service.Snapshot().LastCheckedAtUtc);
    }

    [Fact]
    public async Task TheJitterPushesTheNextCheckPastTheInterval()
    {
        var transport = new Transport();
        var service = Service(transport, jitter: () => TimeSpan.FromHours(1));
        await ObserveAndSettleAsync(service);

        _clock.UtcNow = T0.AddHours(24).AddMinutes(30);
        await ObserveAndSettleAsync(service);
        Assert.Equal(1, transport.Calls);

        _clock.UtcNow = T0.AddHours(25).AddMinutes(30);
        await ObserveAndSettleAsync(service);
        Assert.Equal(2, transport.Calls);
    }

    [Fact]
    public void TheJitterIsBoundedWhateverItIsGiven()
    {
        var transport = new Transport();

        Assert.Equal(TimeSpan.Zero, Service(transport, jitter: () => TimeSpan.FromHours(-5)).Jitter);
        Assert.Equal(TimeSpan.FromMinutes(30), Service(transport, jitter: () => TimeSpan.FromMinutes(30)).Jitter);
        Assert.Equal(TimeSpan.FromHours(2), UpdateCheckService.MaxJitter);
        Assert.Equal(TimeSpan.FromHours(24), UpdateCheckService.CheckInterval);

        foreach (var jitter in new[]
                 {
                     Service(transport, jitter: () => TimeSpan.FromHours(9)).Jitter,
                     Service(transport, jitter: () => TimeSpan.MaxValue).Jitter,
                     new UpdateCheckService(
                         _settings,
                         new UpdateCheckClient(transport.Send, TimeSpan.FromSeconds(5), _ => null),
                         Local,
                         _clock).Jitter,
                 })
        {
            Assert.InRange(jitter, TimeSpan.Zero, UpdateCheckService.MaxJitter);
            Assert.NotEqual(UpdateCheckService.MaxJitter, jitter);
        }
    }

    [Fact]
    public async Task OnlyOneCheckIsEverInFlight()
    {
        var gate = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var transport = new Transport { Gate = gate };
        var service = Service(transport);

        service.Observe();
        await transport.Invoked.WaitAsync(TimeSpan.FromSeconds(10));
        service.Observe();
        service.Observe();
        gate.SetResult();
        await SettleAsync(service);

        Assert.Equal(1, transport.Calls);
    }

    [Fact]
    public async Task ObserveAnswersFromTheCacheWhileACheckIsStillRunning()
    {
        var gate = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var transport = new Transport { Gate = gate };
        var service = Service(transport);

        var stopwatch = Stopwatch.StartNew();
        var pending = service.Observe();
        var second = service.Observe();
        stopwatch.Stop();

        Assert.True(stopwatch.Elapsed < TimeSpan.FromSeconds(2), "Observe 不得等待正在进行的检查。");
        Assert.Null(pending.LastCheckedAtUtc);
        Assert.Null(second.LatestVersion);

        gate.SetResult();
        await SettleAsync(service);
        Assert.Equal(Published, service.Snapshot().LatestVersion);
    }

    // ---------------------------------------------------------------------------- failure

    [Fact]
    public async Task AFailedCheckStillStampsTheTimeAndKeepsThePreviousVersion()
    {
        var transport = new Transport();
        var service = Service(transport);
        await ObserveAndSettleAsync(service);

        transport.Status = 500;
        _clock.UtcNow = T0.AddHours(25);
        var snapshot = await ObserveAndSettleAsync(service);

        Assert.Equal(3, transport.Calls);
        Assert.Equal(T0.AddHours(25), snapshot.LastCheckedAtUtc);
        Assert.Equal("HTTP_STATUS", snapshot.LastOutcome);
        Assert.Equal(Published, snapshot.LatestVersion);
        Assert.True(snapshot.UpdateAvailable);
    }

    [Fact]
    public async Task AnUncomparableVersionCannotReplaceThePreviousOffer()
    {
        var transport = new Transport();
        using var service = Service(transport);
        await ObserveAndSettleAsync(service);

        transport.Version = "1000000.0.0";
        _clock.UtcNow = T0.AddHours(25);
        var snapshot = await ObserveAndSettleAsync(service);

        Assert.Equal("MALFORMED", snapshot.LastOutcome);
        Assert.Equal(Published, snapshot.LatestVersion);
        Assert.True(snapshot.UpdateAvailable);
        Assert.Equal("\"" + Published + "\"", _settings.GetSetting(UpdateCheckService.LatestVersionSetting));
    }

    [Fact]
    public async Task APrivateRepositoryIsRecordedQuietly()
    {
        var transport = new Transport { Status = 404 };
        var service = Service(transport);

        var snapshot = await ObserveAndSettleAsync(service);

        Assert.Equal("NOT_FOUND", snapshot.LastOutcome);
        Assert.Null(snapshot.LatestVersion);
        Assert.False(snapshot.UpdateAvailable);
        Assert.Equal(T0, snapshot.LastCheckedAtUtc);
    }

    // ---------------------------------------------------------------------------- the switch

    [Fact]
    public async Task TheSettingOffSendsNothingAndReportsDisabled()
    {
        var transport = new Transport();
        var service = Service(transport);

        service.ApplySetting(false);
        var snapshot = service.Observe();
        await SettleAsync(service);

        Assert.False(snapshot.Enabled);
        Assert.Equal(0, transport.Calls);
        Assert.Null(snapshot.LastCheckedAtUtc);
        Assert.False(service.Diagnostics().Enabled);
    }

    [Fact]
    public async Task TheSettingBackOnResumesChecking()
    {
        var transport = new Transport();
        var service = Service(transport);
        service.ApplySetting(false);
        service.Observe();

        service.ApplySetting(true);
        await ObserveAndSettleAsync(service);

        Assert.Equal(1, transport.Calls);
    }

    [Fact]
    public void TheStoredSettingIsReadAtStartupAndDefaultsToOn()
    {
        var transport = new Transport();
        Assert.True(Service(transport).Snapshot().Enabled);

        _settings.SetSetting(UpdateCheckService.EnabledSetting, "false");
        Assert.False(Service(transport).Snapshot().Enabled);

        _settings.SetSetting(UpdateCheckService.EnabledSetting, "true");
        Assert.True(Service(transport).Snapshot().Enabled);
    }

    /// <summary>
    /// docs/privacy-boundary.md §8.4: with the setting off the banner goes away (audit 2026-10-03, OE-5). The
    /// version an earlier check found is still known; it is only no longer offered as an update - after a
    /// restart with the setting stored off too - and is offered again once the setting is back on.
    /// </summary>
    [Fact]
    public async Task WithTheSettingOffNoUpdateIsReportedAvailable()
    {
        var transport = new Transport();
        var service = Service(transport);
        await ObserveAndSettleAsync(service);
        Assert.True(service.Snapshot().UpdateAvailable);

        service.ApplySetting(false);

        var off = service.Snapshot();
        Assert.False(off.Enabled);
        Assert.False(off.UpdateAvailable);
        Assert.Equal(Published, off.LatestVersion);

        _settings.SetSetting(UpdateCheckService.EnabledSetting, "false");
        Assert.False(Service(transport).Snapshot().UpdateAvailable);

        service.ApplySetting(true);
        Assert.True(service.Snapshot().UpdateAvailable);
    }

    [Fact]
    public async Task TheKillSwitchOverridesTheSetting()
    {
        var transport = new Transport();
        var service = Service(transport, environment: name =>
            name == UpdateCheckClient.DisableVariable ? "1" : null);

        var snapshot = service.Observe();
        await SettleAsync(service);
        var settled = service.Snapshot();

        Assert.Equal(0, transport.Calls);
        Assert.True(snapshot.Enabled);
        Assert.Equal("DISABLED", settled.LastOutcome);
        Assert.Equal(T0, settled.LastCheckedAtUtc);
        Assert.True(service.Diagnostics().KillSwitch);
    }

    // --------------------------------------------------------------------------- comparison

    [Theory]
    [InlineData("2.0.0", true)]
    [InlineData("1.0.1", true)]
    [InlineData("1.0.0", false)]
    [InlineData("0.9.9", false)]
    public async Task OnlyAStrictlyNewerVersionIsAnUpdate(string published, bool available)
    {
        var transport = new Transport { Version = published };
        var service = Service(transport);

        var snapshot = await ObserveAndSettleAsync(service);

        Assert.Equal(published, snapshot.LatestVersion);
        Assert.Equal(available, snapshot.UpdateAvailable);
    }

    [Fact]
    public async Task ARunningPrereleaseIsOlderThanTheReleaseItWasCutFrom()
    {
        var transport = new Transport { Version = "1.0.0" };
        var service = Service(transport, local: "1.0.0-rc.1");

        await ObserveAndSettleAsync(service);

        Assert.True(service.Snapshot().UpdateAvailable);
    }

    [Fact]
    public async Task AVersionThatDoesNotParseIsNeverAnUpdate()
    {
        var transport = new Transport { Version = "1.0.1" };
        var service = Service(transport, local: "not-a-version");

        await ObserveAndSettleAsync(service);

        Assert.False(service.Snapshot().UpdateAvailable);
    }

    // ------------------------------------------------------------------------- persistence

    [Fact]
    public async Task EveryStoredKeyIsNamespacedUnderUpdate()
    {
        Assert.Equal("update.check_enabled", UpdateCheckService.EnabledSetting);
        Assert.Equal("update.last_checked_at_utc", UpdateCheckService.LastCheckedSetting);
        Assert.Equal("update.latest_version", UpdateCheckService.LatestVersionSetting);
        Assert.Equal("update.last_outcome", UpdateCheckService.LastOutcomeSetting);
        Assert.Equal("update.latest_source", UpdateCheckService.LatestSourceSetting);

        var transport = new Transport();
        var service = Service(transport);
        await ObserveAndSettleAsync(service);

        Assert.Equal("\"" + Published + "\"", _settings.GetSetting(UpdateCheckService.LatestVersionSetting));
        Assert.Equal("\"OK\"", _settings.GetSetting(UpdateCheckService.LastOutcomeSetting));
        Assert.NotNull(_settings.GetSetting(UpdateCheckService.LastCheckedSetting));
        Assert.Equal("\"GIT_HUB\"", _settings.GetSetting(UpdateCheckService.LatestSourceSetting));
    }

    [Fact]
    public async Task AnUnreadableStoredStateIsTreatedAsNoStateAtAll()
    {
        _settings.SetSetting(UpdateCheckService.LastCheckedSetting, "\"not a timestamp\"");
        _settings.SetSetting(UpdateCheckService.LatestVersionSetting, "17");
        _settings.SetSetting(UpdateCheckService.LastOutcomeSetting, "[]");

        var transport = new Transport();
        var service = Service(transport);
        var snapshot = service.Observe();

        Assert.Null(snapshot.LastCheckedAtUtc);
        Assert.Null(snapshot.LatestVersion);
        Assert.Null(snapshot.LastOutcome);
        await SettleAsync(service);
        Assert.Equal(1, transport.Calls);
    }

    // ------------------------------------------------------------------- installer address

    /// <summary>
    /// The installer address goes with the version learned: none before a check has read one, a failed check
    /// does not invent one, and a successful check names that version's installer.
    /// </summary>
    [Fact]
    public async Task TheInstallerAddressAppearsWithTheFirstVersionRead()
    {
        var transport = new Transport { Status = 404 };
        var service = Service(transport);
        Assert.Null(service.Snapshot().InstallerUrl);

        await service.CheckNowAsync();
        Assert.Null(service.Snapshot().LatestVersion);
        Assert.Null(service.Snapshot().InstallerUrl);

        transport.Status = 200;
        await service.CheckNowAsync();

        var snapshot = service.Snapshot();
        Assert.Equal(Published, snapshot.LatestVersion);
        Assert.Equal(UpdateCheckClient.InstallerUrl(Published), snapshot.InstallerUrl);
        Assert.EndsWith("/v" + Published + "/MentorRecorder-" + Published + "-setup.exe", snapshot.InstallerUrl);
    }

    /// <summary>
    /// Reported whenever the version is, whatever the switch and the comparison say: the address follows the
    /// version, not the banner.
    /// </summary>
    [Theory]
    [InlineData("2.0.0", true)]
    [InlineData("2.0.0", false)]
    [InlineData("1.0.0", true)]
    [InlineData("0.9.0", true)]
    public async Task TheInstallerAddressIsReportedWheneverTheVersionIs(string published, bool enabled)
    {
        var service = Service(new Transport { Version = published });
        await service.CheckNowAsync();
        service.ApplySetting(enabled);

        var snapshot = service.Snapshot();

        Assert.Equal(published, snapshot.LatestVersion);
        Assert.NotNull(snapshot.InstallerUrl);
        Assert.Equal(UpdateCheckClient.InstallerUrl(published), snapshot.InstallerUrl);
    }

    [Fact]
    public async Task TheInstallerAddressSurvivesARestartWithTheVersion()
    {
        var first = Service(new Transport());
        await first.CheckNowAsync();

        _clock.UtcNow = T0.AddMinutes(30);
        var restarted = Service(new Transport { Status = 500 });
        var snapshot = restarted.Snapshot();

        Assert.Equal(Published, snapshot.LatestVersion);
        Assert.NotNull(snapshot.InstallerUrl);
        Assert.Equal(UpdateCheckClient.InstallerUrl(Published), snapshot.InstallerUrl);
    }

    /// <summary>
    /// A stored version is read back only in the shape a check stores: three plain numbers. Anything else - a hand
    /// edit, a damaged row - is no version at all, so neither it nor an address built from it is reported.
    /// </summary>
    [Theory]
    [InlineData("\"2.0.0/../../evil\"")]
    [InlineData("\"2.0.0?x=1\"")]
    [InlineData("\"2.0.0-beta.1\"")]
    [InlineData("\"2.0.0\\n\"")]
    [InlineData("\"\\u0662.0.0\"")]
    [InlineData("\"latest\"")]
    public void AStoredVersionOfAnyOtherShapeIsNoVersion(string storedJson)
    {
        _settings.SetSetting(UpdateCheckService.LatestVersionSetting, storedJson);

        var snapshot = Service(new Transport()).Snapshot();

        Assert.Null(snapshot.LatestVersion);
        Assert.Null(snapshot.InstallerUrl);
        Assert.False(snapshot.UpdateAvailable);
    }

    [Fact]
    public async Task TheTestSeamRunsOneCheckAndReturnsItsOutcome()
    {
        var transport = new Transport();
        var service = Service(transport);

        var result = await service.CheckNowAsync();

        Assert.Equal(UpdateCheckOutcome.Ok, result.Outcome);
        Assert.Equal(Published, result.LatestVersion);
        Assert.Equal(1, transport.Calls);
        Assert.Equal(T0, service.Snapshot().LastCheckedAtUtc);
    }

    private const string Targeted = """
        {"version":"2.0.4","update_policy":{"all":"2.0.2","TC":"2.0.3","CN":"2.0.4","GLOBAL":"2.0.2","security":"2.0.1"}}
        """;

    [Fact]
    public async Task ProfilesSelectTheHighestEligibleReleaseAcrossRestarts()
    {
        _settings.EnsureDefaults();
        var transport = new Transport { Metadata = Targeted };
        using var service = Service(transport);
        var empty = await ObserveAndSettleAsync(service);
        Assert.Equal("2.0.2", empty.LatestVersion);
        Assert.Equal("2.0.1", empty.SecurityVersion);
        var tc = _database.CurrentProfile(Region.Tc);
        _database.Database.RunInTransaction(tx => _settings.Profiles.Rename(tc, "角色", tx));
        Assert.Equal("2.0.3", service.Snapshot().LatestVersion);
        Assert.Equal(UpdateCheckClient.GitHubReleaseUrl("2.0.3"), service.Snapshot().ReleaseUrl);
        var cn = _database.Database.RunInTransaction(tx => _settings.Profiles.Insert(Region.Cn, "国服角色", 2000, 0, false, tx));
        Assert.Equal("2.0.4", service.Snapshot().LatestVersion);
        _database.Database.RunInTransaction(tx => _settings.Profiles.Delete(cn.ProfileId, tx));
        Assert.Equal("2.0.3", service.Snapshot().LatestVersion);
        Assert.Equal(1, transport.Calls);

        using var restarted = Service(transport, "2.0.1");
        Assert.Equal("2.0.3", restarted.Snapshot().LatestVersion);
        Assert.Null(restarted.Snapshot().SecurityVersion);
        restarted.ApplySetting(false);
        Assert.False(restarted.Snapshot().UpdateAvailable);
        Assert.Null(restarted.Snapshot().SecurityVersion);
    }

    [Fact]
    public async Task APreviousClientSeesOnlyTheUniversalTargetInItsCache()
    {
        _settings.EnsureDefaults();
        var transport = new Transport { Metadata = Targeted };
        using (var service = Service(transport))
            await service.CheckNowAsync();
        Assert.Equal("\"2.0.2\"", _settings.GetSetting(UpdateCheckService.LatestVersionSetting));
        // An older client used an earlier mirror; its write must not roll back the policy.
        _settings.SetSetting(UpdateCheckService.LatestVersionSetting, "\"2.0.1\"");
        _settings.SetSetting(UpdateCheckService.LatestSourceSetting, "\"GIT_CODE\"");
        var tc = _database.CurrentProfile(Region.Tc);
        _database.Database.RunInTransaction(tx => _settings.Profiles.Rename(tc, "角色", tx));
        using var restarted = Service(transport);
        Assert.Equal("2.0.3", restarted.Snapshot().LatestVersion);
        Assert.Equal(UpdateCheckClient.InstallerUrl("2.0.3"), restarted.Snapshot().InstallerUrl);
        Assert.Equal("2.0.1", restarted.Snapshot().SecurityVersion);
    }

    [Fact]
    public async Task NewerUniversalCacheKeepsTheKnownSecurityFloorAndItsOwnOrigin()
    {
        var transport = new Transport { Metadata = Targeted };
        using (var service = Service(transport))
            await service.CheckNowAsync();
        _settings.SetSetting(UpdateCheckService.LatestVersionSetting, "\"2.0.5\"");
        _settings.SetSetting(UpdateCheckService.LatestSourceSetting, "\"GIT_CODE\"");
        using var restarted = Service(transport);
        Assert.Equal("2.0.5", restarted.Snapshot().LatestVersion);
        Assert.Equal(UpdateCheckClient.GitCodeInstallerUrl("2.0.5"), restarted.Snapshot().InstallerUrl);
        Assert.Equal("2.0.1", restarted.Snapshot().SecurityVersion);

        // Learned from the mirror, so GitHub's answer replaces it even though it is older (review 2026-12-16 M1); the
        // security floor stays, now as GitHub states it.
        await restarted.CheckNowAsync();
        Assert.Equal("2.0.2", restarted.Snapshot().LatestVersion);
        Assert.Equal(UpdateCheckClient.InstallerUrl("2.0.2"), restarted.Snapshot().InstallerUrl);
        Assert.Equal("2.0.1", restarted.Snapshot().SecurityVersion);
    }

    [Fact]
    public void UpgradingAPreviousPolicyRepairsTheCompatibilityKey()
    {
        _settings.SetSetting(UpdateCheckService.LatestVersionSetting, "\"2.0.4\"");
        _settings.SetSetting(UpdateCheckService.PolicySetting, Targeted);
        using var service = Service(new Transport());
        Assert.Equal("2.0.2", service.Snapshot().LatestVersion);
        Assert.Equal("\"2.0.2\"", _settings.GetSetting(UpdateCheckService.LatestVersionSetting));
    }

    [Fact]
    public void UnnamedProfilesCountOnlyWithActivity()
    {
        _settings.EnsureDefaults();
        var cn = _database.CurrentProfile(Region.Cn);
        var tc = _database.CurrentProfile(Region.Tc);
        Assert.Empty(_settings.Profiles.RegionsWithCharacters());
        _database.Database.RunInTransaction(tx =>
        {
            _settings.Identities.Insert(Region.Cn, "test", new string('a', 32), cn, tx);
            _settings.Profiles.Insert(Region.Global, "", 2000, 1, true, tx);
        });
        _database.InsertRuns(TestDatabase.Run() with { Region = Region.Tc, ProfileId = tc });
        Assert.True(_settings.Profiles.RegionsWithCharacters().SetEquals([Region.Cn, Region.Global, Region.Tc]));
    }

    [Theory]
    [InlineData("2.0.2", "2.0.2", "2.0.1")]
    [InlineData("2.0.1", "2.0.3", "2.0.1")]
    [InlineData("2.0.2", "2.0.3", "2.0.0")]
    public async Task ANewerPublicationCannotRollBackIndividualTargets(string all, string tc, string security)
    {
        var transport = new Transport { Metadata = Targeted };
        using var service = Service(transport);
        await service.CheckNowAsync();
        transport.Metadata = System.Text.Json.JsonSerializer.Serialize(new
        {
            version = "2.0.5", update_policy = new { all, TC = tc, CN = "2.0.5", GLOBAL = "2.0.2", security }
        });
        await service.CheckNowAsync();
        Assert.Equal("MALFORMED", service.Snapshot().LastOutcome);
        using var restarted = Service(transport);
        Assert.Equal("MALFORMED", restarted.Snapshot().LastOutcome);
        Assert.Equal("2.0.2", restarted.Snapshot().LatestVersion);
        Assert.Equal("2.0.1", restarted.Snapshot().SecurityVersion);
    }

    [Fact]
    public async Task APolicyCannotDisappearOnAnotherReadingOrRestart()
    {
        var transport = new Transport { Metadata = Targeted };
        using var service = Service(transport);
        await service.CheckNowAsync();
        transport.Metadata = """{"version":"2.0.4"}""";
        await service.CheckNowAsync();
        Assert.Equal("2.0.2", service.Snapshot().LatestVersion);
        Assert.Equal("2.0.1", service.Snapshot().SecurityVersion);
        _settings.SetSetting(UpdateCheckService.PolicySetting, "{}");
        using var damaged = Service(transport);
        Assert.Null(damaged.Snapshot().InstallerUrl);
    }

    /// <summary>
    /// Review 2026-12-14 item 13. The status poll reads which regions have a character; when that read fails, the
    /// poll keeps the regions it read last - or, having read none, offers the universal release - instead of failing.
    /// </summary>
    [Theory]
    [InlineData(true, "2.0.3")]
    [InlineData(false, "2.0.2")]
    public async Task AFailedRegionReadKeepsTheLastRegionsOrOffersTheUniversalRelease(bool readBefore, string expected)
    {
        _settings.EnsureDefaults();
        var tc = _database.CurrentProfile(Region.Tc);
        _database.Database.RunInTransaction(tx => _settings.Profiles.Rename(tc, "角色", tx));
        using var service = Service(new Transport { Metadata = Targeted });
        await service.CheckNowAsync();
        if (readBefore)
        {
            Assert.Equal("2.0.3", service.Snapshot().LatestVersion);
        }

        using (var command = _database.Database.CreateCommand())
        {
            // A read that fails the way a damaged or locked database does; the write moves the change counter on,
            // so no cached answer stands in for the read.
            command.CommandText = "ALTER TABLE character_profiles RENAME TO unreadable_profiles;";
            command.ExecuteNonQuery();
        }

        _settings.SetSetting(UpdateCheckService.EnabledSetting, "true");
        var snapshot = service.Snapshot();
        Assert.Equal(expected, snapshot.LatestVersion);
        Assert.True(snapshot.UpdateAvailable);
    }

    private static string TargetedWith(string tc, string? security, string version = "2.0.4") =>
        System.Text.Json.JsonSerializer.Serialize(new
        {
            version, update_policy = new { all = "2.0.2", TC = tc, CN = version, GLOBAL = "2.0.2", security },
        });

    /// <summary>
    /// Honor historical corrections that raised a target, but never lower one already accepted.
    /// New security corrections are published as separate universal releases.
    /// </summary>
    [Fact]
    public async Task ThePolicyOfTheSameVersionMayBeRaisedButNotLowered()
    {
        var transport = new Transport { Metadata = TargetedWith("2.0.3", security: null) };
        using var service = Service(transport);
        await service.CheckNowAsync();
        Assert.Null(service.Snapshot().SecurityVersion);

        transport.Metadata = Targeted;
        await service.CheckNowAsync();
        Assert.Equal("OK", service.Snapshot().LastOutcome);
        Assert.Equal("2.0.1", service.Snapshot().SecurityVersion);

        transport.Metadata = TargetedWith("2.0.2", security: "2.0.1");
        await service.CheckNowAsync();
        Assert.Equal("MALFORMED", service.Snapshot().LastOutcome);
        transport.Metadata = TargetedWith("2.0.3", security: null);
        await service.CheckNowAsync();
        Assert.Equal("MALFORMED", service.Snapshot().LastOutcome);
        Assert.Contains("\"TC\":\"2.0.3\"", _settings.GetSetting(UpdateCheckService.PolicySetting), StringComparison.Ordinal);
        Assert.Equal("2.0.1", service.Snapshot().SecurityVersion);
    }

    /// <summary>
    /// Review 2026-12-14 item 15. An answer older than the version already learned - a mirror that has not caught up -
    /// changes nothing, and the check that got it still succeeded: it is not reported as malformed metadata.
    /// </summary>
    [Fact]
    public async Task AnAnswerBehindTheAcceptedPolicyKeepsItAndIsNoMalformedCheck()
    {
        var transport = new Transport { Metadata = Targeted };
        using var service = Service(transport);
        await service.CheckNowAsync();

        transport.Metadata = TargetedWith("2.0.3", security: "2.0.1", version: "2.0.3");
        await service.CheckNowAsync();

        Assert.Equal("OK", service.Snapshot().LastOutcome);
        Assert.Equal("\"2.0.2\"", _settings.GetSetting(UpdateCheckService.LatestVersionSetting));
        Assert.Equal("2.0.2", service.Snapshot().LatestVersion);
        Assert.Equal("2.0.1", service.Snapshot().SecurityVersion);
    }

    /// <summary>
    /// Review 2026-12-16 (low): the daily background check whose result the database refuses to store is logged instead
    /// of swallowed, and the service reports only what a restart reads back - neither the version it learned nor the
    /// time of the attempt lives in memory alone. The attempt still counts: it is not repeated on every status poll.
    /// </summary>
    [Fact]
    public async Task ACheckWhoseResultCannotBeStoredIsLoggedAndReportsOnlyWhatIsStored()
    {
        using var logs = new TempDirectory("UpdateCheckLog");
        using var logger = new RotatingFileLogger(logs.Path, _clock);
        var transport = new Transport();
        using var service = new UpdateCheckService(
            _settings, new UpdateCheckClient(transport.Send, TimeSpan.FromSeconds(5), _ => null), Local, _clock,
            () => TimeSpan.Zero, () => logger);
        using (var command = _database.Database.CreateCommand())
        {
            // Every write of the check's keys is refused, the way a damaged or full database refuses it.
            command.CommandText =
                "CREATE TRIGGER refuse_update_state_insert BEFORE INSERT ON application_settings WHEN NEW.key LIKE 'update.%' " +
                "BEGIN SELECT RAISE(ABORT, 'synthetic write failure'); END;";
            command.ExecuteNonQuery();
        }

        var snapshot = await ObserveAndSettleAsync(service);

        Assert.Equal(1, transport.Calls);
        Assert.Null(snapshot.LatestVersion);
        Assert.Null(snapshot.LastCheckedAtUtc);
        Assert.Null(snapshot.LastOutcome);
        Assert.Contains(File.ReadAllLines(logger.CurrentPath),
            line => line.Contains("\"event\":\"update_state_write_failed\"", StringComparison.Ordinal));

        await ObserveAndSettleAsync(service);
        Assert.Equal(1, transport.Calls);

        using var restarted = Service(new Transport());
        Assert.Equal(snapshot.LatestVersion, restarted.Snapshot().LatestVersion);
        Assert.Equal(snapshot.LastCheckedAtUtc, restarted.Snapshot().LastCheckedAtUtc);
    }

    // ------------------------------------------------------------------------ test doubles

    /// <summary>Answers the one address with a metadata document, counting and optionally holding calls.</summary>
    private sealed class Transport
    {
        private readonly TaskCompletionSource _invoked = new(TaskCreationOptions.RunContinuationsAsynchronously);
        private int _calls;

        public string? Metadata { get; set; }

        public string? Version { get; set; } = Published;

        public int Status { get; set; } = 200;

        /// <summary>Held until completed, so a check can be observed while it is still running.</summary>
        public TaskCompletionSource? Gate { get; init; }

        public int Calls => Volatile.Read(ref _calls);

        /// <summary>Completes on the first call.</summary>
        public Task Invoked => _invoked.Task;

        public async Task<UpdateTransportResponse> Send(Uri uri, CancellationToken cancellationToken)
        {
            Interlocked.Increment(ref _calls);
            _invoked.TrySetResult();
            if (Gate is { } gate)
            {
                await gate.Task.WaitAsync(cancellationToken).ConfigureAwait(false);
            }

            var body = Encoding.UTF8.GetBytes(
                Metadata ?? (Version is null ? "{}" : UpdateMetadataFixture.Universal(Version)));
            return new UpdateTransportResponse(Status, uri, null, body.Length, new MemoryStream(body));
        }
    }
}
