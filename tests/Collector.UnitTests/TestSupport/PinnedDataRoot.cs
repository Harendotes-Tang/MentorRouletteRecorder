using System.Security.Principal;
using MentorRecorder.Collector.Storage;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// A data directory pinned as an elevated start pins its own (docs/privacy-boundary.md section 4.4), for a test that is
/// not elevated: <c>&lt;temp&gt;\MentorRecorder</c>, owned by this test user, held, and in force for the calling flow
/// (<see cref="ElevatedDataRoot.Activate"/>) until disposed, so <see cref="DataRootFile"/> works on it link-safely. Beside
/// it, <see cref="Protected"/> stands for a folder only administrators may change: the tests plant junctions and hard
/// links pointing there and check it is left exactly as it was.
/// </summary>
internal sealed class PinnedDataRoot : IDisposable
{
    private readonly TempDirectory _temp;
    private readonly ElevatedDataRoot _root;
    private readonly IDisposable _active;

    public PinnedDataRoot(string name = "PinnedDataRoot")
    {
        _temp = new TempDirectory(name);
        Protected = Directory.CreateDirectory(_temp.Combine("protected")).FullName;
        var path = System.IO.Path.Combine(LongPath(_temp.Path), DatabasePaths.FolderName);
        _root = ElevatedDataRoot.Pin(new ElevatedDataRoot.Request(path, null, null), new[] { path }, Owners);
        _active = ElevatedDataRoot.Activate(_root);
    }

    /// <summary>The accounts an elevated start accepts as the folder's owner, this test user among them.</summary>
    public static IReadOnlyCollection<SecurityIdentifier> Owners { get; } = new[]
    {
        WindowsIdentity.GetCurrent().User!,
        new SecurityIdentifier(WellKnownSidType.BuiltinAdministratorsSid, null),
        new SecurityIdentifier(WellKnownSidType.LocalSystemSid, null),
    };

    /// <summary>The pinned folder.</summary>
    public string Path => _root.RootPath;

    /// <summary>A folder outside it that nothing done in it may change.</summary>
    public string Protected { get; }

    /// <summary>A path inside the pinned folder.</summary>
    /// <param name="parts">Path segments below <see cref="Path"/>.</param>
    public string Combine(params string[] parts) => System.IO.Path.Combine([Path, .. parts]);

    /// <summary>Every file under <see cref="Protected"/> with its bytes, to compare before and after.</summary>
    public IReadOnlyDictionary<string, string> ProtectedContents() =>
        Directory.EnumerateFiles(Protected, "*", SearchOption.AllDirectories).ToDictionary(
            file => System.IO.Path.GetRelativePath(Protected, file),
            file => Convert.ToHexString(File.ReadAllBytes(file)),
            StringComparer.OrdinalIgnoreCase);

    public void Dispose()
    {
        _active.Dispose();
        _root.Dispose();
        _temp.Dispose();
    }

    /// <summary>
    /// The folder as the file system resolves it. A pinned folder must resolve to exactly its own path, and a TEMP
    /// written with short (8.3) names - common for a long account name - would otherwise refuse every pin.
    /// </summary>
    private static string LongPath(string directory)
    {
        using var held = DataRootFile.Hold(System.IO.Path.GetFullPath(directory))
                         ?? throw new InvalidOperationException("the test's temp folder cannot be held: " + directory);
        return DataRootFile.FinalPath(held)
               ?? throw new InvalidOperationException("the test's temp folder has no local path: " + directory);
    }
}
