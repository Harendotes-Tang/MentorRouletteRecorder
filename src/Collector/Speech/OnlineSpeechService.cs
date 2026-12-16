using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Diagnostics;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Storage;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.Speech;

/// <summary>One voice the settings page offers for a service.</summary>
/// <param name="Name">Name sent to the service.</param>
/// <param name="Label">What the settings page shows, in Simplified Chinese.</param>
public sealed record SpeechVoiceOption(string Name, string Label)
{
    /// <summary>A voice whose label is a catalogue text (contracts/collector-texts.md).</summary>
    /// <param name="name">Name sent to the service.</param>
    /// <param name="label">What the settings page shows.</param>
    public SpeechVoiceOption(string name, UserText label)
        : this(name, (label ?? throw new ArgumentNullException(nameof(label))).Chinese) => LabelText = label;

    /// <summary>The label as a catalogue text; null when the label is the service's own voice name.</summary>
    public UserText? LabelText { get; }
}

/// <summary>What <c>GetSpeechSettings</c> reports. There is deliberately no key here, only whether one is stored.</summary>
/// <param name="Config">Settings in force.</param>
/// <param name="HasKey">A key is stored for the settings' target.</param>
/// <param name="TargetHost">Host a sentence would be sent to, or null.</param>
public sealed record SpeechSettingsView(OnlineSpeechConfig Config, bool HasKey, string? TargetHost)
{
    /// <summary>A request could be sent right now, kill switch aside.</summary>
    public bool Configured => Config.IsComplete && HasKey;
}

/// <summary>One <c>SynthesizeSpeech</c> request, validated.</summary>
/// <param name="Text">Prepared sentence.</param>
/// <param name="RatePercent">Rate in percent, 50-200.</param>
/// <param name="Test">The settings page's 测试 button: skips the cache read.</param>
public sealed record SpeechRequest(string Text, int RatePercent, bool Test);

/// <summary>A sentence ready to play.</summary>
/// <param name="AudioPath">Full path of the WAV inside <c>tts-cache\</c>.</param>
/// <param name="FromCache">True when no request was sent.</param>
/// <param name="Provider">Service that produced it.</param>
public sealed record SpeechSynthesis(string AudioPath, bool FromCache, SpeechProvider Provider);

/// <summary>What the sanitized diagnostics report may say about online speech: never where, never the key.</summary>
/// <param name="Provider">Service token in force.</param>
/// <param name="KillSwitch">True when <c>MR_DISABLE_ONLINE_SPEECH</c> is set.</param>
/// <param name="LastRequestAtUtc">When this process last sent a request.</param>
/// <param name="LastOutcome">Error code of that request, or <c>OK</c>.</param>
public sealed record OnlineSpeechDiagnostics(
    string Provider, bool KillSwitch, DateTimeOffset? LastRequestAtUtc, string? LastOutcome)
{
    /// <summary>Nothing configured, nothing sent.</summary>
    public static OnlineSpeechDiagnostics None { get; } = new("none", false, null, null);
}

/// <summary>
/// Online speech as the IPC layer sees it: settings, the key,
/// the cache, and a one-at-a-time request slot in front of <see cref="OnlineSpeechClient"/>.
///
/// Order of a synthesis: the kill switch; the settings and the key; the cache (unless it is a test);
/// a place in the queue - one request in flight and at most <see cref="MaxQueued"/> waiting, each
/// waiting no longer than one request's budget; the cache again, in case the sentence ahead was the
/// same one; the request; the cache write. Every failure of the service or the request is one
/// <c>ERR_SPEECH_*</c> error with no response text in it, and one log line with the error code and the
/// host; a cache write that fails on this computer is <c>ERR_INTERNAL</c> (<c>reason = CACHE_WRITE</c>).
/// </summary>
public sealed class OnlineSpeechService : IDisposable
{
    /// <summary>Sentences allowed to wait behind the one in flight; the next one fails at once.</summary>
    public const int MaxQueued = 3;

    /// <summary>
    /// The zh-CN neural voices the settings page offers for Azure. Names checked against Microsoft's
    /// "Language and voice support for the Speech service" table on 2026-09-16; any other name
    /// matching <c>^[A-Za-z0-9-]{3,64}$</c> is accepted too.
    /// </summary>
    public static IReadOnlyList<SpeechVoiceOption> AzureVoices { get; } = Array.AsReadOnly(new[]
    {
        new SpeechVoiceOption("zh-CN-XiaoxiaoNeural", CollectorTexts.SpeechVoiceXiaoxiao()),
        new SpeechVoiceOption("zh-CN-YunxiNeural", CollectorTexts.SpeechVoiceYunxi()),
        new SpeechVoiceOption("zh-CN-XiaoyiNeural", CollectorTexts.SpeechVoiceXiaoyi()),
        new SpeechVoiceOption("zh-CN-YunjianNeural", CollectorTexts.SpeechVoiceYunjian()),
        new SpeechVoiceOption("zh-CN-XiaochenNeural", CollectorTexts.SpeechVoiceXiaochen()),
        new SpeechVoiceOption("zh-CN-YunyangNeural", CollectorTexts.SpeechVoiceYunyang()),
    });

    /// <summary>
    /// The voices the OpenAI speech API has offered since its first model. Other compatible services
    /// name theirs differently, so any name is accepted.
    /// </summary>
    public static IReadOnlyList<SpeechVoiceOption> OpenAiVoices { get; } = Array.AsReadOnly(new[]
    {
        new SpeechVoiceOption("alloy", "alloy"),
        new SpeechVoiceOption("echo", "echo"),
        new SpeechVoiceOption("fable", "fable"),
        new SpeechVoiceOption("onyx", "onyx"),
        new SpeechVoiceOption("nova", "nova"),
        new SpeechVoiceOption("shimmer", "shimmer"),
    });

    private readonly SettingsRepository _settings;
    private readonly SpeechKeyStore _keys;
    private readonly SpeechCache _cache;
    private readonly OnlineSpeechClient _client;
    private readonly Func<RotatingFileLogger> _logger;
    private readonly IClock _clock;
    private readonly SemaphoreSlim _slot = new(1, 1);
    private readonly CancellationTokenSource _stopping = new();
    private readonly object _gate = new();

    // Settings and the separately stored key form one update; the database's own gate keeps it whole (Read). A lock of
    // this service taken before it would make a thread wait for the database while holding that lock, and a settings
    // read on a pipe's read loop wait behind it past its short bound (SqliteDatabase.BoundGateWaits; review
    // 2026-12-16 M4). Never hold it across network I/O.
    private readonly SqliteDatabase _database;
    private int _admitted;
    private DateTimeOffset? _lastRequestAtUtc;
    private string? _lastOutcome;
    private bool _disposed;

    /// <summary>Creates the service.</summary>
    /// <param name="settings">Settings repository.</param>
    /// <param name="keys">Key store.</param>
    /// <param name="cache">Audio cache.</param>
    /// <param name="client">Client; the production client in the shipping Collector.</param>
    /// <param name="logger">The diagnostic log in force, read on every write.</param>
    /// <param name="clock">Clock for the diagnostics stamp.</param>
    public OnlineSpeechService(
        SettingsRepository settings,
        SpeechKeyStore keys,
        SpeechCache cache,
        OnlineSpeechClient client,
        Func<RotatingFileLogger>? logger = null,
        IClock? clock = null)
    {
        ArgumentNullException.ThrowIfNull(settings);
        ArgumentNullException.ThrowIfNull(keys);
        ArgumentNullException.ThrowIfNull(cache);
        ArgumentNullException.ThrowIfNull(client);
        _settings = settings;
        _database = settings.Database;
        _keys = keys;
        _cache = cache;
        _client = client;
        _logger = logger ?? (() => RotatingFileLogger.Disabled);
        _clock = clock ?? SystemClock.Instance;
    }

    /// <summary>The audio cache.</summary>
    public SpeechCache Cache => _cache;

    /// <summary>The key store.</summary>
    public SpeechKeyStore Keys => _keys;

    /// <summary>The settings in force, without the key.</summary>
    public SpeechSettingsView GetSettings() =>
        _database.Read(_ => View(SpeechSettingsStore.Read(_settings), SpeechSettingsStore.ReadKeyRevision(_settings)));

    /// <summary>
    /// Applies an update. Everything is validated first. A new key is encrypted for the target the
    /// update leads to; changing the target without a new key forgets the old one, so a key is only
    /// ever sent where it was entered for.
    /// </summary>
    /// <param name="update">Requested changes.</param>
    public SpeechSettingsView UpdateSettings(SpeechSettingsUpdate update)
    {
        ArgumentNullException.ThrowIfNull(update);
        return _database.Read(_ => UpdateSettingsCore(update));
    }

    private SpeechSettingsView UpdateSettingsCore(SpeechSettingsUpdate update)
    {
        var current = SpeechSettingsStore.Read(_settings);
        var next = SpeechSettingsStore.Merge(current, update);
        var oldBinding = OnlineSpeechClient.KeyBinding(current);
        var newBinding = OnlineSpeechClient.KeyBinding(next);
        var currentRevision = SpeechSettingsStore.ReadKeyRevision(_settings);

        string? newKey = null;
        if (update.ApiKey is { Length: > 0 } supplied)
        {
            if (!SpeechValidation.TryNormalizeKey(supplied, out var trimmed))
            {
                throw CollectorException.BadRequest(
                    CollectorTexts.SpeechApiKeyInvalid(), "payload.api_key");
            }

            if (newBinding is null)
            {
                throw CollectorException.BadRequest(
                    CollectorTexts.SpeechApiKeyNeedsTarget(), "payload.api_key");
            }

            newKey = trimmed;
        }

        try
        {
            string? revision = null;
            if (newKey is not null)
            {
                revision = _keys.Stage(newBinding!, newKey, currentRevision);
            }
            else if (update.ApiKey is { Length: 0 } || oldBinding != newBinding)
            {
                revision = string.Empty;
            }

            OnlineSpeechConfig stored;
            try
            {
                stored = SpeechSettingsStore.Write(_settings, next, revision);
            }
            catch
            {
                if (newKey is not null)
                {
                    _keys.DiscardPending(revision!);
                }
                throw;
            }

            if (newKey is not null)
            {
                _keys.PromoteCommitted(revision!);
            }
            else if (revision == string.Empty)
            {
                _keys.RemoveClearedKey();
            }

            var view = View(stored, revision ?? currentRevision);
            _logger().Write(LogLevel.Info, "speech", "speech_settings_updated", new Dictionary<string, object?>
            {
                ["provider"] = SpeechProviderWire.Format(stored.Provider),
                ["host"] = view.TargetHost,
                ["has_key"] = view.HasKey,
            });
            return view;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException
                                       or System.Security.Cryptography.CryptographicException)
        {
            _logger().Write(LogLevel.Error, "speech", "speech_key_write_failed", new Dictionary<string, object?>
            {
                ["error_type"] = ex.GetType().Name,
            });
            throw new CollectorException(ErrorCodes.Internal, CollectorTexts.SpeechApiKeyUnsaved());
        }
    }

    /// <summary>
    /// Speaks one sentence into a file. Throws <see cref="CollectorException"/> with an
    /// <c>ERR_SPEECH_*</c> code on every failure of the service or the request; a good answer this
    /// computer cannot write into <c>tts-cache\</c> is <c>ERR_INTERNAL</c> with <c>reason = CACHE_WRITE</c>.
    /// </summary>
    /// <param name="request">Validated request.</param>
    /// <param name="cancellationToken">The connection's token.</param>
    public async Task<SpeechSynthesis> SynthesizeAsync(SpeechRequest request, CancellationToken cancellationToken)
    {
        ArgumentNullException.ThrowIfNull(request);
        ObjectDisposedException.ThrowIf(_disposed, this);
        if (_client.IsDisabledNow)
        {
            throw Failure(SpeechOutcome.Disabled, null);
        }

        var settings = GetSettings();
        var config = settings.Config;
        var binding = OnlineSpeechClient.KeyBinding(config);
        if (!settings.Configured)
        {
            throw Failure(SpeechOutcome.NotConfigured, null);
        }

        var cacheKey = SpeechCache.KeyFor(config, request.RatePercent, request.Text);
        if (!request.Test && _cache.TryGet(cacheKey) is { } cached)
        {
            return new SpeechSynthesis(cached, true, config.Provider);
        }

        if (Interlocked.Increment(ref _admitted) > MaxQueued + 1)
        {
            Interlocked.Decrement(ref _admitted);
            throw Failure(SpeechOutcome.Timeout, null, reason: "QUEUE_FULL");
        }

        try
        {
            CancellationToken stopping;
            try
            {
                stopping = _stopping.Token;
            }
            catch (ObjectDisposedException)
            {
                // Dispose ran between the entry check and here; the service is stopping and this
                // request is cut short like one already waiting (contracts/error-codes.md: CANCELLED).
                // Not ERR_SPEECH_DISABLED, which names the kill switch (audit 2026-10-03, OE-6a).
                throw Failure(SpeechOutcome.Cancelled, null);
            }

            using var linked = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken, stopping);
            bool entered;
            try
            {
                entered = await _slot.WaitAsync(_client.RequestTimeout, linked.Token).ConfigureAwait(false);
            }
            catch (OperationCanceledException)
            {
                throw Failure(SpeechOutcome.Cancelled, null);
            }

            if (!entered)
            {
                throw Failure(SpeechOutcome.Timeout, null, reason: "QUEUE_WAIT");
            }

            try
            {
                if (!request.Test && _cache.TryGet(cacheKey) is { } filled)
                {
                    return new SpeechSynthesis(filled, true, config.Provider);
                }

                // The key is read at the last moment and only for the binding in force, so a
                // settings change while this sentence waited cannot send a key somewhere else.
                var key = _database.Read(_ => _keys.ReadSelected(binding, SpeechSettingsStore.ReadKeyRevision(_settings)));
                var result = await _client
                    .SynthesizeAsync(config, key, request.Text, request.RatePercent, linked.Token)
                    .ConfigureAwait(false);
                Record(result);
                if (result.Outcome != SpeechOutcome.Ok || result.Audio is null)
                {
                    throw Failure(result.Outcome, result);
                }

                try
                {
                    return new SpeechSynthesis(_cache.Store(cacheKey, result.Audio), false, config.Provider);
                }
                catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
                {
                    _logger().Write(LogLevel.Error, "speech", "speech_cache_write_failed", new Dictionary<string, object?>
                    {
                        ["error_type"] = ex.GetType().Name,
                    });
                    // The service answered with good audio; this computer could not keep it. Not the
                    // service's format, so not ERR_SPEECH_FORMAT (audit 2026-11-20, F-1).
                    throw new CollectorException(
                        ErrorCodes.Internal, CollectorTexts.SpeechFailureOther(),
                        new Dictionary<string, object?> { ["reason"] = "CACHE_WRITE" }, inner: ex);
                }
            }
            finally
            {
                _slot.Release();
            }
        }
        finally
        {
            Interlocked.Decrement(ref _admitted);
        }
    }

    /// <summary>What the diagnostics report may say.</summary>
    public OnlineSpeechDiagnostics Diagnostics()
    {
        var provider = SpeechProviderWire.Format(SpeechSettingsStore.Read(_settings).Provider);
        lock (_gate)
        {
            return new OnlineSpeechDiagnostics(provider, _client.IsDisabledNow, _lastRequestAtUtc, _lastOutcome);
        }
    }

    /// <summary>The error code for an outcome.</summary>
    /// <param name="outcome">Outcome other than Ok.</param>
    public static string ErrorCodeFor(SpeechOutcome outcome) => outcome switch
    {
        SpeechOutcome.Disabled => ErrorCodes.SpeechDisabled,
        SpeechOutcome.NotConfigured => ErrorCodes.SpeechNotConfigured,
        SpeechOutcome.Auth => ErrorCodes.SpeechAuth,
        SpeechOutcome.Quota => ErrorCodes.SpeechQuota,
        SpeechOutcome.Network => ErrorCodes.SpeechNetwork,
        SpeechOutcome.Timeout or SpeechOutcome.Cancelled => ErrorCodes.SpeechTimeout,
        SpeechOutcome.Format => ErrorCodes.SpeechFormat,
        _ => ErrorCodes.Internal,
    };

    /// <inheritdoc />
    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }

        _disposed = true;
        _stopping.Cancel();
        _stopping.Dispose();
    }

    private SpeechSettingsView View(OnlineSpeechConfig config, string? revision) =>
        new(config, _keys.ReadSelected(OnlineSpeechClient.KeyBinding(config), revision) is not null, OnlineSpeechClient.TargetHost(config));

    private void Record(SpeechSynthesisResult result)
    {
        if (result.Host is null)
        {
            // Stopped before anything was sent (the kill switch flipped, or the key went away
            // while the sentence waited): not a request, so neither stamped nor logged as one.
            return;
        }

        var code = result.Outcome == SpeechOutcome.Ok ? "OK" : ErrorCodeFor(result.Outcome);
        lock (_gate)
        {
            _lastRequestAtUtc = _clock.UtcNow;
            _lastOutcome = code;
        }

        // Error code, host and status only: never the address, the body, the headers or the text.
        _logger().Write(
            result.Outcome == SpeechOutcome.Ok ? LogLevel.Info : LogLevel.Warn,
            "speech",
            "speech_request",
            new Dictionary<string, object?>
            {
                ["result"] = code,
                ["host"] = result.Host,
                ["http_status"] = result.HttpStatus,
                ["reason"] = result.Reason,
            });
    }

    private static CollectorException Failure(SpeechOutcome outcome, SpeechSynthesisResult? result, string? reason = null)
    {
        var details = new Dictionary<string, object?>();
        if (result?.HttpStatus is { } status && outcome != SpeechOutcome.Ok)
        {
            details["http_status"] = status;
        }

        if ((reason ?? result?.Reason) is { } token)
        {
            details["reason"] = token;
        }

        if (outcome == SpeechOutcome.Cancelled)
        {
            details["reason"] = "CANCELLED";
        }

        var message = outcome switch
        {
            SpeechOutcome.Disabled => CollectorTexts.SpeechFailureDisabled(),
            SpeechOutcome.NotConfigured => CollectorTexts.SpeechFailureNotConfigured(),
            SpeechOutcome.Auth => CollectorTexts.SpeechFailureAuth(),
            SpeechOutcome.Quota => CollectorTexts.SpeechFailureQuota(),
            SpeechOutcome.Network => CollectorTexts.SpeechFailureNetwork(),
            SpeechOutcome.Timeout when reason is "QUEUE_FULL" or "QUEUE_WAIT" => CollectorTexts.SpeechFailureQueueFull(),
            SpeechOutcome.Timeout => CollectorTexts.SpeechFailureTimeout(),
            SpeechOutcome.Cancelled => CollectorTexts.SpeechFailureCancelled(),
            SpeechOutcome.Format => CollectorTexts.SpeechFailureFormat(),
            _ => CollectorTexts.SpeechFailureOther(),
        };
        // A cancelled sentence is reported as ERR_SPEECH_TIMEOUT, and that code is retryable in the contract.
        return new CollectorException(
            ErrorCodeFor(outcome), message, details.Count == 0 ? null : details,
            retryable: outcome is SpeechOutcome.Network or SpeechOutcome.Timeout or SpeechOutcome.Cancelled or SpeechOutcome.Quota);
    }
}
