using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using MentorRecorder.Collector.Community;
using MentorRecorder.Collector.Contracts.Errors;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Protocol.Sharing;
using MentorRecorder.Collector.Storage.Repositories;
using Microsoft.Data.Sqlite;

namespace MentorRecorder.Collector.Reference;

/// <summary>按区服查询和更新导随名单。名单仅供查看，不能作为导随识别、补录或历史查询的依据。</summary>
internal sealed class MentorPoolService : IDisposable
{
    internal delegate Task<byte[]?> Fetcher(Region region, Func<byte[], bool> accept,
        CancellationToken token, CommunityHttp.StartPublicationRequest startRequest);

    internal const int MaxBytes = 256 * 1024;
    private const string ConsentKey = "mentor_pool.online_enabled";
    private readonly SettingsRepository _settings;
    private readonly IClock _clock;
    private readonly Fetcher _fetch;
    private readonly Func<bool> _blocked;
    private readonly object _gate = new();
    private readonly Dictionary<Region, Entry> _entries = new();
    private bool? _enabled;
    private bool _disposed;

    private sealed record Table(long Generation, string GameVersion, JsonArray Duties);
    private sealed record Attempt(string? Build, DateTimeOffset At, long Generation)
    {
        internal bool Success => Generation > 0;
    }
    private sealed class Refresh(string? build)
    {
        internal readonly string? Build = build;
        internal readonly CancellationTokenSource Stop = new();
        internal Task Cancellation = Task.CompletedTask;
    }

    private sealed class Entry(Region region)
    {
        internal readonly Region Region = region;
        internal readonly string CacheKey = $"mentor_pool.cache.{EnumWire<Region>.Format(region)}";
        internal readonly string AttemptKey = $"mentor_pool.attempt.{EnumWire<Region>.Format(region)}";
        internal Table? Current;
        internal bool Cached;
        internal Attempt? Last;
        internal string? Build;
        internal Refresh? Active;
        internal Task Pending = Task.CompletedTask;
    }

    internal MentorPoolService(SettingsRepository settings, IClock clock, Fetcher? fetch = null,
        Func<Region, byte[]?>? bundle = null, Func<bool>? killSwitch = null)
    {
        _settings = settings;
        _clock = clock;
        _fetch = fetch ?? CommunityHttp.GetMentorPoolAsync;
        _blocked = killSwitch ?? KillSwitchSet;
        _enabled = settings.GetSetting(ConsentKey) switch { "true" => true, "false" => false, _ => null };
        bundle ??= ReadBundle;
        foreach (var region in new[] { Region.Cn, Region.Tc, Region.Global })
        {
            var entry = new Entry(region) { Current = ReadTable(bundle(region), region) };
            if (settings.GetSetting(entry.CacheKey) is { Length: <= MaxBytes } raw &&
                ReadTable(Encoding.UTF8.GetBytes(raw), region, entry.Current) is { } cached &&
                cached.Generation > (entry.Current?.Generation ?? 0))
            {
                entry.Current = cached;
                entry.Cached = true;
            }
            if (settings.GetSetting(entry.AttemptKey) is { Length: <= 1024 } attempt)
            {
                try { entry.Last = JsonSerializer.Deserialize<Attempt>(attempt); }
                catch (JsonException) { /* 损坏的检查时间不能阻止下一次检查。 */ }
            }
            // 检查时间可能仍然完好，但上次下载的表已损坏或被更新的随包表取代。
            if (entry.Last?.Success == true && entry.Last.Generation != entry.Current?.Generation)
                entry.Last = null;
            entry.Build = entry.Last?.Build;
            _entries.Add(region, entry);
        }
    }

    internal static bool KillSwitchSet() =>
        SharedCalibrationClient.IsDisabled(Environment.GetEnvironmentVariable("MR_DISABLE_MENTOR_POOL"));

    private static byte[]? ReadBundle(Region region)
    {
        var name = EnumWire<Region>.Format(region).ToLowerInvariant();
        using var stream = typeof(MentorPoolService).Assembly.GetManifestResourceStream(
            $"MentorRecorder.Collector.Data.MentorPool.{name}.json");
        if (stream is null) return null;
        using var bytes = new MemoryStream();
        stream.CopyTo(bytes);
        return bytes.ToArray();
    }

    // 内嵌、缓存、两条网络路径使用相同的校验。相同发布序号不得悄悄改变名单。
    private static Table? ReadTable(byte[]? bytes, Region region, Table? previous = null)
    {
        if (bytes is not { Length: > 0 and <= MaxBytes }) return null;
        try
        {
            var data = CommunityContent.ParseObject(bytes);
            var generation = CommunityContent.Integer64(data, "generation");
            var version = CommunityContent.String(data, "game_version", 128);
            if (data.Count != 6 || CommunityContent.Integer(data, "schema_version") != 1 ||
                CommunityContent.String(data, "region", 6) != EnumWire<Region>.Format(region) ||
                generation is < 1 or > 253402300799 || string.IsNullOrWhiteSpace(version) ||
                data["provenance"] is not JsonObject ||
                data["duties"] is not JsonArray { Count: >= 1 and <= 1500 } duties)
                return null;
            int last = 0;
            foreach (var duty in duties)
            {
                if (duty is not JsonObject { Count: 2 } row ||
                    string.IsNullOrWhiteSpace(CommunityContent.String(row, "name", 160)))
                    return null;
                var id = CommunityContent.Integer(row, "content_id");
                if (id <= last) return null;
                last = id;
            }
            if (previous is not null && generation <= previous.Generation)
                return generation == previous.Generation && version == previous.GameVersion &&
                    JsonNode.DeepEquals(duties, previous.Duties) ? previous : null;
            return new Table(generation, version, duties);
        }
        catch (Exception error) when (error is JsonException or FormatException)
        {
            return null;
        }
    }

    /// <summary>沿用 GetStatus 的本机版本读数，不等待数据库、下载或其他管道的授权变更。</summary>
    internal void Observe(Region region, string? gameBuild)
    {
        if (!_entries.TryGetValue(region, out var entry) || !Monitor.TryEnter(_gate)) return;
        try
        {
            if (!string.IsNullOrWhiteSpace(gameBuild)) entry.Build = gameBuild;
            Schedule(entry, force: false);
        }
        finally { Monitor.Exit(_gate); }
    }

    internal Task Pending(Region region)
    {
        lock (_gate) return _entries[region].Pending;
    }

    // 只有更改同意状态或保存结果时需要数据库。始终先取得数据库锁，再取服务锁。
    internal JsonObject Handle(Region region, string action)
    {
        var entry = _entries[region];
        if (action is "enable" or "disable")
        {
            // 长批次占用数据库时，先返回可重试的忙错误，避免桌面超时后才写入授权。
            // 进入 Read 后，SetSetting 在同一线程重入数据库锁，不会在变更中途被拒绝。
            using var bounded = _settings.Database.BoundGateWaits();
            return _settings.Database.Read(_ =>
            {
                lock (_gate)
                {
                    ObjectDisposedException.ThrowIf(_disposed, this);
                    if (action == "disable" || !_blocked())
                    {
                        bool enable = action == "enable";
                        _settings.SetSetting(ConsentKey, enable ? "true" : "false");
                        _enabled = enable;
                        if (enable) Schedule(entry, force: true);
                        else CancelAll();
                    }
                    return Response(entry);
                }
            });
        }
        lock (_gate)
        {
            ObjectDisposedException.ThrowIf(_disposed, this);
            Schedule(entry, force: action == "refresh");
            return Response(entry, refused: action == "refresh" && _enabled != true);
        }
    }

    private JsonObject Response(Entry entry, bool refused = false) => new()
    {
        ["region"] = EnumWire<Region>.Format(entry.Region),
        ["consent"] = _enabled switch { true => "enabled", false => "disabled", _ => "ask" },
        ["status"] = refused || _blocked() ? "blocked" : _enabled != true ? "idle" :
            entry.Active is not null ? "refreshing" : entry.Last?.Success switch
            {
                true => "ready", false => "failed", _ => "idle",
            },
        ["source"] = entry.Cached ? "cache" : entry.Current is null ? "none" : "bundled",
        ["game_version"] = entry.Current?.GameVersion ?? "",
        ["generation"] = entry.Current?.Generation ?? 0,
        ["duties"] = entry.Current?.Duties.DeepClone() ?? new JsonArray(),
    };

    private void Schedule(Entry entry, bool force)
    {
        if (_disposed || _enabled != true || _blocked() || entry.Active is not null) return;
        if (!force && entry.Last is { } last && last.Build == entry.Build)
        {
            var age = _clock.UtcNow - last.At;
            if (age >= TimeSpan.Zero && age < (last.Success ? TimeSpan.FromHours(24) : TimeSpan.FromMinutes(30)))
                return;
        }
        var refresh = entry.Active = new Refresh(entry.Build);
        var previous = entry.Current;
        entry.Pending = Task.Run(() => RefreshAsync(entry, refresh, previous));
    }

    private async Task RefreshAsync(Entry entry, Refresh refresh, Table? previous)
    {
        using var stop = refresh.Stop;
        var token = stop.Token;
        bool Allowed() => entry.Active == refresh && !_disposed && _enabled == true && !_blocked();
        Task<byte[]?> Start(Func<Task<byte[]?>> send)
        {
            lock (_gate)
            {
                // 镜像可能晚于主站启动，逐次检查当前授权和请求身份。
                if (!Allowed()) throw new OperationCanceledException(token);
                return send();
            }
        }

        try
        {
            if (token.IsCancellationRequested) return;
            byte[]? bytes = null;
            try
            {
                bytes = await _fetch(entry.Region, body => ReadTable(body, entry.Region, previous) is not null,
                    token, Start).ConfigureAwait(false);
            }
            catch (Exception error) when (error is IOException or HttpRequestException or OperationCanceledException or FormatException)
            {
                // 未部署、网络错误和损坏的文件都保留上一次有效名单。
            }
            if (token.IsCancellationRequested) return;
            var candidate = ReadTable(bytes, entry.Region, previous);
            _settings.Database.Read(_ =>
            {
                lock (_gate)
                {
                    if (!Allowed()) return false;
                    var attempt = new Attempt(refresh.Build, _clock.UtcNow, candidate?.Generation ?? 0);
                    var replace = candidate is not null && candidate != previous;
                    _settings.Database.RunInTransaction(tx =>
                    {
                        _settings.WriteSetting(entry.AttemptKey, JsonSerializer.Serialize(attempt), tx);
                        if (replace) _settings.WriteSetting(entry.CacheKey, Encoding.UTF8.GetString(bytes!), tx);
                    });
                    if (replace)
                    {
                        entry.Current = candidate;
                        entry.Cached = true;
                    }
                    entry.Last = attempt;
                    return true;
                }
            }, token);
        }
        catch (Exception error) when (error is SqliteException or CollectorException or InvalidOperationException or OperationCanceledException)
        {
            lock (_gate)
                if (Allowed()) entry.Last = new Attempt(refresh.Build, _clock.UtcNow, 0);
        }
        finally
        {
            lock (_gate)
                if (entry.Active == refresh) entry.Active = null;
            await refresh.Cancellation.ConfigureAwait(false);
        }
    }

    private void CancelAll()
    {
        foreach (var entry in _entries.Values)
        {
            if (entry.Active is not { } active) continue;
            entry.Active = null;
            active.Cancellation = active.Stop.CancelAsync();
        }
    }

    public void Dispose()
    {
        lock (_gate)
        {
            _disposed = true;
            CancelAll();
        }
    }
}
