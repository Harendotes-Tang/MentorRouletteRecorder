using System.Text.Json.Nodes;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain.Time;

namespace MentorRecorder.Collector.Capture;

/// <summary>Safe failure categories shared by capture sources and the validation diagnostics.</summary>
internal enum CaptureFailureCategory
{
    MonitorFault,
    GameExecutableMissing,
    GameExecutableLoad,
    OodleSignatureMismatch,
    NetworkDataUnavailable,
    PcapError,
    PcapOpen,
    NpcapRead,
    OwnershipDecode,
    IngressCapacity,
    MonitorStart,
    IdentityKey,
    TraceWrite,
    ValidationFault,
    Cleanup,

    /// <summary>Elevated, the game executable is not one a shipped profile records (<see cref="ElevatedOodleGate"/>).</summary>
    ElevatedExecutableUnrecognised,

    /// <summary>Elevated, the protected folder the executable is copied into cannot be trusted (<see cref="ElevatedOodleArea"/>).</summary>
    ElevatedFolderUnsafe,

    /// <summary>
    /// Elevated, the game executable or its protected copy could not be read just now: held open for writing, or in use
    /// by another elevated start (<see cref="ElevatedOodleGate.UnreadableExecutable"/>).
    /// </summary>
    ElevatedExecutableUnreadable,
}

/// <summary>Stage of the validation round when the failure first occurred.</summary>
internal enum CaptureValidationStage { Waiting, Starting, Recording, Finalizing }

/// <summary>The first failure in the most recent failed validation round.</summary>
internal sealed record CaptureValidationFailure(
    CaptureFailureCategory Category, CaptureValidationStage Stage, DateTimeOffset AtUtc)
{
    /// <summary>
    /// What the player can do about this failure, when the category says more than the
    /// general sentence; null keeps <c>capture.validation.failed</c>. Every sentence says the
    /// round read nothing, so it is given only for a failure before recording began: a round
    /// that recorded for a while and then lost its adapter has a usable file.
    /// </summary>
    internal UserText? Advice => Stage is CaptureValidationStage.Recording or CaptureValidationStage.Finalizing
        ? null
        : Category switch
    {
        CaptureFailureCategory.PcapOpen or CaptureFailureCategory.PcapError or CaptureFailureCategory.NpcapRead
            => CollectorTexts.CaptureValidationFailedNpcap(),
        CaptureFailureCategory.OodleSignatureMismatch => CollectorTexts.CaptureValidationFailedGameDataFormat(),
        CaptureFailureCategory.GameExecutableMissing or CaptureFailureCategory.GameExecutableLoad
            => CollectorTexts.CaptureValidationFailedGameExecutable(),
        CaptureFailureCategory.NetworkDataUnavailable => CollectorTexts.CaptureValidationFailedNetworkData(),
        CaptureFailureCategory.ElevatedExecutableUnrecognised => CollectorTexts.CaptureOodleElevatedExecutableUnrecognised(),
        CaptureFailureCategory.ElevatedFolderUnsafe => CollectorTexts.CaptureOodleElevatedFolderUnsafe(),
        CaptureFailureCategory.ElevatedExecutableUnreadable => CollectorTexts.CaptureOodleElevatedExecutableUnreadable(),
        _ => null,
    };

    internal JsonObject ToJson() => new()
    {
        ["category"] = Category.ToString(),
        ["stage"] = Stage.ToString(),
        ["at_utc"] = UtcTimestamp.ToText(AtUtc),
    };
}
