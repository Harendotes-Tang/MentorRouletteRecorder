using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Parsing;

namespace MentorRecorder.Collector.Protocol.Pipeline;

/// <summary>In-memory stage projection for one entered run on its game connection.</summary>
internal interface IDutyStage
{
    /// <summary>Current overlay token, or null while calibration is unverified.</summary>
    string? Phase { get; }

    /// <summary>Consumes one decoded message and reports whether the visible stage changed.</summary>
    bool Observe(DecodedMessage message);

    /// <summary>Only a verified tracker can recover from retained partial history.</summary>
    bool ObserveReplayed(DecodedMessage message) => Observe(message);

    /// <summary>Restores validated shared-staging start metadata, when applicable.</summary>
    void RestoreStartAnchor(DutyStartAnchor anchor) { }
}
