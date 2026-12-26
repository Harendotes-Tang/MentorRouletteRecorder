using System.Buffers.Binary;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Events;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Pipeline;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// What ProtocolPipelineTests, LivePipelineRunTests and LivePipelineDutyClearTests share: one capture session
/// starting at a fixed time, its row in the test database, and a live bridge over the checked-in synthetic profile
/// with the messages that profile declares.
/// </summary>
public abstract class LivePipelineTestBase
{
    protected const string SessionId = "30000000-0000-4000-8000-000000000001";
    protected const int MentorRoulette = 42;

    /// <summary>Segment type the synthetic profile declares for every one of its messages.</summary>
    protected const ushort SyntheticSegmentType = 61440;

    protected static readonly DateTimeOffset Start = new(2026, 9, 4, 4, 0, 0, TimeSpan.Zero);

    /// <summary>A live bridge writing to a real database, over the checked-in synthetic profile unless told otherwise.</summary>
    /// <param name="fixture">Database under test.</param>
    /// <param name="bus">Event bus the bridge publishes to; a new one by default.</param>
    /// <param name="selection">What the selector answers; the synthetic profile, asserted usable, by default.</param>
    private protected static LiveProtocolPipeline NewPipeline(
        TestDatabase fixture, LiveEventBus? bus = null, ProfileSelection? selection = null)
    {
        EnsureSession(fixture);
        if (selection is null)
        {
            selection = SyntheticProfile.Select();
            Assert.True(selection.IsUsable);
        }

        ProfileSelection selected = selection;
        return new LiveProtocolPipeline(fixture.Database, fixture.Clock, bus ?? new LiveEventBus(fixture.Clock), _ => selected);
    }

    /// <summary>A decoded message for the synthetic profile, which is all these tests parse.</summary>
    /// <param name="opcode">Opcode declared by the synthetic profile.</param>
    /// <param name="monoMs">Monotonic reading of the observation.</param>
    /// <param name="payload">Payload after the IPC header.</param>
    protected static DecodedMessage Message(ushort opcode, long monoMs, byte[] payload) =>
        new(
            SessionId,
            MessageDirection.Inbound,
            Start.AddMilliseconds(monoMs),
            TimeSpan.FromMilliseconds(monoMs),
            monoMs,
            SyntheticSegmentType,
            opcode,
            payload,
            "synthetic-connection");

    protected static ProfileSelection MatchSourceSelection(bool fromQueue)
    {
        var original = SyntheticProfile.Select();
        var profile = original.Profile! with
        {
            MatchWindow = fromQueue ? TimeSpan.FromHours(1) : original.Profile!.MatchWindow,
            Messages = original.Profile!.Messages.Select(message => message.Name switch
            {
                "CONTENT_FINDER_POP" => message with
                {
                    Direction = fromQueue ? PacketDirection.ClientToServer : PacketDirection.ServerToClient,
                },
                "ZONE_INITIALIZATION" when fromQueue => message with
                {
                    Fields = message.Fields.Where(field => field.Name != "is_duty_instance").ToArray(),
                },
                _ => message,
            }).ToArray(),
        };
        return original with
        {
            Region = Region.Cn,
            Profile = profile,
            Binding = original.Binding with { MatchFromQueue = profile.MatchFromQueue },
        };
    }

    protected static DecodedMessage PopMessage(long monoMs)
    {
        var payload = new byte[8];
        BinaryPrimitives.WriteUInt16LittleEndian(payload.AsSpan(0), MentorRoulette);
        BinaryPrimitives.WriteUInt32LittleEndian(payload.AsSpan(4), 900_001);
        return Message(61441, monoMs, payload);
    }

    protected static DecodedMessage ZoneMessage(long monoMs, uint territoryId = 800_001)
    {
        var payload = new byte[16];
        BinaryPrimitives.WriteUInt32LittleEndian(payload.AsSpan(0), territoryId);
        BinaryPrimitives.WriteUInt32LittleEndian(payload.AsSpan(4), 900_001);
        BinaryPrimitives.WriteUInt32LittleEndian(payload.AsSpan(8), 1);
        payload[12] = 1;
        return Message(61442, monoMs, payload);
    }

    /// <summary>
    /// Runs carry a foreign key to their capture session, so the session row has to exist
    /// before the processor writes anything. Live capture (Phase 2) opens it the same way.
    /// </summary>
    private protected static void EnsureSession(TestDatabase fixture)
    {
        var sessions = new CaptureSessionRepository(fixture.Database);
        if (sessions.Get(SessionId) is not null)
        {
            return;
        }

        fixture.Database.RunInTransaction(transaction => sessions.Insert(new CaptureSession
        {
            CaptureSessionId = SessionId,
            StartedAtUtc = Start,
            CollectorVersion = Program.Version,
            Region = Region.Cn,
            ProtocolProfileId = "pipeline-test",
            ProfileStatus = ProfileStatus.Unverified,
        }, transaction));
    }
}
