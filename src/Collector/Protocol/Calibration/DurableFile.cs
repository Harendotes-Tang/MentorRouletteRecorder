using System.Text;
using MentorRecorder.Collector.Storage;

namespace MentorRecorder.Collector.Protocol.Calibration;

/// <summary>
/// Writes the temporary file a caller is about to rename over the file it replaces. NTFS journals the rename, not the
/// data, so the bytes go to the disk before the rename: a power cut after it must not leave an empty file where the
/// previous one was (what <see cref="LocalProfileWriter"/> first did for a confirmed profile; review 2026-12-16 found the
/// evidence, shared-profile and shared-calibration store writes renamed without it). Created through
/// <see cref="DataRootFile"/>, as every writer here renames and removes it: elevated, never through a link in the data
/// directory (docs/privacy-boundary.md §4.4).
/// </summary>
internal static class DurableFile
{
    private static readonly UTF8Encoding Utf8 = new(encoderShouldEmitUTF8Identifier: false);

    /// <summary>Creates <paramref name="path"/>, which must not exist yet, writes the bytes and flushes them to the disk.</summary>
    /// <param name="path">A temporary path of the caller's own, in the directory of the file it will replace.</param>
    /// <param name="bytes">The whole content.</param>
    internal static void WriteNew(string path, ReadOnlySpan<byte> bytes)
    {
        using var stream = DataRootFile.Open(path, FileMode.CreateNew, FileAccess.Write, FileShare.None);
        stream.Write(bytes);
        stream.Flush(flushToDisk: true);
    }

    /// <summary><see cref="WriteNew(string, ReadOnlySpan{byte})"/> for UTF-8 text without a byte order mark.</summary>
    /// <param name="path">A temporary path of the caller's own, in the directory of the file it will replace.</param>
    /// <param name="text">The whole content.</param>
    internal static void WriteNew(string path, string text) => WriteNew(path, Utf8.GetBytes(text));
}
