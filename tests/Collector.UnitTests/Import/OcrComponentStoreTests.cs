using System.IO.Compression;
using System.Security.Cryptography;
using System.Text.Json;
using MentorRecorder.Collector.Import;

namespace MentorRecorder.Collector.UnitTests;

public sealed class OcrComponentStoreTests : IDisposable
{
    private static readonly Dictionary<string, byte[]> Payload = new()
    {
        ["local-ai-ocr.exe"] = "worker"u8.ToArray(),
        ["models/engine.onnx"] = "model"u8.ToArray(),
        ["licenses/text.txt"] = "license"u8.ToArray(),
        ["_internal/package/empty"] = [],
    };
    private static readonly byte[] Manifest = JsonSerializer.SerializeToUtf8Bytes(new
    {
        files = Payload.Select(pair => new
        {
            path = pair.Key,
            bytes = pair.Value.Length,
            sha256 = Convert.ToHexString(SHA256.HashData(pair.Value)),
        }),
    });
    private readonly TempDirectory _root = new("OCR", strict: true);
    private string App => _root.Combine("app");
    private string Data => _root.Combine("data");
    private OcrComponentStore Store => new(App, Data, Manifest);

    public void Dispose() => _root.Dispose();

    private string CreateArchive(string? fault = null)
    {
        var path = _root.Combine(Guid.NewGuid() + ".zip");
        using var archive = ZipFile.Open(path, ZipArchiveMode.Create);
        foreach (var (name, bytes) in Payload)
        {
            if (name == "models/engine.onnx")
            {
                if (fault == "missing")
                {
                    continue;
                }
                var entry = archive.CreateEntry(fault switch
                {
                    "duplicate" => "ocr/local-ai-ocr.exe",
                    "case" => "ocr/models/ENGINE.onnx",
                    "traversal" => "ocr/../other",
                    "backslash" => @"ocr\models\engine.onnx",
                    _ => "ocr/" + name,
                });
                if (fault == "unix-link")
                {
                    entry.ExternalAttributes = unchecked((int)0xa0000000);
                }
                if (fault == "reparse")
                {
                    entry.ExternalAttributes = (int)FileAttributes.ReparsePoint;
                }
                using var target = entry.Open();
                target.Write(fault switch
                {
                    "damaged" => "wrong"u8.ToArray(),
                    "oversized" => new byte[1024 * 1024],
                    _ => bytes,
                });
            }
            else
            {
                using var target = archive.CreateEntry("ocr/" + name).Open();
                target.Write(bytes);
            }
        }
        if (fault == "extra")
        {
            archive.CreateEntry("ocr/injected.dll");
        }
        using var manifest = archive.CreateEntry("ocr/OCR-DEPENDENCIES.json").Open();
        manifest.Write(fault == "manifest" ? new byte[Manifest.Length] : Manifest);
        return path;
    }

    [Fact]
    public void ProbeIsReadOnlyAndAnUpgradeReusesOnlyACompleteLegacyInventory()
    {
        Assert.Null(Store.Probe(default));
        Assert.False(Directory.Exists(Data));
        ZipFile.ExtractToDirectory(CreateArchive(), App);
        Assert.Equal(App, Store.Probe(default));
        Assert.False(Directory.Exists(Data));

        // The actual verification command trusts only the application's embedded inventory.
        Assert.False(OcrComponentStore.VerifyDirectory(Path.Combine(App, "ocr"), default));
        File.WriteAllText(Path.Combine(App, "ocr", "unexpected.dll"), "extra");
        Assert.Null(Store.Probe(default));
        var installed = Store.Install(CreateArchive(), default);
        Assert.Equal(installed, Store.Probe(default));
        Assert.True(File.Exists(Path.Combine(App, "ocr", "unexpected.dll")));
    }

    [Fact]
    public void DeepLocalCachePathsSurviveExtractionAndHandleVerification()
    {
        var data = Path.Combine(Data, new string('a', 100), new string('b', 100));
        var store = new OcrComponentStore(App, data, Manifest);
        var root = store.Install(CreateArchive(), default);
        Assert.True(Path.Combine(root, "ocr", "models", "engine.onnx").Length > 260);
        Assert.Equal(root, store.Probe(default));
    }

    [Fact]
    public void RechecksTheCacheAndRepairsOnlyTheDamagedComponent()
    {
        var zip = CreateArchive();
        var root = Store.Install(zip, default);
        Assert.Equal(root, Store.Probe(default));
        var worker = Path.Combine(root, "ocr", "local-ai-ocr.exe");
        File.WriteAllBytes(worker, "broken"u8.ToArray());
        Assert.Null(Store.Probe(default));
        var userStore = Directory.CreateDirectory(Path.Combine(Data, "ocr-models"));
        var active = Path.Combine(userStore.FullName, "active.json");
        File.WriteAllText(active, "user");
        Assert.Equal(root, Store.Install(zip, default));
        Assert.Equal(root, Store.Probe(default));
        Assert.Equal(Payload["local-ai-ocr.exe"], File.ReadAllBytes(worker));
        Assert.Equal("user", File.ReadAllText(active));
        Assert.Single(Directory.GetFileSystemEntries(root));
        File.Delete(Path.Combine(root, "ocr", "licenses", "text.txt"));
        Assert.Null(Store.Probe(default));
    }

    [Theory]
    [InlineData("damaged")]
    [InlineData("manifest")]
    [InlineData("oversized")]
    [InlineData("traversal")]
    [InlineData("backslash")]
    [InlineData("duplicate")]
    [InlineData("case")]
    [InlineData("missing")]
    [InlineData("extra")]
    [InlineData("unix-link")]
    [InlineData("reparse")]
    public void InvalidArchiveCannotReplaceAGoodComponentOrLeavePartialContent(string fault)
    {
        var root = Store.Install(CreateArchive(), default);
        var invalid = CreateArchive(fault);
        Assert.Throws<InvalidDataException>(() => Store.Install(invalid, default));
        Assert.Equal(root, Store.Probe(default));
        Assert.Single(Directory.GetFileSystemEntries(root));
        Assert.True(File.Exists(invalid));
    }

    [Fact]
    public void CancellationAndConcurrentInstallationKeepAnExistingDeployment()
    {
        var zip = CreateArchive();
        var root = Store.Install(zip, default);
        var cancelled = new CancellationToken(canceled: true);
        Assert.Throws<OperationCanceledException>(() => Store.Probe(cancelled));
        Assert.Throws<OperationCanceledException>(() => Store.Install(zip, cancelled));
        using (File.Create(Path.Combine(root, ".install.lock")))
        {
            Assert.Throws<IOException>(() => Store.Install(zip, default));
        }
        Assert.Equal(root, Store.Probe(default));
    }

    [Fact]
    public void InterruptedRepairRestoresVerifiedStagingInsteadOfTheDamagedPreviousCopy()
    {
        var root = Store.Install(CreateArchive(), default);
        var staging = Path.Combine(root, ".install-" + Guid.NewGuid().ToString("N"));
        var damaged = Directory.CreateDirectory(staging + ".old");
        File.WriteAllText(Path.Combine(damaged.FullName, "partial"), "broken");
        Directory.Move(Path.Combine(root, "ocr"), staging);
        Assert.Equal(root, Store.Probe(default));
        Assert.False(Directory.Exists(staging));
        Assert.False(Directory.Exists(damaged.FullName));
        Assert.Equal(root, Store.Probe(default));
    }

    [Fact]
    public void ProbeRecoversAnInterruptedRenameAndSweepsOnlyOrphansAfterLeaseRelease()
    {
        var root = Store.Install(CreateArchive(), default);
        var staging = Path.Combine(root, ".install-" + Guid.NewGuid().ToString("N"));
        var other = staging + ".user";
        Directory.CreateDirectory(other);
        Directory.CreateDirectory(staging);
        File.WriteAllText(Path.Combine(staging, "partial"), "interrupted");
        Directory.Move(Path.Combine(root, "ocr"), staging + ".old");
        var lease = Path.Combine(root, ".install.lock");
        using (File.Create(lease))
        {
            Assert.Null(Store.Probe(default));
            Assert.True(Directory.Exists(staging));
        }
        File.Delete(lease);
        Assert.Equal(root, Store.Probe(default));
        Assert.False(Directory.Exists(staging));
        Assert.False(Directory.Exists(staging + ".old"));
        Assert.True(Directory.Exists(other));
    }

    [Fact]
    public void InstallSweepsAbandonedBackupButSkipsAJunctionAndRetainsCurrentRuntime()
    {
        var zip = CreateArchive();
        var root = Store.Install(zip, default);
        var link = Path.Combine(root, ".install-" + Guid.NewGuid().ToString("N"));
        var outside = Directory.CreateDirectory(_root.Combine("outside")).FullName;
        var marker = Path.Combine(outside, "other");
        File.WriteAllText(marker, "untouched");
        Directory.CreateDirectory(link + ".old");
        Junction.Create(link, outside);
        try
        {
            Assert.Equal(root, Store.Install(zip, default));
            Assert.False(Directory.Exists(link + ".old"));
            Assert.True(Directory.Exists(link));
            Assert.True(File.Exists(marker));
            Assert.Equal(root, Store.Probe(default));
        }
        finally
        {
            Directory.Delete(link);
        }
    }

    [Theory]
    [InlineData("relative.zip")]
    [InlineData(@"\\server\share\ocr.zip")]
    [InlineData(@"\\?\C:\ocr.zip")]
    [InlineData(@"C:\file:ocr.zip")]
    public void RefusesNonlocalOrAmbiguousInputsBeforeCreatingCache(string path)
    {
        Assert.Throws<InvalidDataException>(() => Store.Install(path, default));
        Assert.False(Directory.Exists(Data));
    }

    [Fact]
    public void DoesNotFollowAJunctionWhileOpeningTheOfflineArchiveOrCreatingCache()
    {
        var zip = CreateArchive();
        var outside = _root.Combine("outside");
        Directory.CreateDirectory(outside);
        File.Move(zip, Path.Combine(outside, "component.zip"));
        Junction.Create(Data, outside);
        try
        {
            Assert.Throws<IOException>(() => OcrComponentStore.PrepareCache(Data));
            Assert.Throws<IOException>(() => Store.Install(Path.Combine(Data, "component.zip"), default));
            Assert.Single(Directory.GetFileSystemEntries(outside));
        }
        finally
        {
            // Unlink the junction itself before strict recursive cleanup of the test root.
            Directory.Delete(Data);
        }
    }

    [Fact]
    public void RejectsLinkedFilesAndRedirectedModelDirectoriesEvenWithMatchingContents()
    {
        ZipFile.ExtractToDirectory(CreateArchive(), App);
        var worker = Path.Combine(App, "ocr", "local-ai-ocr.exe");
        var alternate = _root.Combine("alias.exe");
        HardLink.Create(alternate, worker);
        Assert.Null(Store.Probe(default));
        File.Delete(alternate);
        Assert.Equal(App, Store.Probe(default));
        var models = Path.Combine(App, "ocr", "models");
        var other = _root.Combine("outside");
        Directory.Move(models, other);
        Junction.Create(models, other);
        try
        {
            Assert.Null(Store.Probe(default));
        }
        finally
        {
            Directory.Delete(models);
        }
    }
}
