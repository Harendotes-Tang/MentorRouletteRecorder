using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Parsing;

namespace MentorRecorder.Collector.Protocol.Pipeline;

/// <summary>In-memory stage projection for one entered run on its game connection.</summary>
internal interface IDutyStage
{
    /// <summary>
    /// Current overlay token. "unknown" whenever the stage of this supported duty cannot be told: before the
    /// first trusted stage, while a newer build is still learning its carriers, after a decode gap and after a
    /// carrier conflict. The field is left out of the snapshot only when no tracker runs at all.
    /// </summary>
    string Phase { get; }

    /// <summary>Consumes one decoded message and reports whether the visible stage changed.</summary>
    bool Observe(DecodedMessage message);

    /// <summary>Only a verified tracker can recover from retained partial history.</summary>
    bool ObserveReplayed(DecodedMessage message) => Observe(message);

    /// <summary>Restores validated shared-staging start metadata, when applicable.</summary>
    void RestoreStartAnchor(DutyStartAnchor anchor) { }
}

/// <summary>A decoded-message gap can hide the objective or damage that disambiguates a stage.</summary>
internal sealed class ContinuousDutyStage(IDutyStage tracker, string connection) : IDutyStage
{
    /// <summary>The contract's token for a supported duty whose stage cannot be told.</summary>
    public const string Unknown = "unknown";

    private long? _decodeErrors;
    private bool _lost;
    public string Phase => _lost ? Unknown : tracker.Phase;

    public bool Observe(DecodedMessage message)
    {
        if (_lost || message.ConnectionKey != connection || message.Direction != MessageDirection.Inbound)
            return false;

        _decodeErrors ??= message.PreviousDecodeErrors;
        if (_decodeErrors == message.PreviousDecodeErrors)
            return tracker.Observe(message);

        _lost = true;
        return tracker.Phase != Unknown;
    }

    public bool ObserveReplayed(DecodedMessage message) => !_lost && tracker.ObserveReplayed(message);

    public void RestoreStartAnchor(DutyStartAnchor anchor)
    {
        if (!_lost) tracker.RestoreStartAnchor(anchor);
    }
}
