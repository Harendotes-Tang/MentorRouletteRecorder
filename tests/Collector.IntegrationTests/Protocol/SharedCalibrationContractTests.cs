using System.Text.Json.Nodes;
using Json.Schema;
using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Protocol.Sharing;

namespace MentorRecorder.Collector.IntegrationTests;

/// <summary>
/// The shared-calibration shapes the Collector writes, taken straight from the renderers and
/// held against contracts/ipc-v1.schema.json, including the success shapes a pipe test on a
/// machine with no game cannot reach. Every token the Collector can write is checked against
/// the enums the contract declares.
/// </summary>
public sealed class SharedCalibrationContractTests
{
    private static readonly DateTimeOffset At = new(2026, 9, 15, 12, 0, 0, TimeSpan.Zero);

    /// <summary>Something in every field, every candidate status and every source outcome.</summary>
    private static SharedCalibrationSnapshot Everything()
    {
        var criteria = new[]
        {
            new SharedCriterion(CalibratedShape.PopName, SharedVerdict.Pass, "排本与弹窗对上了。"),
            new SharedCriterion(CalibratedShape.ZoneName, SharedVerdict.Contradicted, "两次登录都没有见到这条换区报文。", 2),
        };
        var matchSources = Enum.GetValues<CalibrationMatchSource>();
        // Plan §20.5: every combination of the consensus fields, the longest dispute included.
        var candidates = Enum.GetValues<SharedCandidateStatus>()
            .Select((status, index) => new SharedCandidateSummary(
                (index + 1).ToString("x12"), index % 2 == 0 ? SharedCandidateSource.Downloaded : null,
                index == 0 ? null : matchSources[index % matchSources.Length], status, SharedVerdict.Wait, criteria, index % 3 == 0)
            {
                Disputed = index == 1 ? SharedCandidateConsensus.Fields : index % 2 == 0 ? new[] { CalibratedShape.PopName } : Array.Empty<string>(),
                Preferred = index % 2 == 1,
                LocalShapePrior = (index % 3) switch { 0 => (bool?)null, 1 => true, _ => false },
            })
            .ToArray();
        var sources = Enum.GetValues<SharedCalibrationSource>();
        var attempts = Enum.GetValues<SharedFetchOutcome>()
            .Select((outcome, index) => new SharedSourceAttempt(sources[index % sources.Length], outcome, 404, "DETAIL"))
            .Take(8)
            .ToArray();
        return new SharedCalibrationSnapshot(
            SharedCalibrationPhase.Rejected, candidates, SharedFetchStatus.CodesUnavailable, attempts,
            "cn.2026.09.01.0000.0000.shared", At, "INTERNAL:IOException")
        {
            UserRejected = true,
            LastSentAtUtc = At,
            LastSentStatus = SharedFetchStatus.Ok,
            Recheck = new SharedRecheckRecord(At, SharedFetchStatus.Ok, SharedRecheckReason.SharedInUse),
        };
    }

    private static string[] Tokens<TEnum>()
        where TEnum : struct, Enum =>
        EnumWire<TEnum>.AllTokens.Order(StringComparer.Ordinal).ToArray();

    [Fact]
    public void CalibrationStatusWithTheSharedPartMatchesTheContractAndStillDoesWithoutIt()
    {
        var status = CalibrationWire.Status(CalibrationStatusSnapshot.Idle with { Shared = Everything() });

        ContractSchema.Validate("$defs/CalibrationStatus", status, "calibration status with everything shared");
        ContractSchema.Validate("$defs/CalibrationStatus", CalibrationWire.Status(CalibrationStatusSnapshot.Idle), "idle calibration status");
        var older = status.DeepClone().AsObject();
        Assert.True(older.Remove("shared"));
        ContractSchema.Validate("$defs/CalibrationStatus", older, "calibration status from a Collector before shared calibration");

        // A Collector up to 1.7.2 sends candidates without the consensus fields.
        var beforeConsensus = status.DeepClone().AsObject();
        foreach (var candidate in beforeConsensus["shared"]!["candidates"]!.AsArray())
        {
            Assert.True(candidate!.AsObject().Remove("disputed"));
            Assert.True(candidate.AsObject().Remove("preferred"));
            Assert.True(candidate.AsObject().Remove("shape_prior"));
        }

        ContractSchema.Validate("$defs/CalibrationStatus", beforeConsensus, "calibration status from a Collector before the consensus");
    }

    [Fact]
    public void RecoveringSharedStateRequiresTheEntireConfirmationAndLeavesEmptyChecksCompatible()
    {
        var token = new string('b', 64);
        var snapshot = CalibrationStatusSnapshot.Idle with { Shared = Everything() with { StateRecoveryToken = token } };
        var status = CalibrationWire.Status(snapshot)["shared"]!.AsObject();
        ContractSchema.Validate("$defs/SharedCalibrationStatus", status, "local recovery offered");
        Assert.False(CalibrationWire.Report(snapshot)["shared"]!.AsObject().ContainsKey("state_recovery_token"));
        Assert.False(CalibrationWire.Status(CalibrationStatusSnapshot.Idle)["shared"]!.AsObject().ContainsKey("state_recovery_token"));
        var request = new JsonObject
        {
            ["reset_unreadable"] = true, ["region"] = "TC", ["game_build"] = "2026.09.08.0000.0000",
            ["state_recovery_token"] = status["state_recovery_token"]!.GetValue<string>(),
        };
        ContractSchema.Validate("$defs/CheckSharedCalibrationRequest", new JsonObject(), "ordinary check");
        ContractSchema.Validate("$defs/CheckSharedCalibrationRequest", request, "confirmed recovery");
        foreach (var key in request.Select(item => item.Key))
        {
            var missing = request.DeepClone().AsObject();
            Assert.True(missing.Remove(key));
            Assert.False(ContractSchema.Evaluate("$defs/CheckSharedCalibrationRequest", missing).IsValid);
        }
        request["state_recovery_token"] = token.ToUpperInvariant();
        Assert.False(ContractSchema.Evaluate("$defs/CheckSharedCalibrationRequest", request).IsValid);
    }

    [Fact]
    public void TheConsensusFieldsAreDeclaredWithTheMessageNamesTheyCarry()
    {
        var candidate = ContractSchema.Root["$defs"]!["SharedCalibrationCandidate"]!["properties"]!;

        Assert.Equal(
            SharedCandidateConsensus.Fields.Order(StringComparer.Ordinal),
            ContractSchema.DeclaredEnum("$defs", "SharedCalibrationCandidate", "properties", "disputed", "items", "enum"));
        Assert.Equal("boolean", candidate["preferred"]!["type"]!.GetValue<string>());
        Assert.NotNull(candidate["shape_prior"]);
        Assert.DoesNotContain("disputed", ContractSchema.Root["$defs"]!["SharedCalibrationCandidate"]!["required"]!.AsArray()
            .Select(item => item!.GetValue<string>()));
    }

    [Fact]
    public void EverySuccessShapeOfTheSharedCalibrationMessagesMatchesTheContract()
    {
        const string code = ShareCode.Prefix + "XY_LasMwEEX";
        var sha = new string('a', 64);
        foreach (var basis in Enum.GetValues<SharedShareBasis>())
        {
            var (url, inUrl) = SharedCalibrationIssueLink.For(Region.Cn, "2026.09.01.0000.0000", code, basis);
            var form = url[..url.IndexOf("&code=", StringComparison.Ordinal)];

            foreach (var shareCode in new[] { new SharedShareCode(code, sha, url, inUrl, basis), new SharedShareCode(code, sha, form, false, basis) })
            {
                var response = SharedCalibrationHandlers.ShareCodeResponse(shareCode);
                Assert.Equal(EnumWire<SharedShareBasis>.Format(basis), response["basis"]!.GetValue<string>());
                ContractSchema.Validate("$defs/Responses/GetCalibrationShareCode", response, "share code " + basis);

                // A Collector up to 1.7.2 answers without the basis.
                Assert.True(response.Remove("basis"));
                ContractSchema.Validate("$defs/Responses/GetCalibrationShareCode", response, "share code without a basis");
            }
        }

        foreach (var imported in new[]
                 {
                     new SharedImportResult(SharedImportOutcome.Applied, null, CollectorTexts.SharingImportApplied(), sha),
                     new SharedImportResult(SharedImportOutcome.NotApplicable, "OTHER_BUILD",
                         CollectorTexts.SharingImportOtherBuild("2026.09.01.0000.0000", "2026.09.08.0000.0000"), sha),
                     new SharedImportResult(SharedImportOutcome.Malformed, "E_SHARE_CODE_BASE64",
                         CollectorTexts.SharingImportNotImported(CollectorTexts.SharingCodeTruncated())),
                 })
        {
            var response = SharedCalibrationHandlers.ImportResponse(imported);
            ContractSchema.Validate("$defs/Responses/ImportCalibrationCode", response, "import");
            CollectorTextCatalogue.AssertParallel(response["message"], response["message_ref"]);

            // A Collector before 2026-10-15 answers without the reference.
            Assert.True(response.Remove("message_ref"));
            ContractSchema.Validate("$defs/Responses/ImportCalibrationCode", response, "import without a reference");
        }

        foreach (var rejected in new[] { new SharedRejectResult("cn.2026.09.01.0000.0000.shared", 3), new SharedRejectResult(null, 0) })
        {
            ContractSchema.Validate("$defs/Responses/RejectSharedCalibration", SharedCalibrationHandlers.RejectResponse(rejected), "reject");
        }

        Assert.All(EnumWire<SharedCheckOutcome>.AllTokens, token => ContractSchema.Validate(
            "$defs/Responses/CheckSharedCalibration", SharedCalibrationHandlers.OutcomeResponse(token), token));
        foreach (var outcome in Enum.GetValues<SharedCheckOutcome>())
        {
            var plain = SharedCalibrationHandlers.CheckResponse(new SharedCheckAnswer(outcome));
            ContractSchema.Validate("$defs/Responses/CheckSharedCalibration", plain, "check " + outcome);
            Assert.False(plain.ContainsKey("message"));
            Assert.False(plain.ContainsKey("message_ref"));
        }

        // Re-review 2026-10-21, RV5-5: a check refused because the records cannot be read says so.
        var unreadable = SharedCalibrationHandlers.CheckResponse(
            new SharedCheckAnswer(SharedCheckOutcome.NotNeeded, CollectorTexts.SharingCheckStateUnreadable()));
        ContractSchema.Validate("$defs/Responses/CheckSharedCalibration", unreadable, "check, records unreadable");
        Assert.Equal("NOT_NEEDED", unreadable["outcome"]!.GetValue<string>());
        Assert.Equal("sharing.check.state_unreadable", unreadable["message_ref"]!["key"]!.GetValue<string>());
        CollectorTextCatalogue.AssertParallel(unreadable["message"], unreadable["message_ref"]);
        Assert.All(EnumWire<SharedConsentOutcome>.AllTokens, token => ContractSchema.Validate(
            "$defs/Responses/AcceptSharedQueueInference", SharedCalibrationHandlers.OutcomeResponse(token), token));
    }

    [Fact]
    public void TheContractDeclaresEveryTokenTheCollectorWrites()
    {
        Assert.Equal(Tokens<SharedCalibrationPhase>(), ContractSchema.DeclaredEnum("$defs", "SharedCalibrationPhase", "enum"));
        Assert.Equal(Tokens<SharedCandidateStatus>(), ContractSchema.DeclaredEnum("$defs", "SharedCandidateStatus", "enum"));
        Assert.Equal(Tokens<SharedVerdict>(), ContractSchema.DeclaredEnum("$defs", "SharedVerdict", "enum"));
        Assert.Equal(Tokens<SharedFetchStatus>(), ContractSchema.DeclaredEnum("$defs", "SharedFetchStatus", "enum"));
        Assert.Equal(Tokens<SharedRecheckReason>(), ContractSchema.DeclaredEnum("$defs", "SharedRecheckReason", "enum"));
        Assert.Equal(Tokens<SharedCalibrationSource>(), ContractSchema.DeclaredEnum("$defs", "SharedCalibrationSource", "enum"));
        Assert.Equal(Tokens<SharedFetchOutcome>(), ContractSchema.DeclaredEnum("$defs", "SharedFetchOutcome", "enum"));
        Assert.Equal(Tokens<CalibrationMatchSource>(), ContractSchema.DeclaredEnum("$defs", "CalibrationMatchSource", "enum"));
        Assert.Equal(Tokens<SharedCandidateSource>(), ContractSchema.DeclaredEnum("$defs", "SharedCalibrationCandidate", "properties", "source", "enum"));
        Assert.Equal(Tokens<SharedCheckOutcome>(), ContractSchema.DeclaredEnum("$defs", "ResponsePayloads", "$defs", "CheckSharedCalibration", "properties", "outcome", "enum"));
        Assert.Equal(Tokens<SharedConsentOutcome>(), ContractSchema.DeclaredEnum("$defs", "ResponsePayloads", "$defs", "AcceptSharedQueueInference", "properties", "outcome", "enum"));
        Assert.Equal(Tokens<SharedImportOutcome>(), ContractSchema.DeclaredEnum("$defs", "ResponsePayloads", "$defs", "ImportCalibrationCode", "properties", "outcome", "enum"));
        Assert.Equal(Tokens<SharedShareBasis>(), ContractSchema.DeclaredEnum("$defs", "ResponsePayloads", "$defs", "GetCalibrationShareCode", "properties", "basis", "enum"));
        Assert.Equal(new[] { "CALIBRATED", "VERIFIED" }, Tokens<SharedShareBasis>());
        Assert.Equal(
            new[] { "NOT_LOCAL", "NOT_SHAREABLE", "NO_PROFILE", "SHARED", "SHARED_NOT_PROVEN" }, Tokens<SharedShareCodeRefusal>());

        var origins = ContractSchema.DeclaredEnum("$defs", "CaptureStatus", "properties", "profile_origin", "enum");
        Assert.All(Enum.GetValues<ProfileOrigin>(), origin => Assert.Contains(CalibrationWire.Origin(origin) ?? "UNMAPPED", origins));
    }

    // ------------------------------------------------------------------ the public evidence document

    private static readonly Lazy<JsonSchema> EvidenceSchema = new(() => JsonSchema.FromText(File.ReadAllText(
        Path.Combine(ContractSchema.RepositoryRoot, "contracts", "calibration-evidence-v1.schema.json"))), isThreadSafe: true);

    private static readonly object EvidenceEvaluation = new();

    /// <summary>
    /// Audit 2026-11-03, N1-5: the evidence document the Collector hands to the public repository, written by the receipt
    /// store and <c>CalibrationEvidenceDocument.Serialize()</c> exactly as a player's machine writes it - eight sessions at
    /// most, every field and verdict, every region - is valid against contracts/calibration-evidence-v1.schema.json, the one
    /// schema the repository's intake reads; and so is every document of the receipts file the store keeps on disk. The
    /// types are internal and reached by reflection, so a renamed member fails here rather than silently checking nothing.
    /// </summary>
    [Fact]
    public void TheEvidenceDocumentTheCollectorWritesIsValidAgainstTheEvidenceSchema()
    {
        using var root = TempDirectory.Reserve("Evidence", strict: true);
        var store = new CalibrationEvidenceReceiptStore(root.Path);
        var fields = new[] { "zone", "territory", "job", "match" };
        var verdicts = new[] { "PASS", "CONTRADICT", "WAIT" };
        foreach (var (region, index) in new[] { "CN", "GLOBAL", "TC" }.Select((region, index) => (region, index)))
        {
            var target = Evidence("CalibrationEvidenceTarget", region, "2026.10.28.0000.0000", "shared-template-" + region.ToLowerInvariant(),
                new string((char)('a' + index), 64), new string((char)('d' + index), 64), index);
            for (var session = 0; session < 9; session++)
            {
                var checks = Array.CreateInstance(EvidenceType("CalibrationEvidenceCheck"), fields.Length - session % 2);
                for (var check = 0; check < checks.Length; check++)
                {
                    checks.SetValue(Evidence("CalibrationEvidenceCheck", fields[check], verdicts[(check + session) % verdicts.Length]), check);
                }

                var health = Evidence("CalibrationEvidenceHealth", "NONE", (int?)0, 0L, 0L, 0L, false);
                var frozen = Evidence("CalibrationEvidenceSession", Guid.NewGuid().ToString("D"), true, health, checks);
                Assert.True((bool)Invoke(store, "Append", target, frozen)!, "the store refused a session it should keep");
            }

            var document = Invoke(store, "Find", target);
            Assert.NotNull(document);
            var json = JsonNode.Parse((string)Invoke(document!, "Serialize")!)!;
            Assert.Equal(8, json["sessions"]!.AsArray().Count);
            AssertValidEvidence(json, "evidence for " + region);

            // Not vacuous: one field the schema does not declare is refused.
            var widened = json.DeepClone();
            widened["sessions"]![0]!["connection_tag"] = "0";
            Assert.False(EvaluateEvidence(widened).IsValid, "the evidence schema accepted a field it does not declare");
        }

        var receipts = JsonNode.Parse(File.ReadAllText(root.Combine("receipts.json")))!.AsArray();
        Assert.Equal(3, receipts.Count);
        Assert.All(receipts, receipt => AssertValidEvidence(receipt, "a stored receipt"));
    }

    private static Type EvidenceType(string name) =>
        typeof(CalibrationEvidenceReceiptStore).Assembly.GetType("MentorRecorder.Collector.Protocol.Sharing." + name)
        ?? throw new InvalidOperationException(name + " has been renamed; update this test rather than deleting it.");

    private static object Evidence(string name, params object?[] arguments) =>
        Activator.CreateInstance(EvidenceType(name), System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.Public |
            System.Reflection.BindingFlags.NonPublic, null, arguments, null)!;

    private static object? Invoke(object target, string method, params object?[] arguments) =>
        (target.GetType().GetMethod(method, System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.Public |
            System.Reflection.BindingFlags.NonPublic)
         ?? throw new InvalidOperationException(method + " has been renamed; update this test rather than deleting it."))
        .Invoke(target, arguments);

    private static EvaluationResults EvaluateEvidence(JsonNode? instance)
    {
        lock (EvidenceEvaluation)
        {
            return EvidenceSchema.Value.Evaluate(instance, new EvaluationOptions { OutputFormat = OutputFormat.List });
        }
    }

    private static void AssertValidEvidence(JsonNode? instance, string what)
    {
        var results = EvaluateEvidence(instance);
        Assert.True(results.IsValid, what + " does not match calibration-evidence-v1.schema.json: " + string.Join("; ",
            (results.Details ?? Array.Empty<EvaluationResults>()).Where(detail => detail.HasErrors)
            .SelectMany(detail => detail.Errors!.Select(error => detail.InstanceLocation + " " + error.Key + ": " + error.Value))) +
            "\n" + instance?.ToJsonString());
    }
}
