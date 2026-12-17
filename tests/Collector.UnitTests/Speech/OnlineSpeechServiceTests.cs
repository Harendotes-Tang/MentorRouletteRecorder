using System.Security.Cryptography;
using System.Text;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Speech;
using MentorRecorder.Collector.Storage;
using MentorRecorder.Collector.Storage.Repositories;
using Microsoft.Data.Sqlite;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The DPAPI key store and the service in front of the client: settings round trips, key binding, the order of the
/// checks, the one-at-a-time slot and what reaches the log. The audio cache has <see cref="SpeechCacheTests"/>.
/// </summary>
public sealed class OnlineSpeechServiceTests : IDisposable
{
    private const string Text = "副本结算，距离目标还差 11 次";

    private readonly TestDatabase _database = new();
    private readonly string _directory;

    public OnlineSpeechServiceTests()
    {
        _directory = Path.GetDirectoryName(_database.Path)!;
    }

    public void Dispose() => _database.Dispose();

    private SettingsRepository Settings => new(_database.Database, _database.Clock);

    private OnlineSpeechService Service(
        FakeSpeechTransport transport, TimeSpan? timeout = null, string? killSwitch = null, RotatingFileLogger? logger = null) =>
        new(
            Settings,
            new SpeechKeyStore(_directory),
            new SpeechCache(_directory, _database.Clock),
            SpeechFixtures.Client(transport, timeout, killSwitch),
            logger is null ? null : () => logger,
            _database.Clock);

    private static SpeechSettingsUpdate AzureUpdate(string? key = SpeechFixtures.Key) => new()
    {
        Provider = SpeechProvider.Azure,
        AzureRegion = " EastAsia ",
        AzureRegionSpecified = true,
        Voice = "zh-CN-XiaoxiaoNeural",
        VoiceSpecified = true,
        ApiKey = key,
    };

    // ----------------------------------------------------------------------- DPAPI

    [Fact]
    public void DpapiRoundTripsForTheCurrentUserAndRefusesATamperedBlob()
    {
        // No early return off Windows: the test project targets net8.0-windows only, as the Collector does, and a
        // guard that could return would pass with nothing checked (review R4, L-F4).
        var secret = Encoding.UTF8.GetBytes("dpapi-round-trip-" + Guid.NewGuid().ToString("N"));
        var blob = DpapiProtector.Instance.Protect(secret);

        Assert.NotEqual(secret, blob);
        Assert.Equal(-1, blob.AsSpan().IndexOf(secret));
        Assert.Equal(secret, DpapiProtector.Instance.Unprotect(blob));
        Assert.NotEqual(blob, DpapiProtector.Instance.Protect(secret));

        var tampered = blob.ToArray();
        tampered[^1] ^= 0xFF;
        Assert.Throws<CryptographicException>(() => DpapiProtector.Instance.Unprotect(tampered));
        Assert.Throws<CryptographicException>(() => DpapiProtector.Instance.Unprotect(new byte[] { 1, 2, 3 }));
    }

    [Fact]
    public void TheKeyFileHoldsOnlyCiphertextAndReadsBackOnlyForItsBinding()
    {
        var store = new SpeechKeyStore(_directory);
        Assert.Null(store.Read("azure:x"));
        Assert.False(store.Clear());

        store.Write("azure:x", SpeechFixtures.Key);
        Assert.Equal(Path.Combine(_directory, "speech-key.bin"), store.FilePath);
        var raw = File.ReadAllBytes(store.FilePath);
        Assert.DoesNotContain(SpeechFixtures.Key, Encoding.UTF8.GetString(raw), StringComparison.Ordinal);
        Assert.DoesNotContain(SpeechFixtures.Key, Encoding.Unicode.GetString(raw), StringComparison.Ordinal);
        Assert.DoesNotContain("azure:x", Encoding.UTF8.GetString(raw), StringComparison.Ordinal);

        Assert.Equal(SpeechFixtures.Key, store.Read("azure:x"));
        Assert.Null(store.Read("azure:y"));
        Assert.Null(store.Read(null));
        Assert.True(store.Has("azure:x"));
        Assert.DoesNotContain(SpeechFixtures.Key, store.ToString(), StringComparison.Ordinal);
        Assert.Empty(Directory.GetFiles(_directory, "speech-key.bin.*.tmp"));

        store.Write("azure:x", "replacement-key");
        Assert.Equal("replacement-key", store.Read("azure:x"));

        File.WriteAllBytes(store.FilePath, new byte[] { 1, 2, 3, 4 });
        Assert.Null(store.Read("azure:x"));

        Assert.True(store.Clear());
        Assert.False(File.Exists(store.FilePath));
        Assert.Null(store.Read("azure:x"));
    }

    [Fact]
    public void AKeyStoreThatCannotDecryptReportsNoKey()
    {
        var store = new SpeechKeyStore(_directory, new BrokenProtector());
        File.WriteAllBytes(store.FilePath, new byte[] { 9 });
        Assert.Null(store.Read("azure:x"));
    }

    /// <summary>
    /// docs/privacy-boundary.md section 4.4. Elevated, the key file is read, replaced and removed only as a plain file
    /// of one name: a second name of another file in its place - here a key of the same user kept elsewhere - is
    /// neither read nor removed, and what it names stays exactly as it was.
    /// </summary>
    [Fact]
    public void ElevatedTheKeyFileIsNeverReachedThroughASecondName()
    {
        using var root = new PinnedDataRoot("SpeechKeyStore");
        new SpeechKeyStore(root.Protected).Write("azure:x", SpeechFixtures.Key);
        var before = root.ProtectedContents();
        var store = new SpeechKeyStore(root.Path);
        HardLink.Create(store.FilePath, Path.Combine(root.Protected, SpeechKeyStore.FileName));

        Assert.Null(store.Read("azure:x"));
        Assert.Throws<UnsafeDataPathException>(() => store.Write("azure:x", "replacement-key"));
        Assert.Throws<UnsafeDataPathException>(() => store.Clear());

        Assert.True(File.Exists(store.FilePath));
        Assert.Equal(before, root.ProtectedContents());
        Assert.Empty(Directory.GetFiles(root.Path, SpeechKeyStore.FileName + ".*.tmp"));
    }

    // -------------------------------------------------------------------- settings

    [Fact]
    public void SettingsStartOffWithNoKey()
    {
        var view = Service(new FakeSpeechTransport()).GetSettings();
        Assert.Equal(OnlineSpeechConfig.Off, view.Config);
        Assert.False(view.HasKey);
        Assert.False(view.Configured);
        Assert.Null(view.TargetHost);
    }

    [Fact]
    public void SettingsRoundTripAndTheKeyNeverComesBack()
    {
        var service = Service(new FakeSpeechTransport());
        var view = service.UpdateSettings(AzureUpdate());

        Assert.Equal(new OnlineSpeechConfig(SpeechProvider.Azure, "eastasia", null, null, "zh-CN-XiaoxiaoNeural"), view.Config);
        Assert.True(view.HasKey);
        Assert.True(view.Configured);
        Assert.Equal("eastasia" + OnlineSpeechClient.AzureHostSuffix, view.TargetHost);

        var reread = Service(new FakeSpeechTransport()).GetSettings();
        Assert.Equal(view, reread);

        var wire = SpeechHandlers.SettingsResponse(reread).ToJsonString();
        Assert.DoesNotContain(SpeechFixtures.Key, wire, StringComparison.Ordinal);
        Assert.DoesNotContain("api_key", wire, StringComparison.Ordinal);
        Assert.DoesNotContain(SpeechFixtures.Key, view.ToString(), StringComparison.Ordinal);
        Assert.DoesNotContain(SpeechFixtures.Key, AzureUpdate().ToString(), StringComparison.Ordinal);

        foreach (var key in new[] { "speech.provider", "speech.azure_region", "speech.voice", "speech.openai_base_url", "speech.openai_model" })
        {
            Assert.DoesNotContain(SpeechFixtures.Key, Settings.GetSetting(key) ?? string.Empty, StringComparison.Ordinal);
        }
    }

    [Fact]
    public void AnOmittedFieldIsKeptAndAnEmptyOneIsCleared()
    {
        var service = Service(new FakeSpeechTransport());
        service.UpdateSettings(AzureUpdate());
        service.UpdateSettings(new SpeechSettingsUpdate
        {
            OpenAiBaseUrl = "https://speech.example.com/v1/", OpenAiBaseUrlSpecified = true,
            OpenAiModel = " tts-1 ", OpenAiModelSpecified = true,
        });

        var kept = service.GetSettings();
        Assert.Equal(SpeechProvider.Azure, kept.Config.Provider);
        Assert.Equal("eastasia", kept.Config.AzureRegion);
        Assert.Equal("https://speech.example.com/v1", kept.Config.OpenAiBaseUrl);
        Assert.Equal("tts-1", kept.Config.OpenAiModel);
        Assert.True(kept.HasKey);

        var cleared = service.UpdateSettings(new SpeechSettingsUpdate
        {
            OpenAiModel = "", OpenAiModelSpecified = true, Voice = null, VoiceSpecified = true,
        });
        Assert.Null(cleared.Config.OpenAiModel);
        Assert.Null(cleared.Config.Voice);
        Assert.True(cleared.HasKey);
        Assert.False(cleared.Configured);
    }

    [Fact]
    public void ChangingWhereTheSentenceGoesForgetsTheKey()
    {
        var service = Service(new FakeSpeechTransport());
        service.UpdateSettings(AzureUpdate());

        var otherRegion = service.UpdateSettings(new SpeechSettingsUpdate { AzureRegion = "westus2", AzureRegionSpecified = true });
        Assert.False(otherRegion.HasKey);
        Assert.False(File.Exists(Path.Combine(_directory, SpeechKeyStore.FileName)));

        service.UpdateSettings(new SpeechSettingsUpdate { ApiKey = SpeechFixtures.Key });
        Assert.True(service.GetSettings().HasKey);

        var otherService = service.UpdateSettings(new SpeechSettingsUpdate
        {
            Provider = SpeechProvider.OpenAiCompatible,
            OpenAiBaseUrl = "https://speech.example.com/v1", OpenAiBaseUrlSpecified = true,
            OpenAiModel = "tts-1", OpenAiModelSpecified = true,
            Voice = "alloy", VoiceSpecified = true,
        });
        Assert.False(otherService.HasKey);

        service.UpdateSettings(new SpeechSettingsUpdate { ApiKey = "openai-key" });
        Assert.True(service.GetSettings().HasKey);
        var otherAddress = service.UpdateSettings(new SpeechSettingsUpdate
        {
            OpenAiBaseUrl = "https://proxy.example.net/v1", OpenAiBaseUrlSpecified = true,
        });
        Assert.False(otherAddress.HasKey);

        // Same target, different spelling: the key stays.
        service.UpdateSettings(new SpeechSettingsUpdate { ApiKey = "proxy-key" });
        var sameTarget = service.UpdateSettings(new SpeechSettingsUpdate
        {
            OpenAiBaseUrl = "HTTPS://Proxy.Example.net/v1/", OpenAiBaseUrlSpecified = true, Voice = "nova", VoiceSpecified = true,
        });
        Assert.True(sameTarget.HasKey);

        // Switching off keeps nothing sendable.
        var off = service.UpdateSettings(new SpeechSettingsUpdate { Provider = SpeechProvider.None });
        Assert.False(off.HasKey);
        Assert.Null(off.TargetHost);
    }

    [Fact]
    public void AKeyChangeAndATargetChangeTogetherBindTheNewKeyToTheNewTarget()
    {
        var service = Service(new FakeSpeechTransport());
        service.UpdateSettings(AzureUpdate("first-key"));
        var moved = service.UpdateSettings(new SpeechSettingsUpdate
        {
            AzureRegion = "westus2", AzureRegionSpecified = true, ApiKey = "second-key",
        });

        Assert.True(moved.HasKey);
        var store = new SpeechKeyStore(_directory);
        Assert.Equal("second-key", store.Read(OnlineSpeechClient.KeyBinding(moved.Config)));
        Assert.Null(store.Read("azure:eastasia" + OnlineSpeechClient.AzureHostSuffix));
    }

    [Theory]
    [InlineData("westus2", "replacement-key", true)]
    [InlineData("eastasia", "replacement-key", false)]
    [InlineData("eastasia", "", false)]
    [InlineData("westus2", null, false)]
    public async Task AFailedSettingsTransactionPreservesThePreviousKeyAfterRestart(
        string requestedRegion, string? requestedKey, bool legacyKey)
    {
        using var service = Service(new FakeSpeechTransport());
        if (legacyKey)
        {
            var config = SpeechSettingsStore.Write(Settings, SpeechFixtures.Azure());
            service.Keys.Write(OnlineSpeechClient.KeyBinding(config)!, SpeechFixtures.Key);
        }
        else
        {
            service.UpdateSettings(AzureUpdate());
        }
        var before = service.GetSettings();
        Assert.True(before.HasKey);
        var committedCiphertext = File.ReadAllBytes(service.Keys.FilePath);
        var change = new SpeechSettingsUpdate
        {
            AzureRegion = requestedRegion,
            AzureRegionSpecified = true,
            ApiKey = requestedKey,
        };

        MakeDatabaseReadOnly();

        var failure = Assert.Throws<SqliteException>(() => service.UpdateSettings(change));
        Assert.Equal(8, failure.SqliteErrorCode);
        Assert.Equal(before, service.GetSettings());
        Assert.Equal(committedCiphertext, File.ReadAllBytes(service.Keys.FilePath));
        Assert.Empty(Directory.GetFiles(_directory, "*.pending"));

        _database.Reopen();
        var transport = new FakeSpeechTransport();
        using var restarted = Service(transport);
        Assert.Equal(before, restarted.GetSettings());
        await AssertAzureKeySentAsync(restarted, transport, "eastasia", SpeechFixtures.Key);
        var retry = restarted.UpdateSettings(change);
        Assert.Equal(requestedRegion, retry.Config.AzureRegion);
        Assert.Equal(!string.IsNullOrEmpty(requestedKey), retry.HasKey);
    }

    [Theory]
    [InlineData("eastasia")]
    [InlineData("westus2")]
    public async Task ACommittedStagedKeySurvivesRestartAndALaterFailedWrite(string newRegion)
    {
        using var service = Service(new FakeSpeechTransport());
        service.UpdateSettings(AzureUpdate());
        using var lockedPrimary = File.Open(service.Keys.FilePath, FileMode.Open, FileAccess.Read, FileShare.Read);
        var committed = service.UpdateSettings(new SpeechSettingsUpdate
        {
            AzureRegion = newRegion, AzureRegionSpecified = true, ApiKey = "committed-key",
        });
        Assert.True(committed.HasKey);
        var stagedPath = Assert.Single(Directory.GetFiles(_directory, "*.pending"));

        _database.Reopen();
        var transport = new FakeSpeechTransport();
        using var restarted = Service(transport);
        Assert.Equal(committed, restarted.GetSettings());
        await AssertAzureKeySentAsync(restarted, transport, newRegion, "committed-key");

        MakeDatabaseReadOnly();
        var failure = Assert.Throws<SqliteException>(() =>
            restarted.UpdateSettings(new SpeechSettingsUpdate { ApiKey = "uncommitted-key" }));
        Assert.Equal(8, failure.SqliteErrorCode);
        Assert.Equal(stagedPath, Assert.Single(Directory.GetFiles(_directory, "*.pending")));
        Assert.Equal(committed, restarted.GetSettings());

        _database.Reopen();
        var recoveredTransport = new FakeSpeechTransport();
        using var recovered = Service(recoveredTransport);
        Assert.Equal(committed, recovered.GetSettings());
        await AssertAzureKeySentAsync(recovered, recoveredTransport, newRegion, "committed-key");
    }

    [Fact]
    public async Task AnUncommittedStagedKeyIsIgnoredAfterRestart()
    {
        using var service = Service(new FakeSpeechTransport());
        var committed = service.UpdateSettings(AzureUpdate());
        service.Keys.Stage(OnlineSpeechClient.KeyBinding(committed.Config)!, "uncommitted-key",
            SpeechSettingsStore.ReadKeyRevision(Settings));
        Assert.Single(Directory.GetFiles(_directory, "*.pending"));

        _database.Reopen();
        var transport = new FakeSpeechTransport();
        using var restarted = Service(transport);
        Assert.Equal(committed, restarted.GetSettings());
        await AssertAzureKeySentAsync(restarted, transport, "eastasia", SpeechFixtures.Key);
    }

    private void MakeDatabaseReadOnly() =>
        _database.Database.Read(connection =>
        {
            using var command = connection.CreateCommand();
            command.CommandText = "PRAGMA query_only = ON;";
            return command.ExecuteNonQuery();
        });

    private static async Task AssertAzureKeySentAsync(
        OnlineSpeechService service, FakeSpeechTransport transport, string region, string key)
    {
        await service.SynthesizeAsync(new SpeechRequest(Text, 100, true), default);
        var request = Assert.Single(transport.Requests);
        Assert.Equal(region + OnlineSpeechClient.AzureHostSuffix, request.Uri.Host);
        Assert.Equal(key, request.Header(OnlineSpeechClient.AzureKeyHeader));
    }

    [Fact]
    public void AnEmptyKeyClearsIt()
    {
        var service = Service(new FakeSpeechTransport());
        service.UpdateSettings(AzureUpdate());
        var cleared = service.UpdateSettings(new SpeechSettingsUpdate { ApiKey = "" });
        Assert.False(cleared.HasKey);
        Assert.Equal("eastasia", cleared.Config.AzureRegion);
    }

    [Theory]
    [InlineData("region", "payload.azure_region")]
    [InlineData("url-http", "payload.openai_base_url")]
    [InlineData("url-query", "payload.openai_base_url")]
    [InlineData("model", "payload.openai_model")]
    [InlineData("voice", "payload.voice")]
    [InlineData("azure-voice", "payload.voice")]
    [InlineData("key-space", "payload.api_key")]
    [InlineData("key-without-target", "payload.api_key")]
    public void AnInvalidUpdateNamesTheFieldAndWritesNothing(string what, string field)
    {
        var service = Service(new FakeSpeechTransport());
        var update = what switch
        {
            "region" => new SpeechSettingsUpdate { AzureRegion = "east.asia", AzureRegionSpecified = true },
            "url-http" => new SpeechSettingsUpdate { OpenAiBaseUrl = "http://speech.example.com", OpenAiBaseUrlSpecified = true },
            "url-query" => new SpeechSettingsUpdate { OpenAiBaseUrl = "https://speech.example.com/?k=1", OpenAiBaseUrlSpecified = true },
            "model" => new SpeechSettingsUpdate { OpenAiModel = "a model", OpenAiModelSpecified = true },
            "voice" => new SpeechSettingsUpdate { Voice = "<voice>", VoiceSpecified = true },
            "azure-voice" => new SpeechSettingsUpdate { Provider = SpeechProvider.Azure, Voice = "vendor/voice", VoiceSpecified = true },
            "key-space" => AzureUpdate("a b"),
            _ => new SpeechSettingsUpdate { ApiKey = SpeechFixtures.Key },
        };

        var error = Assert.Throws<CollectorException>(() => service.UpdateSettings(update));
        Assert.Equal(ErrorCodes.BadRequest, error.Code);
        Assert.Equal(field, error.Field);
        Assert.Equal(OnlineSpeechConfig.Off, service.GetSettings().Config);
        Assert.False(File.Exists(Path.Combine(_directory, SpeechKeyStore.FileName)));
    }

    [Fact]
    public void UnreadableStoredSettingsReadAsUnset()
    {
        Settings.SetSetting("speech.provider", "\"AZURE\"");
        Settings.SetSetting("speech.azure_region", "\"east.asia\"");
        Settings.SetSetting("speech.openai_base_url", "\"http://speech.example.com\"");
        Settings.SetSetting("speech.voice", "42");
        Settings.SetSetting("speech.openai_model", "{not json");

        Assert.Equal(OnlineSpeechConfig.Off, SpeechSettingsStore.Read(Settings));
    }

    // -------------------------------------------------------------------- synthesis

    [Fact]
    public async Task TheKillSwitchComesBeforeTheCache()
    {
        var transport = new FakeSpeechTransport();
        var service = Service(transport);
        service.UpdateSettings(AzureUpdate());
        var spoken = await service.SynthesizeAsync(new SpeechRequest(Text, 100, false), default);
        Assert.True(File.Exists(spoken.AudioPath));

        var disabled = Service(transport, killSwitch: "1");
        var error = await Assert.ThrowsAsync<CollectorException>(() =>
            disabled.SynthesizeAsync(new SpeechRequest(Text, 100, false), default));
        Assert.Equal(ErrorCodes.SpeechDisabled, error.Code);
        Assert.Single(transport.Requests);
        Assert.True(disabled.Diagnostics().KillSwitch);
    }

    [Fact]
    public async Task NothingIsSentUntilServiceAndKeyAreThere()
    {
        var transport = new FakeSpeechTransport();
        var service = Service(transport);

        var off = await Assert.ThrowsAsync<CollectorException>(() => service.SynthesizeAsync(new SpeechRequest(Text, 100, false), default));
        Assert.Equal(ErrorCodes.SpeechNotConfigured, off.Code);

        service.UpdateSettings(AzureUpdate(key: null));
        var noKey = await Assert.ThrowsAsync<CollectorException>(() => service.SynthesizeAsync(new SpeechRequest(Text, 100, true), default));
        Assert.Equal(ErrorCodes.SpeechNotConfigured, noKey.Code);
        Assert.Empty(transport.Requests);
    }

    [Fact]
    public async Task ASentenceIsRequestedOnceThenServedFromTheCacheAndATestAlwaysAsks()
    {
        var transport = new FakeSpeechTransport();
        var service = Service(transport);
        service.UpdateSettings(AzureUpdate());

        var first = await service.SynthesizeAsync(new SpeechRequest(Text, 120, false), default);
        Assert.False(first.FromCache);
        Assert.Equal(SpeechProvider.Azure, first.Provider);
        Assert.True(service.Cache.Contains(first.AudioPath));
        Assert.Equal(WaveFile.Silence(), File.ReadAllBytes(first.AudioPath));
        Assert.Contains("rate='+20%'", Encoding.UTF8.GetString(transport.Requests.Single().Body), StringComparison.Ordinal);

        var again = await service.SynthesizeAsync(new SpeechRequest(Text, 120, false), default);
        Assert.True(again.FromCache);
        Assert.Equal(first.AudioPath, again.AudioPath);
        Assert.Single(transport.Requests);

        var test = await service.SynthesizeAsync(new SpeechRequest(Text, 120, true), default);
        Assert.False(test.FromCache);
        Assert.Equal(2, transport.Requests.Count);

        var otherRate = await service.SynthesizeAsync(new SpeechRequest(Text, 100, false), default);
        Assert.False(otherRate.FromCache);
        Assert.NotEqual(first.AudioPath, otherRate.AudioPath);
        Assert.Equal(3, transport.Requests.Count);

        var diagnostics = service.Diagnostics();
        Assert.Equal("azure", diagnostics.Provider);
        Assert.Equal("OK", diagnostics.LastOutcome);
        Assert.Equal(_database.Clock.UtcNow, diagnostics.LastRequestAtUtc);
        Assert.False(diagnostics.KillSwitch);
    }

    [Theory]
    [InlineData("model")]
    [InlineData("endpoint")]
    [InlineData("region")]
    public async Task ChangingTheSynthesisTargetDoesNotReplayAudioFromThePreviousConfiguration(string field)
    {
        var transport = new FakeSpeechTransport();
        using var service = Service(transport);
        var original = field == "region" ? AzureUpdate() : new SpeechSettingsUpdate
        {
            Provider = SpeechProvider.OpenAiCompatible,
            OpenAiBaseUrl = "https://speech.example.com/v1", OpenAiBaseUrlSpecified = true,
            OpenAiModel = "tts-1", OpenAiModelSpecified = true,
            Voice = "alloy", VoiceSpecified = true,
            ApiKey = SpeechFixtures.Key,
        };
        service.UpdateSettings(original);
        var request = new SpeechRequest(Text, 100, false);
        var first = await service.SynthesizeAsync(request, default);
        Assert.True((await service.SynthesizeAsync(request, default)).FromCache);
        Assert.Single(transport.Requests);

        service.UpdateSettings(field switch
        {
            "model" => new SpeechSettingsUpdate { OpenAiModel = "tts-1-hd", OpenAiModelSpecified = true },
            "endpoint" => new SpeechSettingsUpdate
            {
                OpenAiBaseUrl = "https://other.example.com/v1", OpenAiBaseUrlSpecified = true,
                ApiKey = SpeechFixtures.Key,
            },
            _ => new SpeechSettingsUpdate
            {
                AzureRegion = "westus2", AzureRegionSpecified = true, ApiKey = SpeechFixtures.Key,
            },
        });
        var changed = await service.SynthesizeAsync(request, default);
        Assert.False(changed.FromCache);
        Assert.NotEqual(first.AudioPath, changed.AudioPath);
        Assert.Equal(2, transport.Requests.Count);
        Assert.True((await service.SynthesizeAsync(request, default)).FromCache);
        Assert.Equal(2, transport.Requests.Count);

        service.UpdateSettings(original);
        var restored = await service.SynthesizeAsync(request, default);
        Assert.True(restored.FromCache);
        Assert.Equal(first.AudioPath, restored.AudioPath);
        Assert.Equal(2, transport.Requests.Count);
    }

    [Theory]
    [InlineData(401, "ERR_SPEECH_AUTH")]
    [InlineData(403, "ERR_SPEECH_AUTH")]
    [InlineData(429, "ERR_SPEECH_QUOTA")]
    [InlineData(500, "ERR_SPEECH_NETWORK")]
    [InlineData(302, "ERR_SPEECH_NETWORK")]
    public async Task AFailedRequestIsOneErrorCodeWithoutTheServiceText(int status, string code)
    {
        var transport = new FakeSpeechTransport((request, _) => Task.FromResult(
            FakeSpeechTransport.Status(request, status, "denied for key " + SpeechFixtures.Key)));
        var service = Service(transport);
        service.UpdateSettings(AzureUpdate());

        var error = await Assert.ThrowsAsync<CollectorException>(() => service.SynthesizeAsync(new SpeechRequest(Text, 100, false), default));
        Assert.Equal(code, error.Code);
        Assert.Equal(status, error.Details!["http_status"]);
        Assert.DoesNotContain(SpeechFixtures.Key, error.Message, StringComparison.Ordinal);
        Assert.DoesNotContain("denied", error.Message, StringComparison.Ordinal);
        Assert.All(error.Details.Values, value => Assert.DoesNotContain("denied", value?.ToString() ?? string.Empty, StringComparison.Ordinal));
        Assert.Empty(Directory.Exists(service.Cache.Directory) ? Directory.GetFiles(service.Cache.Directory) : Array.Empty<string>());
        Assert.Equal(code, service.Diagnostics().LastOutcome);
    }

    [Fact]
    public async Task BadAudioAndTimeoutsMapToTheirCodes()
    {
        var format = Service(new FakeSpeechTransport((request, _) => Task.FromResult(
            FakeSpeechTransport.Wav(request, Encoding.UTF8.GetBytes("not a wav")))));
        format.UpdateSettings(AzureUpdate());
        var bad = await Assert.ThrowsAsync<CollectorException>(() => format.SynthesizeAsync(new SpeechRequest(Text, 100, false), default));
        Assert.Equal(ErrorCodes.SpeechFormat, bad.Code);
        Assert.Equal("NOT_RIFF_WAVE", bad.Details!["reason"]);
        Assert.False(bad.Retryable);

        var slow = Service(FakeSpeechTransport.NeverAnswers(), TimeSpan.FromMilliseconds(100));
        var timeout = await Assert.ThrowsAsync<CollectorException>(() => slow.SynthesizeAsync(new SpeechRequest(Text, 100, true), default));
        Assert.Equal(ErrorCodes.SpeechTimeout, timeout.Code);
        Assert.True(timeout.Retryable);
    }

    /// <summary>
    /// Audit 2026-11-20 F-1: good audio this computer cannot keep in <c>tts-cache\</c> is a local failure, not the
    /// service's format - neither ERR_SPEECH_FORMAT nor a sentence that blames the service's audio.
    /// </summary>
    [Fact]
    public async Task GoodAudioThatCannotBeCachedIsNotReportedAsTheServicesFormat()
    {
        var service = Service(new FakeSpeechTransport((request, _) => Task.FromResult(FakeSpeechTransport.Wav(request))));
        service.UpdateSettings(AzureUpdate());
        File.WriteAllText(service.Cache.Directory, "a file where the cache folder belongs");

        var error = await Assert.ThrowsAsync<CollectorException>(() => service.SynthesizeAsync(new SpeechRequest(Text, 100, false), default));
        Assert.Equal(ErrorCodes.Internal, error.Code);
        Assert.Equal("CACHE_WRITE", error.Details!["reason"]);
        Assert.False(error.Retryable);
        Assert.DoesNotContain("WAV", error.Message, StringComparison.Ordinal);
    }

    /// <summary>
    /// contracts/error-codes.md: a sentence the service gives up on because it is stopping is
    /// <c>ERR_SPEECH_TIMEOUT</c> with reason <c>CANCELLED</c>, and may be tried again - the one in flight and the
    /// one waiting for the slot alike (audit 2026-10-03, OE-6a). Never <c>ERR_SPEECH_DISABLED</c>, which names the
    /// kill switch.
    /// </summary>
    [Fact]
    public async Task ASentenceCutShortByTheServiceStoppingIsARetryableTimeout()
    {
        var transport = FakeSpeechTransport.NeverAnswers();
        var service = Service(transport, TimeSpan.FromSeconds(30));
        service.UpdateSettings(AzureUpdate());
        var inFlight = service.SynthesizeAsync(new SpeechRequest(Text, 100, true), default);
        await Poll.UntilAsync(() => transport.Requests.Count == 1, "timed out waiting for the fake transport");
        var waiting = service.SynthesizeAsync(new SpeechRequest(Text + "b", 100, true), default);

        service.Dispose();

        foreach (var cut in new[] { inFlight, waiting })
        {
            var error = await Assert.ThrowsAsync<CollectorException>(() => cut.WaitAsync(TimeSpan.FromSeconds(10)));
            Assert.Equal(ErrorCodes.SpeechTimeout, error.Code);
            Assert.Equal("CANCELLED", error.Details!["reason"]);
            Assert.True(error.Retryable);
        }
    }

    [Fact]
    public async Task OneRequestAtATimeThreeWaitingAndTheFifthFailsAtOnce()
    {
        var release = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var inFlight = 0;
        var maxInFlight = 0;
        var transport = new FakeSpeechTransport(async (request, _) =>
        {
            var now = Interlocked.Increment(ref inFlight);
            lock (release)
            {
                maxInFlight = Math.Max(maxInFlight, now);
            }

            await release.Task;
            Interlocked.Decrement(ref inFlight);
            return FakeSpeechTransport.Wav(request);
        });
        var service = Service(transport, TimeSpan.FromSeconds(30));
        service.UpdateSettings(AzureUpdate());

        var admitted = Enumerable.Range(0, 4)
            .Select(index => service.SynthesizeAsync(new SpeechRequest(Text + index, 100, false), default))
            .ToArray();
        await Poll.UntilAsync(() => transport.Requests.Count == 1, "timed out waiting for the fake transport");

        var fifth = await Assert.ThrowsAsync<CollectorException>(() =>
            service.SynthesizeAsync(new SpeechRequest(Text + "5", 100, false), default));
        Assert.Equal(ErrorCodes.SpeechTimeout, fifth.Code);
        Assert.Equal("QUEUE_FULL", fifth.Details!["reason"]);
        Assert.Single(transport.Requests);

        release.SetResult();
        var results = await Task.WhenAll(admitted);
        Assert.All(results, result => Assert.False(result.FromCache));
        Assert.Equal(4, transport.Requests.Count);
        Assert.Equal(1, maxInFlight);

        // The slot is free again.
        Assert.False((await service.SynthesizeAsync(new SpeechRequest(Text + "6", 100, false), default)).FromCache);
        Assert.Equal(3, OnlineSpeechService.MaxQueued);
    }

    [Fact]
    public async Task ASentenceWaitsNoLongerThanOneRequestsBudget()
    {
        var release = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var transport = new FakeSpeechTransport(async (request, _) =>
        {
            await release.Task; // ignores its budget on purpose: the slot stays taken
            return FakeSpeechTransport.Wav(request);
        });
        var service = Service(transport, TimeSpan.FromMilliseconds(200));
        service.UpdateSettings(AzureUpdate());

        var holder = service.SynthesizeAsync(new SpeechRequest(Text, 100, true), default);
        await Poll.UntilAsync(() => transport.Requests.Count == 1, "timed out waiting for the fake transport");

        // It waits for the slot - one request's budget, 200 ms here - and no longer: not the holder's whole request,
        // which never ends by itself (review R4, L-F3).
        var clock = System.Diagnostics.Stopwatch.StartNew();
        var waited = await Assert.ThrowsAsync<CollectorException>(() =>
            service.SynthesizeAsync(new SpeechRequest(Text + "b", 100, true), default).WaitAsync(TimeSpan.FromSeconds(10)));
        clock.Stop();
        Assert.Equal(ErrorCodes.SpeechTimeout, waited.Code);
        Assert.Equal("QUEUE_WAIT", waited.Details!["reason"]);
        Assert.InRange(clock.Elapsed, TimeSpan.FromMilliseconds(150), TimeSpan.FromSeconds(3));

        release.SetResult();
        try
        {
            await holder; // past its own budget: either outcome is fine, it only has to finish
        }
        catch (CollectorException)
        {
        }
    }

    [Fact]
    public async Task TheLogHoldsErrorCodesAndHostsButNeverTheKeyTheTextOrTheAnswer()
    {
        var logDirectory = Path.Combine(_directory, "logs");
        using (var logger = new RotatingFileLogger(logDirectory, _database.Clock))
        {
            var status = 200;
            var transport = new FakeSpeechTransport((request, _) => Task.FromResult(status == 200
                ? FakeSpeechTransport.Wav(request)
                : FakeSpeechTransport.Status(request, status, "bad key " + SpeechFixtures.Key)));
            var service = Service(transport, logger: logger);
            service.UpdateSettings(AzureUpdate());
            await service.SynthesizeAsync(new SpeechRequest(Text, 100, false), default);
            status = 401;
            await Assert.ThrowsAsync<CollectorException>(() => service.SynthesizeAsync(new SpeechRequest(Text, 100, true), default));
            service.UpdateSettings(new SpeechSettingsUpdate { ApiKey = "another-secret-key" });
        }

        var log = string.Concat(Directory.GetFiles(logDirectory, "*.log").Select(path => File.ReadAllText(path)));
        Assert.Contains("speech_request", log, StringComparison.Ordinal);
        Assert.Contains("ERR_SPEECH_AUTH", log, StringComparison.Ordinal);
        Assert.Contains("\"OK\"", log, StringComparison.Ordinal);
        Assert.Contains("eastasia" + OnlineSpeechClient.AzureHostSuffix, log, StringComparison.Ordinal);
        Assert.DoesNotContain(SpeechFixtures.Key, log, StringComparison.Ordinal);
        Assert.DoesNotContain("another-secret-key", log, StringComparison.Ordinal);
        Assert.DoesNotContain("bad key", log, StringComparison.Ordinal);
        Assert.DoesNotContain(Text, log, StringComparison.Ordinal);
        Assert.DoesNotContain("cognitiveservices", log, StringComparison.Ordinal);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public async Task ConcurrentSettingsUpdatesKeepTheLaterVoiceAndTarget(bool changeTarget)
    {
        using var protector = new PausingProtector();
        var keys = new SpeechKeyStore(_directory, protector);
        using var service = new OnlineSpeechService(Settings, keys,
            new SpeechCache(_directory, _database.Clock), SpeechFixtures.Client(new FakeSpeechTransport()));
        service.UpdateSettings(AzureUpdate());
        protector.PauseNextWrite = true;
        var first = Task.Factory.StartNew(() => service.UpdateSettings(new SpeechSettingsUpdate
        {
            ApiKey = "replacement-key",
        }), CancellationToken.None, TaskCreationOptions.LongRunning, TaskScheduler.Default);
        Task<SpeechSettingsView>? second = null;
        using var secondStarted = new ManualResetEventSlim();
        try
        {
            Assert.True(protector.Entered.Wait(TimeSpan.FromSeconds(10)));
            second = Task.Factory.StartNew(() =>
            {
                secondStarted.Set();
                return service.UpdateSettings(new SpeechSettingsUpdate
                {
                    Voice = "zh-CN-YunxiNeural", VoiceSpecified = true,
                    AzureRegion = changeTarget ? "westus2" : null, AzureRegionSpecified = changeTarget,
                });
            }, CancellationToken.None, TaskCreationOptions.LongRunning, TaskScheduler.Default);
            Assert.True(secondStarted.Wait(TimeSpan.FromSeconds(10)));
            // The competing call either waits its turn behind the paused one - serialised, it waits for the database
            // gate the first holds - or, unserialised, runs to its end and has its newer snapshot overwritten. Wait for
            // whichever happens, instead of half a second of wall time (review R4, M13).
            var database = _database.Database;
            await Poll.UntilAsync(() => database.GateWaiters > 0 || second.IsCompleted,
                "the second update neither waited nor finished");
            Assert.False(second.IsCompleted, "the second update ran while the first was still being written");
        }
        finally
        {
            protector.Release.Set();
            await first.WaitAsync(TimeSpan.FromSeconds(10));
            if (second is not null) await second.WaitAsync(TimeSpan.FromSeconds(10));
        }

        var settings = service.GetSettings();
        Assert.Equal("zh-CN-YunxiNeural", settings.Config.Voice);
        Assert.Equal(changeTarget ? "westus2" : "eastasia", settings.Config.AzureRegion);
        Assert.Equal(!changeTarget, settings.HasKey);
        Assert.Equal(changeTarget ? null : "replacement-key",
            keys.Read(OnlineSpeechClient.KeyBinding(settings.Config)));
    }

    /// <summary>
    /// Review 2026-12-16 M4: nothing waits for the database while holding the lock the settings and the key share. A
    /// sentence whose settings read waits out a long hold of the database must not hold 读取语音设置 behind it on a pipe's
    /// read loop, which waits only briefly for the database (SqliteDatabase.BoundGateWaits): that read is refused,
    /// retryable, after its short wait instead of waiting out the hold.
    /// </summary>
    [Fact]
    public async Task ASettingsReadOnTheReadLoopIsNotHeldBehindASentenceWaitingForTheDatabase()
    {
        using var service = Service(new FakeSpeechTransport());
        var database = _database.Database;
        var blocker = new DatabaseBlocker(database);
        await blocker.Entered.WaitAsync(TimeSpan.FromSeconds(10));
        Task<SpeechSynthesis> sentence;
        Task<SpeechSettingsView> read;
        try
        {
            // The sentence's wait is announced only so the test can see it begin; it changes nothing else here.
            sentence = Task.Run(() =>
            {
                using var visible = database.AnnounceLiveCaptureWaits();
                return service.SynthesizeAsync(new SpeechRequest(Text, 100, Test: false), CancellationToken.None);
            });
            await Poll.UntilAsync(() => database.IsLiveCaptureWaiting, "the sentence never waited for the database");

            read = Task.Run(() =>
            {
                using var bounded = database.BoundGateWaits();
                return service.GetSettings();
            });
            await Task.WhenAny(read, Task.Delay(TimeSpan.FromSeconds(10)));
            Assert.True(read.IsCompleted, "the settings read waited out the hold behind the sentence");
        }
        finally
        {
            await blocker.DisposeAsync();
        }

        var refusal = await Assert.ThrowsAsync<CollectorException>(() => read);
        Assert.Equal(ErrorCodes.DbBusy, refusal.Code);
        Assert.True(refusal.Retryable);
        var notConfigured = await Assert.ThrowsAsync<CollectorException>(() => sentence.WaitAsync(TimeSpan.FromSeconds(10)));
        Assert.Equal(ErrorCodes.SpeechNotConfigured, notConfigured.Code);
    }

    private sealed class PausingProtector : ISecretProtector, IDisposable
    {
        public bool PauseNextWrite { get; set; }
        public ManualResetEventSlim Entered { get; } = new();
        public ManualResetEventSlim Release { get; } = new();

        public byte[] Protect(byte[] plaintext)
        {
            if (PauseNextWrite)
            {
                PauseNextWrite = false;
                Entered.Set();
                if (!Release.Wait(TimeSpan.FromSeconds(10))) throw new TimeoutException();
            }
            return DpapiProtector.Instance.Protect(plaintext);
        }

        public byte[] Unprotect(byte[] ciphertext) => DpapiProtector.Instance.Unprotect(ciphertext);

        public void Dispose()
        {
            Entered.Dispose();
            Release.Dispose();
        }
    }

    private sealed class BrokenProtector : ISecretProtector
    {
        public byte[] Protect(byte[] plaintext) => throw new CryptographicException("broken");

        public byte[] Unprotect(byte[] ciphertext) => throw new CryptographicException("broken");
    }
}
