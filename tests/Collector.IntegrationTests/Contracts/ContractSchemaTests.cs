using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using Json.Schema;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Speech;

namespace MentorRecorder.Collector.IntegrationTests;

/// <summary>
/// Every frame of a scripted session, validated against contracts/ipc-v1.schema.json.
///
/// The session below touches every business message the contract declares, both mutation
/// outcomes (applied and idempotently replayed), every error shape the transport can produce
/// (a business refusal, an unknown message type, a malformed frame) and the live events the
/// mutations emit. The count is never written down here: it is
/// <see cref="ContractSchema.BusinessMessageTypes"/>, read out of the schema, and the coverage
/// assertion at the end of the scripted session enforces it.
///
/// Each frame is checked three ways: the whole envelope against the root schema, the envelope
/// against its own <c>$defs</c> shape, and the payload against the per-message response schema.
/// Every one of those has <c>additionalProperties: false</c>, so a field the Collector starts
/// writing without declaring it fails here.
/// </summary>
public sealed class ContractSchemaTests
{
    private static string NewId() => Guid.NewGuid().ToString("D");

    [Fact]
    public async Task ScriptedSession_EveryResponseAndEventMatchesTheContract()
    {
        // A capture-ready fake environment, so the StartCapture and StopCapture success shapes
        // are exercised instead of being excluded from the coverage assertion on a machine with
        // neither Npcap nor the game (review M-12).
        using var source = new FakeCaptureSource();

        // A speech service that answers every request with a short WAV, and a kill switch that
        // reads as unset for this client only, so the SynthesizeSpeech success shape is covered.
        var speech = new OnlineSpeechClient(
            (request, _) => Task.FromResult(new SpeechTransportResponse(
                200, request.Uri, "audio/wav", null, new MemoryStream(WaveFile.Silence()))),
            readEnvironment: _ => null);
        await using var fixture = ServerFixture.Start(capture: CaptureFakes.Ready(source), speech: speech);

        await using var client = await fixture.ConnectAsync();
        var log = new FrameLog(client);

        // A backup handle can linger on Windows; the temp cleaner will get it.
        using (var workspace = new TempDirectory("Contract"))
        {
            // -- subscribe first, so the mutations below are observed as live events ------
            var subscribe = await client.SendAsync(
                "SubscribeLiveEvents", new JsonObject { ["heartbeat_interval_ms"] = 5000 });
            Assert.True(subscribe.Ok);

            // -- read-only messages -------------------------------------------------------
            foreach (var messageType in new[]
                     {
                         "GetVersion", "GetStatus", "GetCaptureStatus", "ListCaptureAdapters", "RescanCapturePaths",
                         "GetProtocolProfileStatus", "GetCurrentRun",
                         "GetCaptureValidationStatus", "StopCaptureValidation", "GetCalibrationEvidence", "GetTemplateObservation",
                     })
            {
                Assert.True((await client.SendAsync(messageType)).Ok, messageType);
            }

            // The update check rides on GetStatus rather than a message of its own.
            // $defs/UpdateStatus is additionalProperties: false, so a field the Collector starts
            // writing without declaring it fails here.
            var update = (await client.SendAsync("GetStatus")).Require()["update"]!.AsObject();
            ContractSchema.Validate("$defs/UpdateStatus", update, "update status");
            Assert.True(update["enabled"]!.GetValue<bool>());
            Assert.False(update["update_available"]!.GetValue<bool>());

            var pool = (await client.SendAsync("MentorPool", new JsonObject
            {
                ["region"] = "CN", ["action"] = "browse",
            })).Require();
            Assert.Equal("ask", pool["consent"]!.GetValue<string>());
            Assert.Equal("bundled", pool["source"]!.GetValue<string>());
            Assert.NotEmpty(pool["duties"]!.AsArray());

            // -- create two runs so the statistics and the exports have something to say --
            var firstRunId = await ManualRuns.CreateAsync(client, 900001);
            _ = await ManualRuns.CreateAsync(client, 900002, 24, "LEFT_OR_ABANDONED");

            var queried = await client.SendAsync(
                "QueryRuns",
                new JsonObject
                {
                    ["filter"] = new JsonObject { ["include_deleted"] = true },
                    ["page"] = 1,
                    ["page_size"] = 50,
                });
            Assert.Equal(2, queried.Require()["items"]!.AsArray().Count);

            var frozenHistory = (await client.SendAsync("QueryHistorySelection", new JsonObject
            {
                ["filter"] = new JsonObject { ["run_id"] = new JsonArray(firstRunId) },
            })).Require();
            var frozenId = frozenHistory["selection_id"]!.GetValue<string>();
            var frozenRow = Assert.Single(frozenHistory["items"]!.AsArray())!.AsObject();
            Assert.Equal(firstRunId, frozenRow["run_id"]!.GetValue<string>());
            var selectedRevision = frozenRow["revision"]!.GetValue<int>();
            var targetText = FormattableString.Invariant($"{firstRunId}:{selectedRevision}\n");
            var targets = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(targetText))).ToLowerInvariant();
            var stagedHistory = (await client.SendAsync("StageHistorySelection", new JsonObject
            {
                ["selection_id"] = targets,
                ["chunk_index"] = 0,
                ["last"] = true,
                ["runs"] = new JsonArray(new JsonObject
                {
                    ["run_id"] = firstRunId, ["expected_revision"] = selectedRevision,
                }),
            })).Require();
            Assert.True(stagedHistory["sealed"]!.GetValue<bool>());
            foreach (var handle in new[] { frozenId, targets })
            {
                var released = (await client.SendAsync("QueryHistorySelection",
                    new JsonObject { ["selection_id"] = handle, ["release"] = true })).Require();
                Assert.True(released["released"]!.GetValue<bool>());
            }

            Assert.True((await client.SendAsync("QueryRunCalendarDays",
                new JsonObject { ["month"] = "2026-09", ["filter"] = new JsonObject() })).Ok);

            var stats = new JsonObject { ["filter"] = new JsonObject() };
            Assert.True((await client.SendAsync("GetDashboardStats", stats.DeepClone().AsObject())).Ok);

            // Every trend granularity, because each one produces a different bucket count and
            // $defs/TrendSeries caps the array.
            foreach (var granularity in new[] { "day", "week", "month" })
            {
                var trend = await client.SendAsync(
                    "GetDashboardStats",
                    new JsonObject
                    {
                        ["filter"] = new JsonObject(),
                        ["trend_granularity"] = granularity,
                    });
                var series = trend.Require()["trend"]!.AsObject();
                Assert.Equal(granularity, series["granularity"]!.GetValue<string>());
                Assert.NotEmpty(series["buckets"]!.AsArray());
            }

            Assert.True((await client.SendAsync("GetResultStats", stats.DeepClone().AsObject())).Ok);
            foreach (var messageType in new[] { "GetDungeonStats", "GetJobStats" })
            {
                Assert.True((await client.SendAsync(
                    messageType,
                    new JsonObject
                    {
                        ["filter"] = new JsonObject(),
                        ["page"] = 1,
                        ["page_size"] = 200,
                        ["sort"] = new JsonObject
                        {
                            ["field"] = "attempt_count",
                            ["direction"] = "desc",
                        },
                    })).Ok, messageType);
            }

            // -- corrections, deletion, restore -------------------------------------------
            var correct = await client.SendAsync(
                "CorrectRun",
                new JsonObject
                {
                    ["run_id"] = firstRunId,
                    ["expected_revision"] = 1,
                    ["reason"] = "队友截图确认结果有误",
                    ["changes"] = new JsonObject
                    {
                        ["result"] = "LEFT_OR_ABANDONED",
                        ["note"] = "契约测试写入的备注",
                    },
                });
            var revision = correct.Require()["revision"]!.GetValue<int>();

            Assert.True((await client.SendAsync(
                "GetRunRevisions", new JsonObject { ["run_id"] = firstRunId })).Ok);

            // The event trail of that run, reduced to the shape a client may see. It is empty
            // for a manually created run, and the empty answer is itself part of the contract.
            var events = await client.SendAsync(
                "GetRunEvents", new JsonObject { ["run_id"] = firstRunId });
            Assert.Equal(firstRunId, events.Require()["run_id"]!.GetValue<string>());

            // Undo appends; it never rewrites. The revision it returns is the one the next
            // mutation has to expect.
            var undone = await client.SendAsync(
                "UndoRevision",
                new JsonObject
                {
                    ["run_id"] = firstRunId,
                    ["expected_revision"] = revision,
                    ["reason"] = "改错了，撤销上一次修正",
                });
            revision = undone.Require()["revision"]!.GetValue<int>();
            Assert.Equal(3, revision);

            var deleteId = NewId();
            var deleted = await client.SendAsync(
                "SoftDeleteRun",
                new JsonObject
                {
                    ["run_id"] = firstRunId,
                    ["expected_revision"] = revision,
                    ["reason"] = "重复记录，先删除再恢复",
                },
                deleteId);
            var deletedRevision = deleted.Require()["revision"]!.GetValue<int>();

            // The same request id with the same body: an idempotent replay, not a change.
            var replay = await client.SendAsync(
                "SoftDeleteRun",
                new JsonObject
                {
                    ["run_id"] = firstRunId,
                    ["expected_revision"] = revision,
                    ["reason"] = "重复记录，先删除再恢复",
                },
                deleteId);
            Assert.True(replay.Require()["idempotent_replay"]!.GetValue<bool>());

            Assert.True((await client.SendAsync(
                "RestoreRun",
                new JsonObject
                {
                    ["run_id"] = firstRunId,
                    ["expected_revision"] = deletedRevision,
                    ["reason"] = "误删，恢复",
                })).Ok);

            // -- 导随心得: written, then read back through the summary ---------------------
            var reflection = await client.SendAsync(
                "SetRunReflection",
                new JsonObject
                {
                    ["run_id"] = firstRunId,
                    ["mood"] = "good",
                    ["text"] = "契约测试写入的导随心得。",
                });
            Assert.Equal("good", reflection.Require()["reflection"]!["mood"]!.GetValue<string>());

            var summary = await client.SendAsync(
                "GetReflectionSummary", new JsonObject { ["recent_limit"] = 3 });
            Assert.Equal(1, summary.Require()["reflection_count"]!.GetValue<int>());

            // The filter bit belongs to the same feature and has to be legal in a real request.
            var filtered = await client.SendAsync(
                "QueryRuns",
                new JsonObject
                {
                    ["filter"] = new JsonObject { ["with_reflection"] = true },
                });
            Assert.Single(filtered.Require()["items"]!.AsArray());

            Assert.True((await client.SendAsync(
                "UpdateAchievementBaseline",
                new JsonObject
                {
                    ["goal_count"] = 2000,
                    ["baseline_completed_count"] = 137,
                    ["baseline_effective_at"] = "2026-09-04T12:00:00.000Z",
                    ["reason"] = "首次设定基线",
                })).Ok);

            // -- export and backup ---------------------------------------------------------
            var candidate = CandidateLedgerIpcTests.Seed(fixture.Host);
            Assert.True((await client.SendAsync("QueryCandidateObservations")).Ok);
            Assert.True((await client.SendAsync("ReviewCandidateObservation", new JsonObject
                { ["observation_id"] = candidate.ObservationId, ["verdict"] = "UNSURE" })).Ok);
            Assert.True((await client.SendAsync("ExportCandidateEvidence", new JsonObject
                { ["target_path"] = workspace.Combine("candidates.json") })).Ok);

            // -- calibration: nothing is being calibrated here, so discarding is a no-op and
            // confirming is refused; the successful path needs a build with no profile and a
            // played roulette, which CalibrationPipelineTests exercises without a pipe.
            Assert.True((await client.SendAsync("DiscardCalibration")).Ok);
            var notReady = await client.SendAsync("ConfirmCalibration", new JsonObject
            {
                ["verdicts"] = new JsonArray(new JsonObject { ["event_id"] = "pop-1", ["verdict"] = "CORRECT" }),
            });
            Assert.False(notReady.Ok);

            // -- shared calibration: nothing is calibrated here either, so each request answers
            // with its "nothing to do" outcome and the share code is refused;
            // SharedCalibrationContractTests holds the success shapes.
            Assert.True((await client.SendAsync("CheckSharedCalibration")).Ok);
            Assert.True((await client.SendAsync("AcceptSharedQueueInference")).Ok);
            Assert.True((await client.SendAsync("RejectSharedCalibration")).Ok);
            Assert.True((await client.SendAsync("ImportCalibrationCode", new JsonObject { ["code"] = "MRC1.???" })).Ok);
            Assert.Equal(ErrorCodes.ShareCodeUnavailable, (await client.SendAsync("GetCalibrationShareCode")).ErrorCode);
            Assert.True((await client.SendAsync(
                "ExportCsv",
                new JsonObject
                {
                    ["target_path"] = workspace.Combine("runs.csv"),
                    ["filter"] = new JsonObject(),
                    ["overwrite"] = true,
                    ["sort"] = new JsonObject { ["field"] = "history_date", ["direction"] = "asc" },
                })).Ok);
            Assert.True((await client.SendAsync(
                "ExportJson",
                new JsonObject
                {
                    ["target_path"] = workspace.Combine("runs.json"),
                    ["filter"] = new JsonObject(),
                    ["overwrite"] = true,
                })).Ok);

            // -- online speech and the integrity check ----------------------------------------
            var speechDefaults = (await client.SendAsync("GetSpeechSettings")).Require();
            Assert.Equal("none", speechDefaults["provider"]!.GetValue<string>());
            Assert.False(speechDefaults["has_key"]!.GetValue<bool>());
            Assert.Equal(ErrorCodes.SpeechNotConfigured, (await client.SendAsync(
                "SynthesizeSpeech", new JsonObject { ["text"] = "匹配成功" })).ErrorCode);
            var speechSettings = (await client.SendAsync("UpdateSpeechSettings", new JsonObject
            {
                ["provider"] = "openai_compatible",
                ["openai_base_url"] = "https://speech.example.com/v1/",
                ["openai_model"] = "gpt-4o-mini-tts",
                ["voice"] = "alloy",
                ["api_key"] = "contract-test-key",
            })).Require();
            Assert.True(speechSettings["configured"]!.GetValue<bool>());
            Assert.DoesNotContain("contract-test-key", speechSettings.ToJsonString(), StringComparison.Ordinal);
            var spoken = (await client.SendAsync("SynthesizeSpeech", new JsonObject
            {
                ["text"] = "副本结算，距离目标还差 11 次", ["rate_percent"] = 120, ["test"] = true,
            })).Require();
            Assert.False(spoken["from_cache"]!.GetValue<bool>());
            Assert.True((await client.SendAsync("CheckDatabaseIntegrity")).Require()["passed"]!.GetValue<bool>());
            // The fixture's update-check client refuses every request, so the check "runs" without sending anything;
            // the answer still carries the same status object GetStatus does.
            var checkedUpdate = (await client.SendAsync("CheckUpdateNow")).Require();
            Assert.Equal("CHECKED", checkedUpdate["outcome"]!.GetValue<string>());
            Assert.True(checkedUpdate["update"]!["enabled"]!.GetValue<bool>());
            Assert.Equal("IDLE", checkedUpdate["update"]!["download"]!["state"]!.GetValue<string>());

            // No version was learned, so there is nothing to download and nothing is sent; the answer says why.
            var startedDownload = (await client.SendAsync("StartUpdateDownload")).Require();
            Assert.Equal("NO_UPDATE", startedDownload["update"]!["download"]!["failure"]!.GetValue<string>());
            var cancelledDownload = (await client.SendAsync("CancelUpdateDownload")).Require();
            Assert.Equal("FAILED", cancelledDownload["update"]!["download"]!["state"]!.GetValue<string>());
            var staleMirrorChoice = (await client.SendAsync("ResolveUpdateMirrorOffer", new JsonObject
            {
                ["offer_id"] = Guid.NewGuid().ToString(),
                ["use_gitcode"] = true,
            })).Require();
            Assert.Equal("NO_UPDATE", staleMirrorChoice["update"]!["download"]!["failure"]!.GetValue<string>());

            // target_path omitted on purpose: the managed backups folder, and pruned_count.
            var backup = await client.SendAsync("BackupDatabase", new JsonObject());
            Assert.True(backup.Require()["integrity_check_passed"]!.GetValue<bool>());

            // The sanitized diagnostics report, written into the workspace so the assertions
            // below can read the bytes that actually landed on disk.
            var report = await client.SendAsync(
                "ExportDiagnosticsReport",
                new JsonObject { ["target_path"] = workspace.Combine("diag.json") });
            var reportPath = report.Require()["target_path"]!.GetValue<string>();
            Assert.True(File.Exists(reportPath));
            Assert.True(report.Require()["byte_count"]!.GetValue<long>() > 0);

            var reportText = await File.ReadAllTextAsync(reportPath);
            Assert.Contains("\"live_capture_status\": \"" + CaptureDiagnosticsSnapshot.LiveCaptureStatus + "\"", reportText, StringComparison.Ordinal);
            Assert.Contains("\"public_distribution_ready\": true", reportText, StringComparison.Ordinal);
            Assert.DoesNotMatch(@"\b\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}\b", reportText);
            Assert.DoesNotMatch(@"[A-Za-z]:\\", reportText);

            // Network destinations are refused before attempting to write a report.
            var refused = await client.SendAsync(
                "ExportDiagnosticsReport",
                new JsonObject { ["target_path"] = @"\\mentor-test.invalid\reports\mentor-diag.json" });
            Assert.Equal(ErrorCodes.ExportFailed, refused.ErrorCode);

            // -- every error shape ----------------------------------------------------------
            var missing = await client.SendAsync(
                "SoftDeleteRun",
                new JsonObject
                {
                    ["run_id"] = NewId(),
                    ["expected_revision"] = 1,
                    ["reason"] = "不存在的记录",
                });
            Assert.Equal(ErrorCodes.NotFound, missing.ErrorCode);

            // Same request id, different body: the dedicated idempotency conflict code.
            var conflict = await client.SendAsync(
                "SoftDeleteRun",
                new JsonObject
                {
                    ["run_id"] = firstRunId,
                    ["expected_revision"] = 99,
                    ["reason"] = "换了内容的同一个 request_id",
                },
                deleteId);
            Assert.Equal(ErrorCodes.IdempotencyConflict, conflict.ErrorCode);

            // -- capture settings, then a capture that actually starts ---------------------
            var defaults = (await client.SendAsync("GetCaptureSettings")).Require();
            // Follow-the-game defaults on: capture has to be listening before login, which is
            // not reliable if the user must remember to enable it.
            Assert.True(defaults["follow_game"]!.GetValue<bool>());
            Assert.Equal(7, defaults["log_retention_days"]!.GetValue<int>());

            // allow_without_profile lets the counters-only capture below start with no verified
            // profile. It is set through the contract so the switch is shown to take effect,
            // not merely to write a row.
            var updated = (await client.SendAsync(
                "UpdateCaptureSettings",
                new JsonObject
                {
                    ["follow_game"] = false,
                    ["allow_without_profile"] = true,
                    ["log_retention_days"] = 14,
                    ["adapter_id"] = null,
                    ["region_override"] = "CN",
                })).Require();
            Assert.True(updated["allow_without_profile"]!.GetValue<bool>());
            Assert.Equal(14, updated["log_retention_days"]!.GetValue<int>());
            Assert.Equal("CN", updated["region_override"]!.GetValue<string>());

            var gameChoices = (await client.SendAsync("GetCaptureStatus")).Require()["game_processes"]!.AsArray();
            var choice = gameChoices.Single()!;
            var selectedGame = await client.SendAsync("SelectGameProcess", new JsonObject
            {
                ["process_id"] = choice["process_id"]!.DeepClone(),
                ["selection_token"] = choice["selection_token"]!.DeepClone(),
            });
            Assert.True(selectedGame.Ok, selectedGame.ErrorMessage);
            var startedCapture = await client.SendAsync("StartCapture", new JsonObject());
            Assert.True(startedCapture.Ok, startedCapture.ErrorMessage);
            Assert.Equal("RUNNING", startedCapture.Require()["state"]!.GetValue<string>());
            var stoppedCapture = await client.SendAsync("StopCapture");
            Assert.True(stoppedCapture.Ok, stoppedCapture.ErrorMessage);

            var importedPreview = (await client.SendAsync("PreviewRunImport", new JsonObject
            {
                ["source_kind"] = "SCREENSHOT", ["time_zone"] = "+08:00", ["source_name"] = "synthetic",
                ["rows"] = new JsonArray(new JsonObject
                {
                    ["duty_name"] = "合成契约副本", ["reflection_text"] = "合成契约心得",
                    ["source_recorded_at"] = "2026-10-08 20:30:00",
                }),
            })).Require();
            var importPayload = new JsonObject
            {
                ["preview_id"] = importedPreview["preview_id"]!.DeepClone(),
                ["row_numbers"] = new JsonArray(1), ["confirm_own_records"] = true,
            };
            var importRequestId = NewId();
            var createdImport = (await client.SendAsync("CommitRunImport", importPayload, importRequestId)).Require();
            Assert.True((await client.SendAsync("CommitRunImport", importPayload.DeepClone().AsObject(), importRequestId)).Require()["replayed"]!.GetValue<bool>());
            var migrationRole = (await client.SendAsync("CreateCharacterProfile", new JsonObject
            {
                ["region"] = "GLOBAL", ["display_name"] = "迁移测试角色", ["goal_count"] = 2000,
                ["baseline_completed_count"] = 0,
            })).Require();
            (await client.SendAsync("PreviewRunRegionMigration", new JsonObject
            {
                ["region"] = "GLOBAL", ["profile_id"] = migrationRole["profile_id"]!.DeepClone(),
                ["runs"] = new JsonArray(new JsonObject
                {
                    ["run_id"] = createdImport["run_ids"]![0]!.DeepClone(), ["expected_revision"] = 1,
                }),
            })).Require();

            Assert.Equal(30, (await client.SendAsync("GetHistoryRetentionSettings")).Require()["retention_days"]!.GetValue<int>());
            Assert.Equal(0, (await client.SendAsync("UpdateHistoryRetentionSettings", new JsonObject { ["retention_days"] = 0 })).Require()["retention_days"]!.GetValue<int>());
            var recycleId = await ManualRuns.CreateAsync(client, 900001);
            foreach (var step in new[] { ("soft_delete", 1), ("restore", 2), ("soft_delete", 3), ("purge", 4) })
            {
                var batch = await client.SendAsync("BatchMutateRuns", new JsonObject
                {
                    ["action"] = step.Item1, ["reason"] = "回收站契约验证",
                    ["runs"] = new JsonArray(new JsonObject { ["run_id"] = recycleId, ["expected_revision"] = step.Item2 }),
                });
                Assert.Equal(1, batch.Require()["changed_count"]!.GetValue<int>());
            }
            Assert.Contains(recycleId, (await client.SendAsync("GetPendingImageCleanup")).Require()["run_ids"]!.AsArray().Select(node => node!.GetValue<string>()));
            Assert.Equal(1, (await client.SendAsync("AcknowledgeImageCleanup", new JsonObject { ["run_ids"] = new JsonArray(recycleId) })).Require()["acknowledged_count"]!.GetValue<int>());
            // null is the zone every parallel test expects; DisplayTimeZoneIpcTests sends the others alone.
            Assert.Null((await client.SendAsync("SetDisplayTimeZone", new JsonObject { ["time_zone"] = null })).Require()["time_zone"]);

            Assert.Equal(
                ErrorCodes.BadRequest,
                (await client.SendAsync("NoSuchMessage")).ErrorCode);

            // A frame that is not JSON at all: answered against the zero uuid and closed off
            // as message_type "Error".
            // Waits for that envelope itself: a live event pushed meanwhile also lengthens the log, and the
            // connection must not be closed before the refusal is in.
            await client.SendRawAsync(Encoding.UTF8.GetBytes("{not json"));
            await log.WaitForEnvelopesAsync(envelopes => envelopes.Any(envelope =>
                envelope["message_type"]?.GetValue<string>() == "Error" &&
                envelope["request_id"]?.GetValue<string>() == "00000000-0000-0000-0000-000000000000"), "等待帧超时。");

            // Live events are asynchronous; the mutations above published several.
            await log.WaitForEventsAsync(events => events.Length >= 4, "等待实时事件超时。");
        }

        // -- validation ---------------------------------------------------------------------
        var captured = log.Envelopes();
        Assert.NotEmpty(captured);

        var seenResponses = new HashSet<string>(StringComparer.Ordinal);
        var seenEventKinds = new HashSet<string>(StringComparer.Ordinal);
        var sawFailure = false;
        var sawMalformed = false;

        foreach (var envelope in captured)
        {
            var messageType = envelope["message_type"]!.GetValue<string>();
            var ok = envelope["ok"]!.GetValue<bool>();
            var payload = envelope["payload"]!.AsObject();

            ContractSchema.Validate(string.Empty, envelope, $"root envelope of {messageType}");
            ContractSchema.Validate(
                "$defs/ResponseEnvelope", envelope, $"response envelope of {messageType}");

            if (messageType == "Event")
            {
                ContractSchema.Validate("$defs/EventEnvelope", envelope, "event envelope");
                ContractSchema.Validate("$defs/LiveEvent", payload, "live event payload");
                seenEventKinds.Add(payload["kind"]!.GetValue<string>());
                continue;
            }

            if (!ok)
            {
                sawFailure = true;
                Assert.True(JsonNode.DeepEquals(envelope["error"], payload));
                ContractSchema.Validate(
                    "$defs/ErrorPayload", envelope["error"], $"error object of {messageType}");
                ContractSchema.Validate(
                    "$defs/ErrorPayload", payload, $"error payload of {messageType}");

                if (messageType == "Error")
                {
                    ContractSchema.Validate("$defs/ErrorEnvelope", envelope, "error envelope");
                    sawMalformed |= envelope["request_id"]!.GetValue<string>() ==
                        "00000000-0000-0000-0000-000000000000";
                }

                continue;
            }

            ContractSchema.Validate(
                $"$defs/Responses/{messageType}", payload, $"{messageType} response payload");
            seenResponses.Add(messageType);
        }

        // Coverage: the script must have exercised the whole contract. A response may be
        // missing only when it is listed below, and may never be unexpected.
        var required = ContractSchema.ResponseMessageTypes
            // CaptureValidationIpcTests covers successful start/marker responses with a
            // synthetic source and a real pipe; a validation session cannot share this
            // connection because it takes the exclusive capture lease.
            // GetCalibrationShareCode can only refuse here (no local calibration is in force);
            // SharedCalibrationContractTests validates its success shape from the renderer.
            // CharacterProfileIpcTests holds the three profile messages and ResolveCharacterIdentity
            // to the contract over a real pipe.
            // DutyCommunity is not scripted here yet: CommunityWorkspaceTests exercises the workspace
            // behind it, and its result shape is one flat object of optional fields.
            .Where(name => name is not ("DutyCommunity" or "StartCaptureValidation" or "AddCaptureValidationMarker" or "ConfirmCalibration"
                or "GetCalibrationShareCode" or "CreateCharacterProfile" or "UpdateCharacterProfile"
                or "DeleteCharacterProfile" or "ResolveCharacterIdentity"))
            .ToArray();
        Assert.Empty(required.Except(seenResponses, StringComparer.Ordinal));
        Assert.Empty(seenResponses.Except(ContractSchema.ResponseMessageTypes, StringComparer.Ordinal));
        Assert.True(sawFailure, "脚本应至少产生一个错误应答。");
        Assert.True(sawMalformed, "脚本应至少产生一个无法解析的帧的错误信封。");
        Assert.Contains("run_created", seenEventKinds);
        Assert.Contains("run_updated", seenEventKinds);
        Assert.Contains("stats_invalidated", seenEventKinds);
    }

    [Fact]
    public void PublishedDocumentMatchesItsDeclaredMetaSchema() =>
        Assert.True(MetaSchemas.Draft202012.Evaluate(ContractSchema.Root).IsValid);

    [Fact]
    public async Task MentorPoolValidatesBeforeChangingConsentAndKeepsOfflineDataAcrossRegions()
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();
        foreach (var invalid in new[]
                 {
                     new JsonObject { ["action"] = "disable" },
                     new JsonObject { ["action"] = "disable", ["region"] = "UNKNOWN" },
                     new JsonObject { ["action"] = "disable", ["region"] = "cn" },
                     new JsonObject { ["action"] = "disable", ["region"] = "CN", ["unexpected"] = true },
                     new JsonObject { ["region"] = "TC" },
                     new JsonObject { ["region"] = "GLOBAL", ["action"] = true },
                     new JsonObject { ["region"] = "CN", ["action"] = "unknown" },
                 })
        {
            Assert.False(ContractSchema.Evaluate(
                "$defs/RequestEnvelope", ContractSchema.RequestEnvelope("MentorPool", invalid)).IsValid);
            Assert.Equal(ErrorCodes.BadRequest, (await client.SendAsync("MentorPool", invalid)).ErrorCode);
        }

        async Task<JsonObject> Query(string region, string action, string consent)
        {
            var payload = new JsonObject { ["region"] = region, ["action"] = action };
            ContractSchema.Validate("$defs/RequestEnvelope", ContractSchema.RequestEnvelope("MentorPool", payload), action);
            var answer = ContractSchema.Answered(await client.SendAsync("MentorPool", payload), action);
            Assert.Equal(region, answer["region"]!.GetValue<string>());
            Assert.Equal(consent, answer["consent"]!.GetValue<string>());
            Assert.Equal("bundled", answer["source"]!.GetValue<string>());
            var ids = answer["duties"]!.AsArray().Select(row => row!["content_id"]!.GetValue<int>()).ToArray();
            Assert.NotEmpty(ids);
            Assert.Equal(ids.Distinct().Order(), ids);
            return answer;
        }

        var first = await Query("TC", "browse", "ask");
        await Query("CN", "disable", "disabled");
        await Query("GLOBAL", "browse", "disabled");
        var offline = await Query("TC", "refresh", "disabled");
        Assert.Equal("blocked", offline["status"]!.GetValue<string>());
        Assert.True(JsonNode.DeepEquals(first["duties"], offline["duties"]));
    }

    [Fact]
    public void RootRejectsInvalidResponsesAndReservedRequestTypes()
    {
        var envelope = ContractSchema.RequestEnvelope("GetVersion", new JsonObject());
        bool Accepted() => ContractSchema.Evaluate(string.Empty, envelope).IsValid;

        envelope["ok"] = true;
        Assert.False(Accepted());
        envelope["payload"] = new JsonObject { ["collector_version"] = "1.0", ["protocol_version"] = 1 };
        Assert.True(Accepted());
        envelope["error"] = new JsonObject { ["code"] = "ERR_BAD_REQUEST", ["message"] = "invalid" };
        Assert.False(Accepted());
        envelope["ok"] = false;
        Assert.False(Accepted());
        envelope["payload"] = envelope["error"]!.DeepClone();
        Assert.True(Accepted());

        envelope["message_type"] = "Error";
        Assert.True(Accepted());
        envelope["ok"] = true;
        Assert.False(Accepted());
        envelope.Remove("error");
        envelope["message_type"] = "Event";
        envelope["payload"] = new JsonObject();
        Assert.False(Accepted());
        envelope.Remove("ok");
        Assert.False(Accepted());
        envelope["message_type"] = "Error";
        Assert.False(Accepted());
    }

    [Fact]
    public void EverySuccessBindingUsesThePublishedPayloadForItsMessage()
    {
        var definitions = ContractSchema.Root["$defs"]!;
        var bindings = definitions["SuccessPayloadBinding"]!["allOf"]!.AsArray().ToDictionary(
            rule => rule!["if"]!["properties"]!["message_type"]!["const"]!.GetValue<string>(),
            rule => rule!["then"]!["properties"]!["payload"]!["$ref"]!.GetValue<string>());
        Assert.Equal(ContractSchema.BusinessMessageTypes.Order(), bindings.Keys.Order());
        foreach (var (message, reference) in bindings)
        {
            Assert.Equal("#/$defs/ResponsePayloads/$defs/" + message, reference);
            Assert.Equal(reference, definitions["Responses"]![message]!["$ref"]!.GetValue<string>());
            Assert.NotNull(definitions["ResponsePayloads"]!["$defs"]![message]);
        }
    }

    [Fact]
    public void PublishedLikesMatchTheCommunityContentRootSchema()
    {
        var schema = JsonSchema.FromText(File.ReadAllText(RepositoryFiles.Find("contracts", "community-content-v1.schema.json")));
        var document = JsonNode.Parse(File.ReadAllText(RepositoryFiles.Find(
            "tests", "Fixtures", "shared-calibration", "community-likes.json")))!;
        Assert.True(schema.Evaluate(document).IsValid);

        var likes = document["likes"]!.AsObject();
        likes.First().Value!["count"] = -1;
        Assert.False(schema.Evaluate(document).IsValid);

        likes.Clear();
        Assert.True(schema.Evaluate(document).IsValid);
    }

    [Fact]
    public void ContractDeclaresAResponseSchemaForEveryBusinessMessage() =>
        Assert.Equal(
            ContractSchema.BusinessMessageTypes.OrderBy(name => name, StringComparer.Ordinal),
            ContractSchema.ResponseMessageTypes.OrderBy(name => name, StringComparer.Ordinal));

    [Fact]
    public void ContractDeclaresTheSameMessageTypesTheDispatcherAnswers() =>
        Assert.Equal(
            ContractSchema.BusinessMessageTypes.OrderBy(name => name, StringComparer.Ordinal),
            MessageDispatcher.KnownMessageTypes.OrderBy(name => name, StringComparer.Ordinal));

    [Fact]
    public void ContractDeclaresTheFrameSizeTheCodeEnforces()
    {
        var description = ContractSchema.Root["description"]!.GetValue<string>();
        Assert.Contains(
            FrameCodec.MaxFrameBytes.ToString(System.Globalization.CultureInfo.InvariantCulture),
            description,
            StringComparison.Ordinal);
    }

    [Fact]
    public void ContractDeclaresEveryErrorCodeTheCollectorCanReturn()
    {
        var declared = ContractSchema.DeclaredEnum("$defs", "ErrorPayload", "properties", "code", "enum");

        var implemented = typeof(ErrorCodes)
            .GetFields(System.Reflection.BindingFlags.Public | System.Reflection.BindingFlags.Static)
            .Where(field => field.IsLiteral && field.FieldType == typeof(string))
            .Select(field => (string)field.GetRawConstantValue()!)
            .ToHashSet(StringComparer.Ordinal);

        Assert.Equal(declared, implemented.OrderBy(code => code, StringComparer.Ordinal));
    }

    [Fact]
    public void ContractDeclaresEveryLiveEventKindTheBusEmits()
    {
        var declared = ContractSchema.DeclaredEnum("$defs", "LiveEvent", "properties", "kind", "enum");

        var emittedKinds = Enum.GetValues<LiveEventKind>().Select(LiveEventBus.KindToken);
        var emittedTypes = Enum.GetValues<LiveEventKind>().Select(LiveEventBus.SchemaEventType);

        Assert.Equal(declared, emittedKinds.Distinct().OrderBy(kind => kind, StringComparer.Ordinal));

        var declaredTypes = ContractSchema.DeclaredEnum("$defs", "LiveEvent", "properties", "event_type", "enum");
        Assert.All(emittedTypes, type => Assert.Contains(type, declaredTypes));
    }

    [Fact]
    public async Task RegionalRecords_RealPipeKeepsTcProgressAndFilterIndependent()
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();
        async Task<JsonObject> Send(string message, JsonObject payload) =>
            ContractSchema.Answered(await client.SendAsync(message, payload), message + " regional response");

        foreach (var (region, baseline) in new[] { ("CN", 100), ("TC", 20) })
        {
            var created = await Send("CreateManualRun", new JsonObject
            {
                ["region"] = region, ["result"] = "COMPLETED", ["contributes_to_goal"] = true,
                ["matched_at_utc"] = "2026-10-24T01:00:00.000Z",
                ["entered_at_utc"] = "2026-10-24T01:01:00.000Z",
                ["ended_at_utc"] = "2026-10-24T01:11:00.000Z",
                ["content_id"] = 5, ["job_id"] = 19, ["reason"] = "按区服补录测试",
            });
            Assert.Equal(region, created["run"]!["region"]!.GetValue<string>());
            var changed = await Send("UpdateAchievementBaseline", new JsonObject
            {
                ["region"] = region, ["baseline_completed_count"] = baseline, ["goal_count"] = 2000,
                ["baseline_effective_at"] = "2026-10-24T01:20:00.000Z", ["reason"] = "按区服设定基数",
            });
            Assert.Equal(region, changed["region"]!.GetValue<string>());
        }

        var all = await Send("GetDashboardStats", new JsonObject());
        var progress = all["achievements"]!.AsArray().ToDictionary(
            row => row!["region"]!.GetValue<string>(), row => row!["achievement_progress"]!.GetValue<int>());
        Assert.Equal(101, progress["CN"]);
        Assert.Equal(21, progress["TC"]);

        var tc = await Send("GetDashboardStats", new JsonObject
        {
            ["filter"] = new JsonObject { ["region"] = "TC", ["from_utc"] = "2027-01-01T00:00:00.000Z" },
        });
        Assert.Equal(0, tc["completed_count"]!.GetValue<int>());
        var tcAchievement = Assert.Single(tc["achievements"]!.AsArray())!;
        Assert.Equal("TC", tcAchievement["region"]!.GetValue<string>());
        Assert.Equal(21, tcAchievement["achievement_progress"]!.GetValue<int>());

        var page = await Send("QueryRuns", new JsonObject
        {
            ["filter"] = new JsonObject { ["region"] = "TC" }, ["page"] = 1, ["page_size"] = 10,
        });
        Assert.Equal("TC", Assert.Single(page["items"]!.AsArray())!["region"]!.GetValue<string>());
        var capture = await Send("UpdateCaptureSettings", new JsonObject { ["region_override"] = "TC" });
        Assert.Equal("TC", capture["region_override"]!.GetValue<string>());
    }

    [Theory]
    [InlineData("TC", true)]
    [InlineData("CN", true)]
    [InlineData("GLOBAL", true)]
    [InlineData("UNKNOWN", true)]
    [InlineData("TW", false)]
    [InlineData("tc", false)]
    public void RegionSchema_KeepsOneCanonicalTokenPerService(string region, bool accepted)
    {
        Assert.Equal(accepted, ContractSchema.Evaluate("$defs/Region", JsonValue.Create(region)).IsValid);
        Assert.Equal(accepted, ContractSchema.Evaluate("$defs/RunFilter",
            new JsonObject { ["region"] = region }).IsValid);
    }
}
