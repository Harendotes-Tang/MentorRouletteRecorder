using MentorRecorder.Collector.Contracts.Texts;

namespace MentorRecorder.Collector.Storage;

/// <summary>
/// A path an elevated Collector will not use in its data directory (<see cref="ElevatedDataRoot"/>,
/// <see cref="DataRootFile"/>). An <see cref="IOException"/>, so a caller that logs a failed write and carries on does
/// the same with this one; at startup it refuses the start with <see cref="Text"/>.
/// </summary>
internal sealed class UnsafeDataPathException : IOException
{
    /// <summary>A link, a second name, or a folder of another account's where a plain file or folder was expected.</summary>
    /// <param name="location">The entry refused.</param>
    internal UnsafeDataPathException(string location)
        : this(CollectorTexts.StartupElevatedDataDirUnsafe(location), location)
    {
    }

    private UnsafeDataPathException(UserText text, string location)
        : base(text.Chinese)
    {
        Text = text;
        Location = location;
    }

    /// <summary>The sentence a refused start shows.</summary>
    internal UserText Text { get; }

    /// <summary>The entry refused.</summary>
    internal string Location { get; }

    /// <summary>A data directory, database or log folder other than the one an elevated start may use.</summary>
    /// <param name="location">What was named.</param>
    internal static UnsafeDataPathException Elsewhere(string location) =>
        new(CollectorTexts.StartupElevatedDataDirElsewhere(location), location);
}
