using System.Text;
using MentorRecorder.Collector.Speech;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// The audio cache in front of the online speech client (<see cref="SpeechCache"/>): what its key covers, where a file is
/// stored and when it is found, a damaged file, and the trim to its cap, elevated included. Split from
/// <see cref="OnlineSpeechServiceTests"/>, which keeps the service around it.
/// </summary>
public sealed class SpeechCacheTests : IDisposable
{
    private const string Text = "副本结算，距离目标还差 11 次";

    private readonly TempDirectory _root = new("SpeechCache");
    private readonly TestClock _clock = new(new DateTimeOffset(2026, 9, 4, 1, 2, 3, 456, TimeSpan.Zero));
    private readonly string _directory;

    public SpeechCacheTests()
    {
        _directory = _root.Path;
    }

    public void Dispose() => _root.Dispose();

    [Fact]
    public void CacheKeyTracksTheActiveSynthesisTargetAndAudibleInputs()
    {
        var config = SpeechFixtures.Azure();
        var key = SpeechCache.KeyFor(config, 100, Text);
        Assert.Equal(64, key.Length);
        Assert.All(key, ch => Assert.True(char.IsAsciiHexDigitLower(ch)));
        Assert.Equal(key, SpeechCache.KeyFor(SpeechFixtures.Azure(), 100, Text));
        Assert.Equal(key, SpeechCache.KeyFor(config with { OpenAiModel = "unused" }, 100, Text));
        Assert.NotEqual(key, SpeechCache.KeyFor(config with { AzureRegion = "westus" }, 100, Text));
        Assert.NotEqual(key, SpeechCache.KeyFor(config with { Voice = "another-voice" }, 100, Text));
        Assert.NotEqual(key, SpeechCache.KeyFor(config, 101, Text));
        Assert.NotEqual(key, SpeechCache.KeyFor(config, 100, Text + "。"));

        var openAi = SpeechFixtures.OpenAi();
        var openAiKey = SpeechCache.KeyFor(openAi, 100, Text);
        Assert.NotEqual(key, openAiKey);
        Assert.NotEqual(openAiKey, SpeechCache.KeyFor(openAi with { OpenAiModel = "another-model" }, 100, Text));
        Assert.NotEqual(openAiKey, SpeechCache.KeyFor(SpeechFixtures.OpenAi("https://speech.example.com/v2"), 100, Text));
    }

    [Fact]
    public void AStoredFileIsFoundWrittenWholeAndInsideTheCacheFolder()
    {
        var cache = new SpeechCache(_directory, _clock);
        var key = SpeechCache.KeyFor(SpeechFixtures.Azure(), 100, "t");
        Assert.Null(cache.TryGet(key));

        var path = cache.Store(key, WaveFile.Silence());
        Assert.Equal(Path.Combine(_directory, "tts-cache", key + ".wav"), path);
        Assert.Equal(WaveFile.Silence(), File.ReadAllBytes(path));
        Assert.Equal(path, cache.TryGet(key));
        Assert.True(cache.Contains(path));
        Assert.Empty(Directory.GetFiles(cache.Directory, "*.tmp"));

        Assert.False(cache.Contains(Path.Combine(_directory, key + ".wav")));
        Assert.False(cache.Contains(Path.Combine(cache.Directory, "..", key + ".wav")));
        Assert.False(cache.Contains(Path.Combine(cache.Directory, "notes.wav")));
        Assert.False(cache.Contains(Path.Combine(cache.Directory, key + ".exe")));
        Assert.Throws<ArgumentException>(() => cache.PathFor("..\\x"));
        Assert.Throws<ArgumentException>(() => cache.PathFor(key.ToUpperInvariant()));
    }

    [Fact]
    public void ADamagedCachedFileIsAMissAndIsRemoved()
    {
        var cache = new SpeechCache(_directory, _clock);
        var key = SpeechCache.KeyFor(SpeechFixtures.Azure(), 100, "t");
        var path = cache.Store(key, WaveFile.Silence());
        File.WriteAllBytes(path, Encoding.UTF8.GetBytes(new string('x', 100)));

        Assert.Null(cache.TryGet(key));
        Assert.False(File.Exists(path));
    }

    [Theory]
    [InlineData(44, -1)] // header survives, samples are missing
    [InlineData(50, -1)] // partially truncated audio
    [InlineData(60, 16)] // invalid fmt chunk size
    [InlineData(60, 32)] // invalid block alignment
    [InlineData(60, 40)] // incorrect data length
    public void ACorruptCanonicalWaveIsRemovedAndCanBeReplaced(int keepBytes, int corruptOffset)
    {
        var cache = new SpeechCache(_directory, _clock);
        var key = SpeechCache.KeyFor(SpeechFixtures.Azure(), 100, "t");
        var audio = WaveFile.Silence(frames: 8);
        var path = cache.Store(key, audio);
        var damaged = audio[..keepBytes];
        if (corruptOffset >= 0) damaged[corruptOffset] ^= 1;
        File.WriteAllBytes(path, damaged);

        Assert.Null(cache.TryGet(key));
        Assert.False(File.Exists(path));
        cache.Store(key, audio);
        Assert.Equal(path, cache.TryGet(key));
    }

    [Fact]
    public void TheLeastRecentlyUsedFilesGoFirstOnceTheCapIsPassed()
    {
        var clock = _clock;
        var audio = WaveFile.Silence(frames: 478); // 1000 bytes
        Assert.Equal(1000, audio.Length);
        var cache = new SpeechCache(_directory, clock, maxBytes: 2500);
        var first = SpeechCache.KeyFor(SpeechFixtures.Azure(), 100, "1");
        var second = SpeechCache.KeyFor(SpeechFixtures.Azure(), 100, "2");
        var third = SpeechCache.KeyFor(SpeechFixtures.Azure(), 100, "3");

        cache.Store(first, audio);
        clock.UtcNow = clock.UtcNow.AddMinutes(1);
        cache.Store(second, audio);
        clock.UtcNow = clock.UtcNow.AddMinutes(1);
        Assert.NotNull(cache.TryGet(first)); // first is now the most recently used
        clock.UtcNow = clock.UtcNow.AddMinutes(1);
        cache.Store(third, audio);

        Assert.NotNull(cache.TryGet(first));
        Assert.Null(cache.TryGet(second));
        Assert.NotNull(cache.TryGet(third));
        Assert.Equal(2000, cache.SizeBytes());
        Assert.Equal(20L * 1024 * 1024, SpeechCache.DefaultMaxBytes);
    }

    [Fact]
    public void TheFileJustWrittenSurvivesEvenAboveTheCap()
    {
        var cache = new SpeechCache(_directory, _clock, maxBytes: 10);
        var key = SpeechCache.KeyFor(SpeechFixtures.Azure(), 100, "big");
        var path = cache.Store(key, WaveFile.Silence());
        Assert.True(File.Exists(path));
    }

    /// <summary>
    /// Review 2026-12-16, H1, and docs/privacy-boundary.md section 4.4. The data directory is the user's: an ordinary
    /// program can put a junction where <c>tts-cache</c> is into a folder only administrators may change. Elevated, a
    /// plain cache is still written, read and kept to its cap, so the cache of a player who always runs elevated does
    /// not grow without bound; through a junction nothing is written, read, stamped or deleted.
    /// </summary>
    [Fact]
    public void ElevatedAPlainCacheIsKeptToItsCapAndNothingIsDoneThroughAJunction()
    {
        var clock = _clock;
        var audio = WaveFile.Silence(frames: 478); // 1000 bytes
        var keys = Enumerable.Range(1, 4).Select(i => SpeechCache.KeyFor(SpeechFixtures.Azure(), 100, i.ToString())).ToArray();
        using var root = new PinnedDataRoot("SpeechCache");
        var plain = new SpeechCache(root.Path, clock, maxBytes: 1500);
        plain.Store(keys[0], audio);
        clock.UtcNow = clock.UtcNow.AddMinutes(1);
        plain.Store(keys[1], audio);
        Assert.Null(plain.TryGet(keys[0]));
        Assert.NotNull(plain.TryGet(keys[1]));

        // What the protected folder holds: a stale temporary file and a damaged entry under a cache entry's name.
        var stale = Path.Combine(root.Protected, "setup.tmp");
        File.WriteAllText(stale, "not the cache's");
        File.SetLastWriteTimeUtc(stale, clock.UtcNow.UtcDateTime.AddDays(-1));
        File.WriteAllText(Path.Combine(root.Protected, keys[2] + SpeechCache.Extension), "not audio");
        var before = root.ProtectedContents();
        var stamps = Directory.GetFiles(root.Protected).ToDictionary(path => path, File.GetLastWriteTimeUtc);
        var data = Directory.CreateDirectory(root.Combine("linked")).FullName;
        Junction.Create(Path.Combine(data, SpeechCache.FolderName), root.Protected);

        var linked = new SpeechCache(data, clock, maxBytes: 10);
        Assert.Null(linked.TryGet(keys[2]));
        Assert.ThrowsAny<IOException>(() => linked.Store(keys[3], audio));

        Assert.Equal(before, root.ProtectedContents());
        Assert.Equal(stamps, Directory.GetFiles(root.Protected).ToDictionary(path => path, File.GetLastWriteTimeUtc));
    }

    /// <summary>
    /// Review 2026-12-16, CR S3. An elevated trim that has to leave something alone - here the least recently used
    /// entry, which is a second name of a file kept elsewhere - no longer passes over it in silence: the local log says
    /// so once for the cache, not at every store, and the rest of the cache is still trimmed.
    /// </summary>
    [Fact]
    public void ElevatedATrimThatMustLeaveALinkAloneSaysSoOnce()
    {
        var clock = _clock;
        var audio = WaveFile.Silence(frames: 478); // 1000 bytes
        var keys = Enumerable.Range(1, 4).Select(i => SpeechCache.KeyFor(SpeechFixtures.Azure(), 100, i.ToString())).ToArray();
        using var logs = new TempDirectory("SpeechCacheLog");
        using var logger = new Diagnostics.RotatingFileLogger(logs.Path, clock);
        using var root = new PinnedDataRoot("SpeechCache");
        var cache = new SpeechCache(root.Path, clock, maxBytes: 1500, logger: () => logger);
        cache.Store(keys[0], audio);
        var kept = Path.Combine(root.Protected, "kept.wav");
        File.WriteAllBytes(kept, audio);
        File.SetLastWriteTimeUtc(kept, clock.UtcNow.UtcDateTime.AddDays(-1));
        var link = cache.PathFor(keys[1]);
        HardLink.Create(link, kept);
        var before = root.ProtectedContents();

        clock.UtcNow = clock.UtcNow.AddMinutes(1);
        cache.Store(keys[2], audio);
        clock.UtcNow = clock.UtcNow.AddMinutes(1);
        cache.Store(keys[3], audio);

        Assert.True(File.Exists(link));
        Assert.False(File.Exists(cache.PathFor(keys[0])));
        Assert.False(File.Exists(cache.PathFor(keys[2])));
        Assert.Equal(before, root.ProtectedContents());
        Assert.Single(File.ReadAllLines(logger.CurrentPath), line =>
            line.Contains("speech_cache_trim_refused", StringComparison.Ordinal));
    }
}
