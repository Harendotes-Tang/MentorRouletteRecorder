using System.Text.Json.Nodes;

namespace MentorRecorder.Collector.IntegrationTests;

/// <summary>
/// Capture, validation, calibration and speech sentences over a real Named Pipe carry their
/// catalogue references beside the Chinese (contracts/collector-texts.md §2.1). Each reference is
/// rendered back with contracts/collector-texts.json and must give exactly the Chinese field, so
/// the companion is parallel to what an older Desktop shows; ContractSchemaTests checks the shapes.
/// </summary>
public sealed class CollectorTextRefIpcTests
{
    [Fact]
    public async Task GetStatus_CarriesAReferenceForEveryWarningAndTheNpcapHint()
    {
        await using var fixture = CaptureServerFixture.Start(CaptureFakes.NoGame(npcapInstalled: false));

        var status = (await fixture.CallAsync("GetStatus")).Require();

        // Npcap is missing, so its guidance is one of the warnings.
        var warnings = status["warnings"]!.AsArray();
        Assert.NotEmpty(warnings);
        var refs = status["warning_refs"]!.AsArray();
        CollectorTextCatalogue.AssertParallelList(warnings, refs);
        Assert.Contains(refs, item => item!["key"]!.GetValue<string>() == "capture.npcap.not_installed");

        var npcap = status["npcap"]!;
        Assert.Equal("capture.npcap.not_installed", npcap["install_hint_ref"]!["key"]!.GetValue<string>());
        CollectorTextCatalogue.AssertParallel(npcap["install_hint"], npcap["install_hint_ref"]);

        // No capture is running, so there is no hint and no reference either.
        var capture = status["capture"]!.AsObject();
        Assert.True(capture.ContainsKey("hint_ref"));
        Assert.Null(capture["hint"]);
        Assert.Null(capture["hint_ref"]);
    }

    [Fact]
    public async Task ListCaptureAdapters_CarriesTheInstallHintReference()
    {
        await using var fixture = CaptureServerFixture.Start(CaptureFakes.NoGame(npcapInstalled: false));

        var payload = (await fixture.CallAsync("ListCaptureAdapters")).Require();

        CollectorTextCatalogue.AssertParallel(payload["install_hint"], payload["install_hint_ref"]);
        Assert.Equal("capture.npcap.not_installed", payload["install_hint_ref"]!["key"]!.GetValue<string>());
    }

    [Fact]
    public async Task GetProtocolProfileStatus_CarriesTheMessageReference()
    {
        await using var fixture = CaptureServerFixture.Start(CaptureFakes.NoGame(npcapInstalled: true));

        var payload = (await fixture.CallAsync("GetProtocolProfileStatus")).Require();

        Assert.True(payload.ContainsKey("message_ref"));
        CollectorTextCatalogue.AssertParallel(payload["message"], payload["message_ref"]);
    }

    [Theory]
    [InlineData(false, "ERR_NPCAP_MISSING", "capture.npcap.not_installed")]
    [InlineData(true, "ERR_FFXIV_NOT_RUNNING", "capture.start.game_not_running")]
    public async Task StartCapture_RefusesWithAReferenceBesideTheMessage(bool npcapInstalled, string code, string key)
    {
        await using var fixture = CaptureServerFixture.Start(CaptureFakes.NoGame(npcapInstalled));

        var response = await fixture.CallAsync("StartCapture");

        Assert.False(response.Ok);
        Assert.Equal(code, response.ErrorCode);
        CollectorTextCatalogue.AssertRefusal(response, key);
    }

    [Fact]
    public async Task StopCapture_RefusesWithAReferenceBesideTheMessage()
    {
        await using var fixture = CaptureServerFixture.Start();

        CollectorTextCatalogue.AssertRefusal(await fixture.CallAsync("StopCapture"), "capture.stop.not_running");
    }

    [Fact]
    public async Task TheValidationStatusCarriesItsMessageReference()
    {
        await using var fixture = CaptureServerFixture.Start();

        var status = (await fixture.CallAsync("GetCaptureValidationStatus")).Require();

        Assert.Equal("capture.validation.idle", status["message_ref"]!["key"]!.GetValue<string>());
        CollectorTextCatalogue.AssertParallel(status["message"], status["message_ref"]);

        CollectorTextCatalogue.AssertRefusal(
            await fixture.CallAsync("StartCaptureValidation", new JsonObject { ["adapter_id"] = " " }),
            "capture.validation.adapter_id_invalid");
    }

    [Fact]
    public async Task CalibrationRefusalsCarryTheirReferences()
    {
        await using var fixture = CaptureServerFixture.Start();

        CollectorTextCatalogue.AssertRefusal(
            await fixture.CallAsync("ConfirmCalibration", new JsonObject { ["verdicts"] = new JsonArray() }),
            "calibration.verdicts_empty");
        CollectorTextCatalogue.AssertRefusal(
            await fixture.CallAsync("DiscardCalibration", new JsonObject
            {
                ["retire_local_profile"] = true,
                ["restore_local_profile"] = true,
            }),
            "calibration.discard_conflict");
    }

    [Fact]
    public async Task TheCuratedVoicesCarryLabelReferencesAndTheServicesOwnNamesDoNot()
    {
        await using var fixture = CaptureServerFixture.Start();

        var settings = (await fixture.CallAsync("GetSpeechSettings")).Require();

        var azure = settings["azure_voices"]!.AsArray();
        Assert.NotEmpty(azure);
        Assert.All(azure, voice =>
        {
            Assert.StartsWith("speech.voice.", voice!["label_ref"]!["key"]!.GetValue<string>(), StringComparison.Ordinal);
            CollectorTextCatalogue.AssertParallel(voice["label"], voice["label_ref"]);
        });
        Assert.Equal(
            "speech.voice.xiaoxiao",
            azure.Single(voice => voice!["name"]!.GetValue<string>() == "zh-CN-XiaoxiaoNeural")!["label_ref"]!["key"]!
                .GetValue<string>());

        // The OpenAI voices are labelled with their own names, which are not the catalogue's.
        Assert.All(settings["openai_voices"]!.AsArray(), voice => Assert.False(voice!.AsObject().ContainsKey("label_ref")));
    }

    // ----------------------------------------------------------------- import sentences ----
    // Import sentences over a real Named Pipe carry their catalogue references beside the Chinese
    // (contracts/collector-texts.md §2.1): the preview rows' `error_refs` / `warning_refs` and
    // the refusals' `message_ref`. Each reference renders back to exactly the Chinese an older
    // Desktop shows. The `ImportCalibrationCode` answers' references are held by
    // SharedCalibrationIpcTests, which sends the same requests.

    [Fact]
    public async Task PreviewRowsCarryReferencesParallelToTheirErrorsAndWarnings()
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();

        var preview = (await client.SendAsync("PreviewRunImport", new JsonObject
        {
            ["source_kind"] = "SCREENSHOT", ["time_zone"] = "+08:00", ["source_name"] = "synthetic",
            ["rows"] = new JsonArray(
                new JsonObject
                {
                    ["duty_name"] = "合成截图副本", ["reflection_text"] = "合成截图心得",
                    ["source_recorded_at"] = "2026-10-08 20:30:00", ["warnings"] = new JsonArray("需要核对职业"),
                },
                new JsonObject { ["duty_name"] = "合成截图副本", ["matched_at_utc"] = "2026-10-08" }),
        })).Require();
        ContractSchema.Validate("$defs/Responses/PreviewRunImport", preview, "import preview with references");

        var rows = preview["rows"]!.AsArray();
        foreach (var row in rows)
        {
            AssertParallelAllowingVerbatim(row!["errors"], row["error_refs"]);
            AssertParallelAllowingVerbatim(row["warnings"], row["warning_refs"]);
        }

        var warnings = rows[0]!["warning_refs"]!.AsArray();
        Assert.Contains(warnings, item => item is not null && CollectorTextCatalogue.Key(item) == "import.warning.result_defaulted");
        Assert.Null(warnings[^1]);
        var error = Assert.Single(rows[1]!["error_refs"]!.AsArray());
        Assert.Equal("import.row.time_date_only", CollectorTextCatalogue.Key(error));
        Assert.Equal("import.time_field.matched", CollectorTextCatalogue.Key(error!["args"]!["field"]));
    }

    [Fact]
    public async Task AnUnreadableSourceAndACommitRefusalCarryTheirReferences()
    {
        await using var fixture = ServerFixture.Start();
        await using var client = await fixture.ConnectAsync();

        var unreadable = await client.SendAsync("PreviewRunImport", new JsonObject { ["source_kind"] = "JSON", ["text"] = "{}" });
        CollectorTextCatalogue.AssertRefusal(unreadable, "import.source.unreadable");
        Assert.Equal("import.json.not_array", CollectorTextCatalogue.Key(unreadable.Payload["message_ref"]!["args"]!["detail"]));
        ContractSchema.Validate("$defs/ErrorPayload", unreadable.Payload, "unreadable import source");

        var header = await client.SendAsync("PreviewRunImport", new JsonObject
        {
            ["source_kind"] = "PASTE", ["text"] = "\"副本\"x\tnote\r\n合成\t备注",
        });
        CollectorTextCatalogue.AssertRefusal(header, "import.source.unreadable");
        Assert.Equal("import.table.header_invalid", CollectorTextCatalogue.Key(header.Payload["message_ref"]!["args"]!["detail"]));

        var refused = await client.SendAsync("CommitRunImport", new JsonObject
        {
            ["preview_id"] = Guid.NewGuid().ToString("D"), ["row_numbers"] = new JsonArray(1), ["confirm_own_records"] = false,
        });
        CollectorTextCatalogue.AssertRefusal(refused, "import.commit.own_records_required");
    }

    /// <summary>As long and in the same order; a null entry is a sentence the catalogue does not word, such as the source's own.</summary>
    private static void AssertParallelAllowingVerbatim(JsonNode? chinese, JsonNode? references)
    {
        var texts = Assert.IsType<JsonArray>(chinese);
        var refs = Assert.IsType<JsonArray>(references);
        Assert.Equal(texts.Count, refs.Count);
        for (var i = 0; i < texts.Count; i++)
        {
            if (refs[i] is { } reference)
            {
                Assert.Equal(texts[i]!.GetValue<string>(), CollectorTextCatalogue.Render(reference));
            }
        }
    }
}
