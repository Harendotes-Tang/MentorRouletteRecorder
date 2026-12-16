using System.Text.Json.Nodes;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Events;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Profiles;
using static MentorRecorder.Collector.IntegrationTests.SyntheticTraffic;

namespace MentorRecorder.Collector.IntegrationTests;

/// <summary>
/// <c>DiscardCalibration</c> over a real pipe on a machine with no game, where nothing is being
/// calibrated and no profile is in force: the point here is the shape of the request, not what
/// it does. What it does with a local profile in force is pinned without a pipe by
/// <c>LocalProfileRetirementTests</c>.
///
/// The new field is optional, so the Desktop that never sends it and the Desktop that sends
/// <c>false</c> must be indistinguishable; anything that is not a boolean, and anything the
/// contract does not declare, is refused before the pipeline is touched at all.
/// </summary>
public sealed class CalibrationIpcTests
{
    [Fact]
    public async Task DiscardAcceptsTheRetirementFlagOnlyAsAnOptionalBoolean()
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();

        foreach (var payload in new[]
                 {
                     new JsonObject(),
                     new JsonObject { ["retire_local_profile"] = false },
                     new JsonObject { ["retire_local_profile"] = true },
                 })
        {
            var answered = await client.SendAsync("DiscardCalibration", payload);
            Assert.True(answered.Ok, answered.ErrorMessage);
            ContractSchema.Validate(
                "$defs/Responses/DiscardCalibration", answered.Payload, "discard response");
            Assert.Equal("IDLE", answered.Payload["state"]!.GetValue<string>());
        }

        foreach (var payload in new[]
                 {
                     new JsonObject { ["retire_local_profile"] = "true" },
                     new JsonObject { ["retire_local_profile"] = 1 },
                     new JsonObject { ["retire_local_profile"] = new JsonArray() },
                     new JsonObject { ["retire_profile"] = true },
                     new JsonObject { ["retire_local_profile"] = true, ["extra"] = 1 },
                 })
        {
            Assert.Equal(
                ErrorCodes.BadRequest, (await client.SendAsync("DiscardCalibration", payload)).ErrorCode);
        }
    }

    [Fact]
    public async Task DiscardAcceptsTheRollbackFlagOnlyAsAnOptionalBooleanAndNeverBesideARetirement()
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();

        // Nothing is being calibrated and nothing was retired here, so the request is refused on
        // its merits rather than on its shape; what this pins is that the field is read at all.
        foreach (var payload in new[]
                 {
                     new JsonObject { ["restore_local_profile"] = false },
                     new JsonObject { ["restore_local_profile"] = true },
                     new JsonObject { ["retire_local_profile"] = false, ["restore_local_profile"] = false },
                 })
        {
            var answered = await client.SendAsync("DiscardCalibration", payload);
            Assert.NotEqual(ErrorCodes.BadRequest, answered.ErrorCode);
        }

        // Retiring the profile in force and putting the retired one back are opposite requests;
        // asking for both at once has no meaning the Collector could honour, in either order.
        var both = await client.SendAsync(
            "DiscardCalibration",
            new JsonObject { ["retire_local_profile"] = true, ["restore_local_profile"] = true });
        Assert.Equal(ErrorCodes.BadRequest, both.ErrorCode);
        Assert.Matches("[\\u4e00-\\u9fff]", both.ErrorMessage);

        foreach (var payload in new[]
                 {
                     new JsonObject { ["restore_local_profile"] = "true" },
                     new JsonObject { ["restore_local_profile"] = 1 },
                 })
        {
            Assert.Equal(
                ErrorCodes.BadRequest, (await client.SendAsync("DiscardCalibration", payload)).ErrorCode);
        }
    }

    /// <summary>
    /// The field the desktop keys 恢复上一份本机校准 off. Optional, so a Collector that does not
    /// send it is read as "no rollback"; here nothing was ever retired, so it is false.
    /// </summary>
    [Fact]
    public async Task CaptureStatusReportsWhetherARollbackIsAvailable()
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();

        var status = (await client.SendAsync("GetCaptureStatus")).Require();
        ContractSchema.Validate("$defs/Responses/GetCaptureStatus", status, "capture status");
        Assert.False(status["calibration"]!["retired_local_profile_available"]!.GetValue<bool>());
    }

    // ------------------------------------------------------- calibration evidence ----

    [Theory]
    [InlineData(0)]
    [InlineData(30000)]
    public async Task CompletedMetadataSessionExportsWhitelistOverRealPipeWithoutCreatingRuns(int elapsedMs)
    {
        var source = new FakeCaptureSource();
        var elapsed = TimeSpan.FromMilliseconds(elapsedMs);
        var capture = CaptureFakes.Ready(source, "2026.09.01.0000.0000");
        var validation = CaptureFakes.Validation(capture, () => new ObservationTimeSource(source, elapsed)) with
        {
            // FakeCaptureSource normally starts its clock before host startup, while validation
            // starts its marker clock afterward. Share one time domain even after slow startup.
            Elapsed = () => elapsed,
        };
        await using var fixture = CaptureServerFixture.Start(capture, validation: validation);
        await using var client = await fixture.ConnectAsync();
        Assert.True((await client.SendAsync("StartCaptureValidation",
            new JsonObject { ["adapter_id"] = "{TEST-ADAPTER}" })).Ok);
        await client.WaitForValidationStateAsync("RECORDING");
        Assert.True((await client.SendAsync("AddCaptureValidationMarker", new JsonObject { ["marker"] = "queued" })).Ok);
        source.PushOpcode(0x1234, 12);
        Assert.False((await client.SendAsync("GetTemplateObservation")).Require()["available"]!.GetValue<bool>());
        Assert.True((await client.SendAsync("StopCaptureValidation")).Ok);
        await client.WaitForValidationStateAsync("COMPLETED");
        var completed = (await client.SendAsync("GetCaptureValidationStatus")).Require();
        Assert.Equal(1, completed["message_count"]!.GetValue<long>());
        Assert.Equal(1, completed["marker_count"]!.GetValue<long>());
        var reply = (await client.SendAsync("GetTemplateObservation")).Require();
        ContractSchema.Validate("$defs/Responses/GetTemplateObservation", reply, "completed observation");
        Assert.True(reply["available"]!.GetValue<bool>(), reply.ToJsonString());
        var text = reply["evidence_json"]!.GetValue<string>();
        var evidence = JsonNode.Parse(text)!;
        Assert.Equal("TEMPLATE_OBSERVATION", evidence["kind"]!.GetValue<string>());
        Assert.Null(evidence["target"]!["template_sha256"]);
        Assert.Equal("SYNTHETIC_SOURCE", evidence["sessions"]![0]!["health"]!["silent_reason"]!.GetValue<string>());
        Assert.DoesNotContain(fixture.DataDirectory, text);
        Assert.DoesNotContain("payload", text, StringComparison.OrdinalIgnoreCase);
        Assert.Equal(text, (await client.SendAsync("GetTemplateObservation")).Require()["evidence_json"]!.GetValue<string>());
        Assert.Empty((await client.SendAsync("QueryRuns")).Require()["items"]!.AsArray());
    }

    private sealed class ObservationTimeSource(FakeCaptureSource source, TimeSpan elapsed)
        : ICaptureSource, ICaptureSourceObserver
    {
        private ICaptureSourceObserver? _observer;
        public string Kind => source.Kind;
        public bool IsRunning => source.IsRunning;
        public bool ReadsGameExecutable => source.ReadsGameExecutable;
        public void Start(CaptureStartOptions options, ICaptureSourceObserver observer)
        {
            _observer = observer;
            source.Start(options, this);
        }
        public void OnMessage(DecodedMessage message) => _observer!.OnMessage(message with { Mono = elapsed });
        public void OnDecodeError() => _observer!.OnDecodeError();
        public void OnFault(string reason, Exception? error) => _observer!.OnFault(reason, error);
        public void Stop() => source.Stop();
        public void Dispose() => source.Dispose();
    }

    [Fact]
    public async Task EvidenceRequestsHaveExplicitUnavailableResultsAndRejectUnknownInput()
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();
        foreach (var type in new[] { "GetCalibrationEvidence", "GetTemplateObservation" })
        {
            var response = (await client.SendAsync(type)).Require();
            ContractSchema.Validate("$defs/Responses/" + type, response, type);
            Assert.False(response["available"]!.GetValue<bool>());
            Assert.Null(response["evidence_json"]);
            Assert.Null(response["issue_url"]);
            Assert.False(response["evidence_in_url"]!.GetValue<bool>());
            Assert.False(string.IsNullOrWhiteSpace(response["reason"]!.GetValue<string>()));
            Assert.Equal(ErrorCodes.BadRequest,
                (await client.SendAsync(type, new JsonObject { ["extra"] = true })).ErrorCode);
        }
        foreach (var hash in new[] { "", new string('A', 64), new string('a', 63), new string('g', 64) })
            Assert.Equal(ErrorCodes.BadRequest,
                (await client.SendAsync("GetCalibrationEvidence", new JsonObject { ["code_sha256"] = hash })).ErrorCode);
    }

    // -------------------------------------------- changing the calibration during a run ----
    // Audit 2026-10-20, K2-2 (Collector side): 停用并重新校准, 恢复上一份本机校准 and 改为本机校准 put the calibration in force
    // away, which closes a run in flight the way a stopped capture closes it. While a run is matched or in its duty the
    // Collector refuses them itself - ERR_CALIBRATION_NOT_READY with a sentence the player can read - and the run goes on to
    // its result. Once it is over the refusal no longer applies.

    [Theory]
    [InlineData("retire")]
    [InlineData("restore")]
    [InlineData("reject")]
    public async Task PuttingTheCalibrationInForceAwayIsRefusedWhileARunIsUnderWay(string change)
    {
        const string gameBuild = "integration-change-during-run";
        using var source = new FakeCaptureSource();
        await using var fixture = CaptureServerFixture.Start(
            CaptureFakes.Ready(source, gameBuild),
            Selector(gameBuild, change == "reject" ? ProfileOrigin.Shared : ProfileOrigin.Local));
        Assert.True((await fixture.CallAsync("StartCapture")).Ok);

        source.PushRaw(IpcMessage(PopOpcode, Pop(42, 1001)));
        await fixture.WaitForCurrentRunAsync("MENTOR_MATCHED");
        AssertRefused(await ChangeAsync(fixture, change));

        source.PushRaw(IpcMessage(ZoneOpcode, Zone(2001, 1001, 3001)));
        await fixture.WaitForCurrentRunAsync("ENTERED_DUTY");
        AssertRefused(await ChangeAsync(fixture, change));

        source.PushRaw(IpcMessage(ResultOpcode, Result(1)));
        await fixture.WaitForStoredResultAsync("COMPLETED");

        var after = await ChangeAsync(fixture, change);
        Assert.NotEqual(CollectorTexts.CalibrationChangeDuringRun().Chinese, after.ErrorMessage);
        await fixture.CallAsync("StopCapture");
    }

    /// <summary>
    /// Re-review 2026-10-20, RV2-3: on a queue-inferred profile a player who has queued is still IDLE, but the request is
    /// parked and becomes the run when the duty loads - putting the profile away now drops it, and that duty is never
    /// recorded. The Collector refuses inside its own gate, by the same test the shared-calibration swap uses, until the
    /// match window has gone by without a duty. The window is the hour every queue-inferred profile this machine writes
    /// declares (re-review RV5-2): still refused two minutes after the request, as a cancelled queue is not seen, and the
    /// sentence promises no shorter wait. Time is the capture's own clock, carried by the messages, so nothing sleeps.
    /// </summary>
    [Theory]
    [InlineData("retire")]
    [InlineData("restore")]
    [InlineData("reject")]
    public async Task PuttingAQueueInferredCalibrationAwayIsRefusedWhileTheQueueIsParked(string change)
    {
        const string gameBuild = "integration-change-while-queued";
        using var source = new FakeCaptureSource();
        await using var fixture = CaptureServerFixture.Start(
            CaptureFakes.Ready(source, gameBuild),
            Selector(gameBuild, change == "reject" ? ProfileOrigin.Shared : ProfileOrigin.Local, queueInferred: true));
        Assert.True((await fixture.CallAsync("StartCapture")).Ok);
        var pipeline = fixture.Host.LiveProtocol!;
        var session = source.LastOptions!.CaptureSessionId;

        var requestedAt = TimeSpan.FromSeconds(10);
        pipeline.Accept(Message(session, MessageDirection.Outbound, PopOpcode, Pop(42, 1001), requestedAt));
        Assert.Equal(RunState.Idle, pipeline.RunState);
        // No run has started yet, so the sentence speaks of the queue rather than of a run in progress.
        AssertRefused(await ChangeAsync(fixture, change), CollectorTexts.CalibrationChangeWhileQueued());

        // Two minutes on - long after a player who cancelled would have expected it - the request is still parked.
        pipeline.Accept(Message(session, MessageDirection.Inbound, 0x7FFF, new byte[4], requestedAt + TimeSpan.FromMinutes(2)));
        var stillQueued = await ChangeAsync(fixture, change);
        AssertRefused(stillQueued, CollectorTexts.CalibrationChangeWhileQueued());
        Assert.DoesNotContain("两分钟", stillQueued.ErrorMessage, StringComparison.Ordinal);

        // The hour goes by without a duty: the request is spent.
        pipeline.Accept(Message(session, MessageDirection.Inbound, 0x7FFF, new byte[4],
            requestedAt + CalibrationDraft.QueueWindow + TimeSpan.FromSeconds(1)));
        var after = await ChangeAsync(fixture, change);
        Assert.NotEqual(CollectorTexts.CalibrationChangeWhileQueued().Chinese, after.ErrorMessage);
        Assert.NotEqual(CollectorTexts.CalibrationChangeDuringRun().Chinese, after.ErrorMessage);
        await fixture.CallAsync("StopCapture");
    }

    private static DecodedMessage Message(
        string session, MessageDirection direction, ushort opcode, byte[] payload, TimeSpan mono) =>
        new(session, direction, DateTimeOffset.UtcNow, mono, 0, FfxivFraming.SegmentTypeIpc, opcode, payload, "integration");

    private static Task<IpcResponse> ChangeAsync(ServerFixture fixture, string change) => change switch
    {
        "retire" => fixture.CallAsync("DiscardCalibration", new() { ["retire_local_profile"] = true }),
        "restore" => fixture.CallAsync("DiscardCalibration", new() { ["restore_local_profile"] = true }),
        _ => fixture.CallAsync("RejectSharedCalibration"),
    };

    private static void AssertRefused(IpcResponse response, UserText? expected = null)
    {
        Assert.False(response.Ok);
        Assert.Equal(ErrorCodes.CalibrationNotReady, response.ErrorCode);
        Assert.Equal((expected ?? CollectorTexts.CalibrationChangeDuringRun()).Chinese, response.ErrorMessage);
    }

    /// <summary>
    /// The checked-in synthetic profile, presented as a verified profile of the given origin for this build; queue-inferred
    /// when asked, as the provisional CN calibration is: the player's own request stands in for the match announcement, and
    /// the match window is the hour LocalProfileWriter and SharedProfileBuilder write for such a profile.
    /// </summary>
    private static Func<GameProcessDetection, ProfileSelection> Selector(
        string gameBuild, ProfileOrigin origin, bool queueInferred = false)
    {
        var verified = VerifiedProfile("integration-change-during-run", gameBuild);
        if (queueInferred)
        {
            var zone = verified.Messages.Single(message => message.Name == "ZONE_INITIALIZATION");
            verified = verified with
            {
                MatchWindow = CalibrationDraft.QueueWindow,
                Messages = verified.Messages
                    .Select(message => message.Name == "CONTENT_FINDER_POP"
                        ? message with { Direction = PacketDirection.ClientToServer }
                        : message)
                    .Append(zone with { Name = "ZONE_TERRITORY", Opcode = 61450 })
                    .ToArray(),
            };
            Assert.True(verified.ToBinding().MatchFromQueue);
        }

        return SyntheticTraffic.Selector(verified, origin: origin);
    }
}
