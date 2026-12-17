using System.Diagnostics;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// A directory junction, which needs no elevation (a symbolic link does), for the tests that show a link is refused:
/// the 下载并安装 tests, ElevatedOodleGateTests and the elevated data directory's (<see cref="PinnedDataRoot"/>).
/// <c>mklink</c> is a <c>cmd</c> built-in; the link is awaited by
/// looking for it rather than by waiting on the process, whose members that open a handle are off limits outside a
/// short allowed list (static rule INJ-009).
/// </summary>
internal static class Junction
{
    public static async Task CreateAsync(string link, string target)
    {
        FileSystemLinks.Mklink("/J", link, target);
        await Poll.UntilAsync(() => IsJunction(link), "mklink /J must create the junction");
    }

    /// <summary>The same, for a caller that runs synchronously (a download seam on its own task, a plain fact).</summary>
    public static void Create(string link, string target)
    {
        FileSystemLinks.Mklink("/J", link, target);
        Poll.Until(() => IsJunction(link), "mklink /J must create the junction", FileSystemLinks.Patience);
    }

    private static bool IsJunction(string link) =>
        Directory.Exists(link) && File.GetAttributes(link).HasFlag(FileAttributes.ReparsePoint);
}

/// <summary>A hard link, which needs no elevation either: a second name for the same file, made by <c>mklink /H</c>.</summary>
internal static class HardLink
{
    public static async Task CreateAsync(string link, string target)
    {
        FileSystemLinks.Mklink("/H", link, target);
        await Poll.UntilAsync(() => File.Exists(link), "mklink /H must create the hard link");
    }

    /// <summary>The same, for a caller that runs synchronously.</summary>
    public static void Create(string link, string target)
    {
        FileSystemLinks.Mklink("/H", link, target);
        Poll.Until(() => File.Exists(link), "mklink /H must create the hard link", FileSystemLinks.Patience);
    }
}

/// <summary>Starts <c>mklink</c> without waiting on it; <see cref="Junction"/> and <see cref="HardLink"/> look for the result.</summary>
internal static class FileSystemLinks
{
    /// <summary>How long a link may take to appear.</summary>
    internal static readonly TimeSpan Patience = TimeSpan.FromSeconds(10);

    internal static void Mklink(string kind, string link, string target)
    {
        var start = new ProcessStartInfo("cmd.exe") { UseShellExecute = false, CreateNoWindow = true };
        foreach (var argument in new[] { "/c", "mklink", kind, link, target })
        {
            start.ArgumentList.Add(argument);
        }

        using (Process.Start(start))
        {
        }
    }
}
