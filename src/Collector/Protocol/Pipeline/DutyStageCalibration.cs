using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Parsing;
using MentorRecorder.Collector.Protocol.Profiles;

namespace MentorRecorder.Collector.Protocol.Pipeline;

/// <summary>Known encounter-body rules. Only the carrier numbers may be learned.</summary>
internal sealed record DutyStageRecipe(int Territory, ushort Director, bool UsesCombat)
{
    public static DutyStageRecipe Holminster { get; } = new(HolminsterDutyStage.Territory, HolminsterDutyStage.Director, false);
    public static DutyStageRecipe Keeper { get; } = new(KeeperOfLakeDutyStage.Territory, KeeperOfLakeDutyStage.DirectorNumber, true);

    public static DutyStageRecipe? For(MentorRun run) =>
        HolminsterDutyStage.MatchesDuty(run) ? Holminster : KeeperOfLakeDutyStage.MatchesDuty(run) ? Keeper : null;

    public IDutyStage CreateTracker(string connection)
    {
        if (UsesCombat)
            return new KeeperOfLakeDutyStage(connection);

        var tracker = new HolminsterDutyStage();
        tracker.Reset(connection);
        return tracker;
    }

    public bool AllowsOriginalCarriers(ProtocolProfile profile) =>
        UsesCombat ? KeeperOfLakeDutyStage.AllowsOriginalCarriers(profile) : !profile.IsObfuscated(HolminsterDutyStage.Opcode);

    // Roles use the original validated carrier numbers so both trackers can consume normalized messages.
    public ushort FindRole(DecodedMessage message)
    {
        var body = message.Payload.Span;
        if (DutyClearSignal.HasDirector(body, Director))
            return HolminsterDutyStage.Opcode;

        if (!UsesCombat)
            return 0;

        if (KeeperOfLakeDutyStage.TryReadArena(body, out _, out _))
            return KeeperOfLakeDutyStage.SystemLogOpcode;

        if (CnDutyCombatPackets.IsNpc(message.SourceActor))
            return CnDutyCombatPackets.IsDefeatBody(body) ? CnDutyCombatPackets.ActorControl : (ushort)0;

        return message.SourceActor == 0 ? (ushort)0 : CnDutyCombatPackets.FindDamageCarrier(body);
    }

    public bool IsCompleteBinding(IReadOnlyDictionary<ushort, ushort> carriers)
    {
        if (!carriers.ContainsKey(HolminsterDutyStage.Opcode) ||
            carriers.Values.Any(opcode => opcode == 0) || carriers.Values.Distinct().Count() != carriers.Count)
            return false;

        if (!UsesCombat)
            return carriers.Count == 1;

        return carriers.ContainsKey(KeeperOfLakeDutyStage.SystemLogOpcode) &&
            carriers.ContainsKey(CnDutyCombatPackets.ActorControl) &&
            carriers.Keys.Any(CnDutyCombatPackets.IsActionCarrier) &&
            carriers.Keys.All(role => role is HolminsterDutyStage.Opcode or KeeperOfLakeDutyStage.SystemLogOpcode
                or CnDutyCombatPackets.ActorControl || CnDutyCombatPackets.IsActionCarrier(role));
    }
}

/// <summary>
/// Learns candidate carriers on one complete, freshly entered run. The normal tracker verifies
/// their full sequence in memory. The learner never supplies an overlay phase.
/// </summary>
internal sealed class DutyStageCalibration(DutyStageRecipe recipe, string connection, ProtocolProfile profile) : IDutyStage
{
    private static readonly string[] OrderedStages = ["trash1", "boss1", "trash2", "boss2", "trash3", "boss3"];

    private readonly IDutyStage _tracker = recipe.CreateTracker(connection);
    private readonly Dictionary<ushort, ushort> _carriers = new();
    private int _count;
    private bool _invalid;
    private long _lastEpoch;
    private TimeSpan _lastMono;
    private long? _decodeErrors;

    public string? Phase => null;
    public DutyStageRecipe Recipe => recipe;

    public bool ObserveReplayed(DecodedMessage message) => false;

    public bool Observe(DecodedMessage message)
    {
        if (_invalid || message.ConnectionKey != connection || message.Direction != MessageDirection.Inbound)
            return false;

        _decodeErrors ??= message.PreviousDecodeErrors;
        if (_decodeErrors != message.PreviousDecodeErrors)
        {
            _invalid = true;
            return false;
        }

        if (!IsGameMessage(message))
            return false;

        if (message.Epoch < _lastEpoch || message.Mono < _lastMono)
        {
            _invalid = true;
            return false;
        }

        _lastEpoch = message.Epoch;
        _lastMono = message.Mono;
        var role = recipe.FindRole(message);
        if (_count == 0)
        {
            // The exact known director header plus a genuine commencement anchors this proof.
            if (role != HolminsterDutyStage.Opcode ||
                !DutyStartSignal.TryMatch(message, out var kind, out _))
                return false;

            if (kind != DutyStartSignalKind.Commenced)
            {
                _invalid = true;
                return false;
            }
        }

        if (role != 0 && !Bind(role, message.Opcode))
        {
            _invalid = true;
            return false;
        }

        if (ObserveCarrier(_tracker, message, role))
        {
            if (_count == OrderedStages.Length || _tracker.Phase != OrderedStages[_count])
                _invalid = true;
            else
                _count++;
        }

        return false;
    }

    /// <summary>Returns a binding only after the live run has itself accepted the same verified clear.</summary>
    public Dictionary<ushort, ushort>? Complete(DecodedMessage clear) =>
        !_invalid && _count == OrderedStages.Length && IsGameMessage(clear) &&
        clear.Epoch >= _lastEpoch && clear.Mono >= _lastMono && clear.PreviousDecodeErrors == _decodeErrors &&
        DutyClearSignal.HasDirector(clear.Payload.Span, recipe.Director) && DutyClearSignal.Matches(clear) &&
        _carriers.GetValueOrDefault(HolminsterDutyStage.Opcode) == clear.Opcode &&
        (_tracker is not KeeperOfLakeDutyStage keeper || keeper.HasFinalRelease(clear.Mono)) &&
        recipe.IsCompleteBinding(_carriers)
            ? new Dictionary<ushort, ushort>(_carriers) : null;

    private bool IsGameMessage(DecodedMessage message) =>
        message.ConnectionKey == connection && message.Direction == MessageDirection.Inbound &&
        message.SegmentType == FfxivFraming.SegmentTypeIpc && message.Epoch > 0;

    private bool Bind(ushort role, ushort wire)
    {
        if (wire == 0 || profile.IsObfuscated(wire))
            return false;
        if (_carriers.TryGetValue(role, out var previous))
            return previous == wire;
        if (_carriers.ContainsValue(wire))
            return false;
        _carriers.Add(role, wire);
        return true;
    }

    internal static bool ObserveCarrier(IDutyStage tracker, DecodedMessage message, ushort role) =>
        tracker is KeeperOfLakeDutyStage keeper ? keeper.Observe(message, role) :
            role != 0 && tracker.Observe(Normalize(message, role));

    internal static DecodedMessage Normalize(DecodedMessage message, ushort role) =>
        role == message.Opcode ? message : message with { Opcode = role };
}

/// <summary>Feeds a verified local carrier map to the unchanged encounter tracker.</summary>
internal sealed class CalibratedDutyStage(DutyStageRecipe recipe, string connection,
    Dictionary<ushort, ushort> carriers) : IDutyStage
{
    private readonly IDutyStage _tracker = recipe.CreateTracker(connection);
    private readonly Dictionary<ushort, ushort> _byWire = carriers.ToDictionary(pair => pair.Value, pair => pair.Key);
    private bool _invalid;
    private long? _decodeErrors;

    public string? Phase => _invalid ? null : _tracker.Phase;

    public bool Observe(DecodedMessage message)
    {
        if (_invalid || message.ConnectionKey != connection || message.Direction != MessageDirection.Inbound)
            return false;

        _decodeErrors ??= message.PreviousDecodeErrors;
        if (_decodeErrors != message.PreviousDecodeErrors)
        {
            _invalid = true;
            return true;
        }

        if (message.SegmentType != FfxivFraming.SegmentTypeIpc || message.Epoch <= 0)
            return false;

        var role = _byWire.GetValueOrDefault(message.Opcode);
        var observedRole = recipe.FindRole(message);
        // A different action capacity may have been absent during calibration.
        // Such damage can block a pull's proof, while only a verified wire can identify a boss.
        var unusedActionFormat = role == 0 && CnDutyCombatPackets.IsActionCarrier(observedRole) &&
            !carriers.ContainsKey(observedRole);
        if (observedRole != 0 && observedRole != role && !unusedActionFormat)
        {
            // A plausible phase carrier inconsistent with the verified map makes this run ambiguous.
            _invalid = true;
            return true;
        }

        return unusedActionFormat && _tracker is KeeperOfLakeDutyStage keeper
            ? keeper.Observe(message, role, unverifiedDamage: true)
            : DutyStageCalibration.ObserveCarrier(_tracker, message, role);
    }

    public bool ObserveReplayed(DecodedMessage message) =>
        _tracker.ObserveReplayed(DutyStageCalibration.Normalize(message, _byWire.GetValueOrDefault(message.Opcode)));

    public void RestoreStartAnchor(DutyStartAnchor anchor)
    {
        if (_byWire.GetValueOrDefault(anchor.Opcode) == HolminsterDutyStage.Opcode)
            _tracker.RestoreStartAnchor(anchor with { Opcode = HolminsterDutyStage.Opcode });
    }
}
