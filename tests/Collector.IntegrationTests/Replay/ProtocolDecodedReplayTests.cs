using System.Globalization;
using System.Security.Cryptography;
using System.Text.Json.Nodes;
using Microsoft.Data.Sqlite;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Time;
using MentorRecorder.Collector.Replay;
using MentorRecorder.Collector.Storage;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.IntegrationTests;

/// <summary>
/// Every decoded fixture replayed through the real parser, the real state machine and a real
/// database. The expected outcome of each one is written out by hand from
/// docs/protocol-profile-format.md and docs/state-machine.md rather than copied from what the
/// code happens to produce, so a change in parsing behaviour has to be argued for here first.
/// </summary>
public sealed class ProtocolDecodedReplayTests
{
    /// <summary>What one decoded fixture is expected to produce.</summary>
    /// <param name="Fixture">Fixture id and file stem.</param>
    /// <param name="FinalState">State the machine must end in.</param>
    /// <param name="RunCount">Runs the replay must have touched.</param>
    /// <param name="AttemptCount">Expected attempt_count.</param>
    /// <param name="CompletedCount">Expected completed_count.</param>
    /// <param name="Results">Expected result of each run, in creation order.</param>
    /// <param name="ParseOk">Messages that must have produced a semantic event.</param>
    /// <param name="ParseFailed">Messages that must have been refused.</param>
    /// <param name="ParserDuplicates">Messages the parser must have seen as repeats.</param>
    /// <param name="ErrorCode">Refusal code the fixture is built to trigger, when any.</param>
    /// <param name="BuildMatched">Whether the fixture build matches the profile build.</param>
    /// <param name="ParserIgnored">Messages of an undeclared opcode the parser must have ignored.</param>
    /// <param name="Profile">Invented profile the fixture is replayed against.</param>
    public sealed record Expectation(
        string Fixture,
        RunState FinalState,
        int RunCount,
        int AttemptCount,
        int CompletedCount,
        RunResult[] Results,
        long ParseOk,
        long ParseFailed,
        long ParserDuplicates = 0,
        string? ErrorCode = null,
        bool BuildMatched = true,
        long ParserIgnored = 0,
        string Profile = "synthetic-v1");

    private static readonly Expectation[] Expectations =
    {
        // Pop, zone, job, victory: the only path to COMPLETED.
        new("synthetic_complete", RunState.Completed, 1, 1, 1,
            new[] { RunResult.Completed }, ParseOk: 4, ParseFailed: 0),

        // Leaving the zone without a victory can only ever be LEFT_OR_ABANDONED.
        new("synthetic_left", RunState.LeftOrAbandoned, 1, 1, 0,
            new[] { RunResult.LeftOrAbandoned }, ParseOk: 4, ParseFailed: 0),

        // No entry means no attempt, so this never reaches a rate denominator.
        new("synthetic_cancelled", RunState.CancelledBeforeEntry, 1, 0, 0,
            new[] { RunResult.CancelledBeforeEntry }, ParseOk: 2, ParseFailed: 0),

        // Both messages parse; neither creates anything, because the roulette is not ours.
        new("synthetic_non_mentor", RunState.Idle, 0, 0, 0,
            Array.Empty<RunResult>(), ParseOk: 2, ParseFailed: 0),

        // Seven messages parse, three of them repeat, and one run comes out.
        new("synthetic_duplicates", RunState.Completed, 1, 1, 1,
            new[] { RunResult.Completed }, ParseOk: 7, ParseFailed: 0, ParserDuplicates: 3),

        // A wrong length is refused outright: no entry, so the run stays matched and is not
        // an attempt. The state machine never saw the message at all.
        new("synthetic_len_mismatch", RunState.MentorMatched, 1, 0, 0,
            new[] { RunResult.Unknown }, ParseOk: 2, ParseFailed: 1, ErrorCode: "E_LEN_MISMATCH"),

        // A field that would read past a short payload is refused, so the duty never ends: the
        // run is still in flight when the replay stops, and a run in flight is not an attempt yet
        // (docs/statistics-definitions.md section 0).
        new("synthetic_offset_oob", RunState.EnteredDuty, 1, 0, 0,
            new[] { RunResult.Unknown }, ParseOk: 2, ParseFailed: 1, ErrorCode: "E_OFFSET_OOB"),

        // An undeclared opcode is counted as ignored, not refused; the run completes normally.
        new("synthetic_unknown_opcode", RunState.Completed, 1, 1, 1,
            new[] { RunResult.Completed }, ParseOk: 3, ParseFailed: 0, ParserIgnored: 1),

        // roulette_id = 0 violates the declared constraint, so no run is ever created.
        new("synthetic_constraint_fail", RunState.Idle, 0, 0, 0,
            Array.Empty<RunResult>(), ParseOk: 1, ParseFailed: 1, ErrorCode: "E_FIELD_CONSTRAINT"),

        // A different client build removes the profile entirely: everything is refused.
        new("synthetic_build_mismatch", RunState.Idle, 0, 0, 0,
            Array.Empty<RunResult>(), ParseOk: 0, ParseFailed: 3,
            ErrorCode: "E_PROFILE_UNSUPPORTED", BuildMatched: false),

        // The CN shape: five messages parse, the entry marker names nothing, and the run
        // still ends up naming its duty because of the territory announcement before it.
        // The second zone change ends it. The profile declares no DUTY_RESULT and is bound like
        // a live CN profile: it can see a clear but not its absence, so an exit without a clear
        // closes as UNKNOWN pending review rather than LEFT_OR_ABANDONED
        // (docs/state-machine.md section 3.10).
        new("synthetic_territory_duty", RunState.UnknownFinalState, 1, 1, 0,
            new[] { RunResult.Unknown }, ParseOk: 5, ParseFailed: 0,
            Profile: "synthetic-cn-shape-v1"),

        // The observed CN timeline at the trace's times: login zone change, login job, mentor
        // pop, territory, entry, seven director messages on an undeclared opcode, the exit.
        // Five declared messages and the exit parse; of the seven director messages three are
        // signals - the commencement, the first remaining-time report and the clear (a victory) -
        // and the four near misses are ignored. The clear completes the run; the exit finds the
        // machine terminal, collapses it to IDLE and is ignored.
        new("synthetic_duty_clear", RunState.Idle, 1, 1, 1,
            new[] { RunResult.Completed }, ParseOk: 9, ParseFailed: 0, ParserIgnored: 4,
            Profile: "synthetic-cn-shape-v1"),

        // The same duty without the clear and the two director messages that follow it: an
        // exit without the clear proves nothing, so it closes as UNKNOWN pending review.
        new("synthetic_duty_no_clear", RunState.UnknownFinalState, 1, 1, 0,
            new[] { RunResult.Unknown }, ParseOk: 8, ParseFailed: 0, ParserIgnored: 2,
            Profile: "synthetic-cn-shape-v1"),

        // The same duty joined in progress: no commencement, two remaining-time reports and the
        // clear are the signals, the four near misses are ignored. The first report marks the run
        // as joined in progress; the clear still completes it (docs/state-machine.md section 3.14).
        new("synthetic_duty_joined", RunState.Idle, 1, 1, 1,
            new[] { RunResult.Completed }, ParseOk: 9, ParseFailed: 0, ParserIgnored: 4,
            Profile: "synthetic-cn-shape-v1"),
    };

    /// <summary>Expectations as xunit theory data.</summary>
    public static TheoryData<string> FixtureNames
    {
        get
        {
            var data = new TheoryData<string>();
            foreach (var expectation in Expectations)
            {
                data.Add(expectation.Fixture);
            }

            return data;
        }
    }

    private static string FixturePath(string name) =>
        Path.Combine(AppContext.BaseDirectory, "Fixtures", "decoded", name + ".decoded.json");

    private static string ProfilePath => ProfilePathFor("synthetic-v1");

    /// <summary>Path of one invented profile in the build output.</summary>
    /// <param name="profileId">Profile identifier and file stem.</param>
    private static string ProfilePathFor(string profileId) => Path.Combine(
        AppContext.BaseDirectory, "protocol-profiles", "synthetic", profileId + ".json");

    [Theory]
    [MemberData(nameof(FixtureNames))]
    public void DecodedReplayProducesTheHandComputedOutcome(string name)
    {
        var expected = Expectations.Single(row => row.Fixture == name);

        using var temp = TempDirectory.Reserve("DecodedIt");
        var result = DecodedReplayRunner.Run(
            FixturePath(name), ProfilePathFor(expected.Profile), temp.Combine("replay.db"));

        Assert.Equal(expected.BuildMatched, result.BuildMatched);
        Assert.Equal(expected.FinalState, result.FinalState);
        Assert.Equal(expected.RunCount, result.Runs.Count);
        Assert.Equal(expected.Results, result.Runs.Select(run => run.Result));
        Assert.Equal(expected.AttemptCount, result.Statistics.AttemptCount);
        Assert.Equal(expected.CompletedCount, result.Statistics.CompletedCount);
        Assert.Equal(expected.ParseOk, result.Parser.ParseOk);
        Assert.Equal(expected.ParseFailed, result.Parser.ParseFailed);
        Assert.Equal(expected.ParserDuplicates, result.Parser.Duplicates);
        Assert.Equal(expected.ParserIgnored, result.Parser.Ignored);
        Assert.Equal(expected.RunCount, result.Writes.RunsCreated);
        Assert.Equal(expected.RunCount, result.Writes.RevisionsAppended);

        if (expected.ErrorCode is null)
        {
            Assert.Empty(result.Parser.Errors);
        }
        else
        {
            Assert.Contains(result.Parser.Errors, error => error.Code == expected.ErrorCode);
        }
    }

    [Theory]
    [MemberData(nameof(FixtureNames))]
    public void ReplayingTheSameFixtureTwiceWritesNothingTheSecondTime(string name)
    {
        var expected = Expectations.Single(row => row.Fixture == name);
        using var temp = TempDirectory.Reserve("DecodedIt");
        var databasePath = temp.Combine("replay.db");

        var profile = ProfilePathFor(expected.Profile);
        var first = DecodedReplayRunner.Run(FixturePath(name), profile, databasePath);
        int StoredErrors()
        {
            using var database = SqliteDatabase.Open(databasePath, SystemClock.Instance);
            return new ParserErrorRepository(database, SystemClock.Instance).Count();
        }
        var firstErrors = StoredErrors();
        Assert.Equal(first.Parser.Errors.Sum(error => error.Count), firstErrors);
        var second = DecodedReplayRunner.Run(FixturePath(name), profile, databasePath);

        Assert.Equal(firstErrors, StoredErrors());
        Assert.Equal(first.Parser.ParseFailed, second.Parser.ParseFailed);
        Assert.Equal(first.Runs, second.Runs);
        Assert.Equal(0, second.Writes.RunsCreated);
        Assert.Equal(0, second.Writes.EventsAppended);
        Assert.Equal(expected.AttemptCount, second.Statistics.AttemptCount);
        Assert.Equal(expected.CompletedCount, second.Statistics.CompletedCount);
        Assert.Equal(expected.RunCount > 0, second.Writes.IdempotentReplay);
    }

    [Theory]
    [InlineData(0)]
    [InlineData(3)]
    public void EventWriteFailureRollsBackTheWholeReplayAndAllowsRetry(int accepted)
    {
        using var temp = new TempDirectory("DecodedIt");
        var path = temp.Combine("replay.db");
        var fixture = FixturePath("synthetic_complete");
        using var database = SqliteDatabase.Open(path, SystemClock.Instance);
        using var command = database.CreateCommand();
        command.CommandText = FormattableString.Invariant($"""
            CREATE TRIGGER reject_event BEFORE INSERT ON run_events
            WHEN (SELECT COUNT(*) FROM run_events) = {accepted}
            BEGIN SELECT RAISE(ABORT, 'replay event refused'); END;
            """);
        command.ExecuteNonQuery();

        var failure = Assert.Throws<SqliteException>(() => DecodedReplayRunner.Run(fixture, ProfilePath, path));
        Assert.Contains("replay event refused", failure.Message);
        command.CommandText = """
            SELECT (SELECT COUNT(*) FROM capture_sessions) + (SELECT COUNT(*) FROM mentor_runs)
                 + (SELECT COUNT(*) FROM run_events) + (SELECT COUNT(*) FROM run_revisions)
                 + (SELECT COUNT(*) FROM parser_errors)
                 + (SELECT COUNT(*) FROM application_settings WHERE key LIKE 'replay.input.%')
            """;
        Assert.Equal(0L, command.ExecuteScalar());

        command.CommandText = "DROP TRIGGER reject_event";
        command.ExecuteNonQuery();
        var retry = DecodedReplayRunner.Run(fixture, ProfilePath, path);
        Assert.Equal(4, retry.Writes.EventsAppended);
        Assert.Equal(1, retry.Writes.RevisionsAppended);
        Assert.Equal(0, retry.Parser.ParseFailed);
        Assert.Equal(RunResult.Completed, Assert.Single(retry.Runs).Result);
    }

    [Fact]
    public void ChangedDecodedInputCannotReuseACompletedRun()
    {
        using var temp = new TempDirectory("DecodedIt");
        var path = temp.Combine("replay.db");
        var fixture = FixturePath("synthetic_complete");
        var original = DecodedReplayRunner.Run(fixture, ProfilePath, path);
        var changed = temp.Combine("changed.decoded.json");
        var copy = JsonNode.Parse(File.ReadAllText(fixture))!;
        copy["messages"]![3]!["t_ms"] = 126_000;
        WriteFixture(changed, copy);

        var conflict = Assert.Throws<InvalidDataException>(() => DecodedReplayRunner.Run(changed, ProfilePath, path));
        Assert.Contains("replay input conflict", conflict.Message);
        var intact = DecodedReplayRunner.Run(fixture, ProfilePath, path);
        Assert.Equal(original.Runs, intact.Runs);
        Assert.Equal(120_000, Assert.Single(intact.Runs).DurationMs);
        var separate = DecodedReplayRunner.Run(changed, ProfilePath, temp.Combine("separate.db"));
        Assert.Equal(121_000, Assert.Single(separate.Runs).DurationMs);
    }

    private static void WriteFixture(string path, JsonNode fixture)
    {
        File.WriteAllText(path, fixture.ToJsonString());
        File.WriteAllText(path + ".sha256", Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(path))));
    }

    [Theory]
    [InlineData(MentorRecorder.Collector.Protocol.Parsing.ProfileMessageParser.ErrorRingCapacity)]
    [InlineData(ParserErrorRepository.MaxRows + 1)]
    public void ReplayCountsEveryRefusalAndPreservesTheRetainedDiagnostics(int repeated)
    {
        using var temp = new TempDirectory("DecodedIt");
        var fixture = JsonNode.Parse(File.ReadAllText(FixturePath("synthetic_len_mismatch")))!;
        var shortZone = fixture["messages"]![1]!;
        var badOffset = JsonNode.Parse(File.ReadAllText(FixturePath("synthetic_offset_oob")))!["messages"]![2]!;
        var messages = new JsonArray(badOffset.DeepClone());
        for (var index = 0; index < repeated; index++)
        {
            var row = shortZone.DeepClone();
            row["t_ms"] = 70_001 + index;
            messages.Add(row);
        }
        fixture["messages"] = messages;
        var fixturePath = temp.Combine("many-errors.decoded.json");
        WriteFixture(fixturePath, fixture);

        var path = temp.Combine("replay.db");
        var decoded = DecodedFixtureLoader.Load(fixturePath);
        var profileDigest = ProfileSelector.SelectExplicit(ProfilePath, allowSynthetic: true).Profile!.ProfileSha256;
        const string detail = "ZONE_INITIALIZATION: payload length 8 violates the declared length rule";
        using var database = SqliteDatabase.Open(path, SystemClock.Instance);
        database.RunInTransaction(transaction =>
        {
            // The older runner persisted only the trailing ring, numbered from zero.
            using var insert = database.CreateCommand();
            insert.Transaction = transaction;
            insert.CommandText = """
                INSERT INTO parser_errors (error_id, occurred_at_utc, capture_session_id, kind, detail)
                VALUES ($id, '2000-01-01T00:00:00.000Z', $session, 'E_LEN_MISMATCH', $detail)
                """;
            insert.Parameters.AddWithValue("$session", decoded.CaptureSessionId);
            insert.Parameters.AddWithValue("$detail", detail);
            var id = insert.Parameters.AddWithValue("$id", "");
            for (var index = 0; index < MentorRecorder.Collector.Protocol.Parsing.ProfileMessageParser.ErrorRingCapacity; index++)
            {
                var seed = FormattableString.Invariant($"decoded-error:{decoded.Sha256}:{profileDigest}:{index}:E_LEN_MISMATCH:{detail}");
                id.Value = MentorRecorder.Collector.Protocol.Pipeline.SemanticEventProcessor.DeterministicId(seed);
                insert.ExecuteNonQuery();
            }
        });
        for (var pass = 0; pass < 2; pass++)
        {
            var result = DecodedReplayRunner.Run(fixturePath, ProfilePath, path);
            Assert.Equal(repeated + 1, result.Parser.ParseFailed);
            Assert.Contains(new DecodedReplayErrorCount("E_OFFSET_OOB", 1), result.Parser.Errors);
            Assert.Contains(new DecodedReplayErrorCount("E_LEN_MISMATCH", repeated), result.Parser.Errors);
            Assert.Equal(Math.Min(repeated + 1, ParserErrorRepository.MaxRows),
                new ParserErrorRepository(database, SystemClock.Instance).Count());
            using var retainedIds = database.CreateCommand();
            retainedIds.CommandText = "SELECT COUNT(*) FROM parser_errors WHERE occurred_at_utc = '2000-01-01T00:00:00.000Z'";
            Assert.Equal(MentorRecorder.Collector.Protocol.Parsing.ProfileMessageParser.ErrorRingCapacity,
                Convert.ToInt32(retainedIds.ExecuteScalar(), CultureInfo.InvariantCulture));
        }
    }

    [Fact]
    public void ConflictingProfileIsRejectedWithoutReplacingLegacyOrCurrentDiagnostics()
    {
        using var temp = TempDirectory.Reserve("DecodedIt");
        var path = temp.Combine("replay.db");
        var fixture = FixturePath("synthetic_len_mismatch");
        DecodedReplayRunner.Run(fixture, ProfilePath, path);
        using var database = SqliteDatabase.Open(path, SystemClock.Instance);
        var stored = new ParserErrorRepository(database, SystemClock.Instance);
        Assert.Equal(1, stored.Count());

        // Older replay rows and live errors use random ids. Preserve them, even when their
        // detail is identical, since the stored columns cannot identify the parsing profile.
        database.RunInTransaction(tx =>
        {
            using var legacy = database.CreateCommand();
            legacy.Transaction = tx;
            legacy.CommandText = "UPDATE parser_errors SET error_id = $id";
            legacy.Parameters.AddWithValue("$id", Guid.NewGuid().ToString("D"));
            Assert.Equal(1, legacy.ExecuteNonQuery());
        });
        for (var pass = 0; pass < 2; pass++)
        {
            var matched = DecodedReplayRunner.Run(fixture, ProfilePath, path);
            Assert.Equal("E_LEN_MISMATCH", Assert.Single(matched.Parser.Errors).Code);
            var conflict = Assert.Throws<InvalidDataException>(() =>
                DecodedReplayRunner.Run(fixture, ProfilePathFor("synthetic-cn-shape-v1"), path));
            Assert.Contains("replay input conflict", conflict.Message);
            Assert.Equal(2, stored.Count());
        }
    }

    /// <summary>
    /// Bytes to a named duty, without a content id anywhere in the traffic. This is the shape
    /// the CN client produces: the pop names only the roulette, the entry marker names
    /// nothing at all, and the territory arrives 50 ms before it in a message of its own. The
    /// stored run must still come out with a duty name and a job name, which is the whole
    /// point of docs/state-machine.md section 3.11.
    /// </summary>
    [Fact]
    public void ATerritoryAnnouncementAndALoginJobFillInTheStoredRun()
    {
        using var temp = TempDirectory.Reserve("DecodedIt");
        var result = DecodedReplayRunner.Run(
            FixturePath("synthetic_territory_duty"),
            ProfilePathFor("synthetic-cn-shape-v1"),
            temp.Combine("replay.db"));

        var run = Assert.Single(result.Runs);
        Assert.Equal(800001, run.TerritoryId);
        Assert.Equal("样例迷宫挑战 A", run.DutyName);

        // The territory is an observation; the content id it maps to is not. Writing the
        // mapped id into the column every duty statistic aggregates on would file the attempt
        // under a duty the traffic never named (review finding M-5), so the run keeps the
        // territory, the display name, and a note of where its identity came from.
        Assert.Null(run.ContentId);
        Assert.Equal(DutySource.Territory, run.DutySource);
        Assert.Equal(19, run.JobId);
        Assert.Equal("骑士", run.JobName);

        // The duty name came from a local display mapping, never from protocol evidence, so
        // it may not raise the confidence of a run whose outcome was never observed. The
        // profile declares no DUTY_RESULT, so the exit leaves the outcome to the player.
        Assert.Equal(RunResult.Unknown, run.Result);
        Assert.True(run.PendingReview);
        Assert.NotEqual(DetectionConfidence.High, run.DetectionConfidence);
        Assert.Empty(result.Parser.Errors);
    }

    /// <summary>
    /// The clear, recognised by its content on an opcode no profile declares, completes the run
    /// at the clear: the duration runs from the entry to the clear, and the exit 13.7 s later
    /// adds nothing to the record or to its trail (duty-result design, section 8.2).
    /// </summary>
    [Fact]
    public void TheClearCompletesTheRunAndTheExitAfterItChangesNothing()
    {
        using var temp = TempDirectory.Reserve("DecodedIt");
        var result = DecodedReplayRunner.Run(
            FixturePath("synthetic_duty_clear"), ProfilePathFor("synthetic-cn-shape-v1"), temp.Combine("replay.db"));

        var run = Assert.Single(result.Runs);
        Assert.Equal(RunResult.Completed, run.Result);
        Assert.Equal(DetectionConfidence.High, run.DetectionConfidence);
        Assert.False(run.PendingReview);
        Assert.Equal(800001, run.TerritoryId);
        Assert.Equal(19, run.JobId);
        var started = DateTimeOffset.Parse("2026-09-04T03:00:00.000Z", CultureInfo.InvariantCulture);
        Assert.Equal(started.AddMilliseconds(489_047), run.EnteredAtUtc);
        Assert.Equal(started.AddMilliseconds(2_046_833), run.EndedAtUtc);
        Assert.Equal(1_557_786, run.DurationMs);

        var results = result.ParsedEvents.Where(row => row.EventType == "DUTY_RESULT").ToArray();
        Assert.Equal("DUTY_RESULT:clear_signal", Assert.Single(results).EventKey);
        // The commencement came first: the player was inside when the duty started.
        Assert.False(run.JoinedInProgress);

        using var database = SqliteDatabase.Open(result.DatabasePath, SystemClock.Instance);
        var trail = new RunEventRepository(database).ListForRun(run.RunId);
        var last = trail[^1];
        Assert.Equal("DUTY_RESULT", last.EventType);
        Assert.Equal(RunState.EnteredDuty, last.FromState);
        Assert.Equal(RunState.Completed, last.ToState);
        Assert.EndsWith("|DUTY_RESULT:clear_signal|run:" + run.RunId, last.EventKey, StringComparison.Ordinal);
        Assert.Single(trail, row => row.EventType == "ZONE_INITIALIZATION");
    }

    [Fact]
    public void QueueInferredReplayRecordsTheDutyWhenTheTerritoryFollowsTheEntryMarker()
    {
        const string profileId = "synthetic-cn-shape-v1";
        using var directory = new TempDirectory("DecodedIt");
        var profilePath = directory.Combine(profileId + ".json");
        var profile = JsonNode.Parse(File.ReadAllText(ProfilePathFor(profileId)))!;
        profile["region"] = "CN";
        var pop = profile["messages"]!.AsArray().Single(message => (string?)message?["name"] == "CONTENT_FINDER_POP")!;
        pop["direction"] = "CLIENT_TO_SERVER";
        profile["profile_sha256"] = ProfileLoader.ComputeProfileHash(profile.ToJsonString());
        File.WriteAllText(profilePath, profile.ToJsonString());

        var fixture = JsonNode.Parse(File.ReadAllText(FixturePath("synthetic_duty_clear")))!;
        var packets = fixture["messages"]!.AsArray();
        packets[2]!["direction"] = "CLIENT_TO_SERVER";
        var territory = packets[3]!.DeepClone();
        var payload = territory["payload_hex"]!.GetValue<string>();
        territory["payload_hex"] = payload[..4] + "0c040000" + payload[12..]; // Known CN duty 1036 at byte offset 2.
        territory["t_ms"] = 489_097;
        territory["epoch"] = 489_097;
        packets[3] = packets[4]!.DeepClone();
        packets[4] = territory;
        var fixturePath = directory.Combine("queue-territory.decoded.json");
        WriteFixture(fixturePath, fixture);

        var replay = DecodedReplayRunner.Run(fixturePath, profilePath, directory.Combine("replay.db"));

        Assert.True(replay.ProfileUsable);
        Assert.Equal(0, replay.Parser.ParseFailed);
        var run = Assert.Single(replay.Runs);
        Assert.Equal(RunResult.Completed, run.Result);
        Assert.Equal(1036, run.TerritoryId);
        Assert.Equal("天然要害沙斯塔夏溶洞", run.DutyName);
        Assert.Null(run.ContentId);
        Assert.Equal(DutySource.Territory, run.DutySource);
        var started = new DateTimeOffset(2026, 9, 4, 3, 0, 0, TimeSpan.Zero);
        Assert.Equal(started.AddMilliseconds(470_000), run.MatchedAtUtc);
        Assert.Equal(started.AddMilliseconds(489_047), run.EnteredAtUtc);
        Assert.Equal(1_557_786, run.DurationMs);

        using var database = SqliteDatabase.Open(replay.DatabasePath, SystemClock.Instance);
        var trail = new RunEventRepository(database).ListForRun(run.RunId);
        Assert.Equal(19_047, Assert.Single(trail, row => row.EventType == "ZONE_INITIALIZATION").MonotonicOffsetMs);
        Assert.Equal(19_097, Assert.Single(trail, row => row.EventType == "ZONE_TERRITORY").MonotonicOffsetMs);
    }

    /// <summary>
    /// The late-join case: the first director message after the entry is a remaining-time report,
    /// so the run is marked as joined in progress on the spot, with the report in its trail; the
    /// clear then completes it exactly as it completes a duty entered at the start.
    /// </summary>
    [Fact]
    public void ARemainingTimeReportBeforeAnyCommencementMarksTheRunJoinedInProgress()
    {
        using var temp = TempDirectory.Reserve("DecodedIt");
        var result = DecodedReplayRunner.Run(
            FixturePath("synthetic_duty_joined"), ProfilePathFor("synthetic-cn-shape-v1"), temp.Combine("replay.db"));

        var run = Assert.Single(result.Runs);
        Assert.True(run.JoinedInProgress);
        Assert.Equal(RunResult.Completed, run.Result);
        Assert.Equal(1_557_786, run.DurationMs);
        Assert.Equal(1, result.Statistics.JoinedInProgressCount);
        Assert.Equal(1.0, result.Statistics.JoinedInProgressRate);
        Assert.DoesNotContain(result.ParsedEvents, row => row.EventType == "DUTY_COMMENCED");
        Assert.Equal(2, result.ParsedEvents.Count(row => row.EventType == "DUTY_TIME_REMAINING"));

        using var database = SqliteDatabase.Open(result.DatabasePath, SystemClock.Instance);
        var trail = new RunEventRepository(database).ListForRun(run.RunId);
        var decided = Assert.Single(trail, row => row.EventType == "DUTY_TIME_REMAINING");
        Assert.Equal(RunState.EnteredDuty, decided.FromState);
        Assert.Equal(RunState.EnteredDuty, decided.ToState);
        Assert.Contains("\"remaining_seconds\":5400", decided.DetailJson);
    }

    /// <summary>The abandon case: no clear, so the exit leaves the outcome to the player.</summary>
    [Fact]
    public void WithoutTheClearTheRunWaitsForThePlayer()
    {
        using var temp = TempDirectory.Reserve("DecodedIt");
        var result = DecodedReplayRunner.Run(
            FixturePath("synthetic_duty_no_clear"), ProfilePathFor("synthetic-cn-shape-v1"), temp.Combine("replay.db"));

        var run = Assert.Single(result.Runs);
        Assert.Equal(RunResult.Unknown, run.Result);
        Assert.Equal(DetectionConfidence.Low, run.DetectionConfidence);
        Assert.True(run.PendingReview);
        Assert.Equal(1_571_509, run.DurationMs);
        Assert.DoesNotContain(result.ParsedEvents, row => row.EventType == "DUTY_RESULT");
    }

    [Fact]
    public void ABuildMismatchWritesNoRunAndLeavesTheStateMachineUntouched()
    {
        using var temp = TempDirectory.Reserve("DecodedIt");
        var result = DecodedReplayRunner.Run(
            FixturePath("synthetic_build_mismatch"), ProfilePath, temp.Combine("replay.db"));

        Assert.False(result.ProfileUsable);
        Assert.Null(result.ProfileId);
        Assert.Equal("UNSUPPORTED", result.ProfileStatus);
        Assert.Empty(result.Runs);
        Assert.Empty(result.ParsedEvents);
        Assert.Empty(result.Transitions);
        Assert.Equal(RunState.Idle, result.FinalState);

        // The refusals are the parser's, not the state machine's: nothing ever reached it.
        Assert.Equal(0, result.Writes.ParserErrors);
        Assert.Equal(3, result.Parser.ParseFailed);
    }

    [Fact]
    public void UndeclaredOpcodesNeverBecomeRunEventsAndAreIgnoredNotRefused()
    {
        using var temp = TempDirectory.Reserve("DecodedIt");
        var result = DecodedReplayRunner.Run(
            FixturePath("synthetic_unknown_opcode"), ProfilePath, temp.Combine("replay.db"));

        Assert.Equal(3, result.ParsedEvents.Count);
        Assert.DoesNotContain(result.ParsedEvents, row => row.EventType.Contains("60000", StringComparison.Ordinal));
        // Ordinary undeclared traffic is not a refusal: no error row, no parser_errors write.
        Assert.Empty(result.Parser.Errors);
        Assert.Equal(1, result.Parser.Ignored);
        Assert.Equal(0, result.Writes.ParserErrors);
    }

    [Fact]
    public void ReplayUsesTheSelectedRegionForBothTheDutyNameAndTheCaptureSession()
    {
        const string profileId = "synthetic-cn-shape-v1";
        using var directory = new TempDirectory("DecodedIt");
        var profilePath = directory.Combine(profileId + ".json");
        var profile = JsonNode.Parse(File.ReadAllText(ProfilePathFor(profileId)))!;
        profile["region"] = "GLOBAL";
        // Model a zone initialisation carrying its own territory, with invented message numbers.
        var zone = profile["messages"]!.AsArray().Single(m => (string?)m?["name"] == "ZONE_INITIALIZATION")!;
        zone["fields"] = JsonNode.Parse("""[{"name":"territory_id","offset":0,"type":"u16","endian":"little"}]""");
        profile["profile_sha256"] = ProfileLoader.ComputeProfileHash(profile.ToJsonString());
        File.WriteAllText(profilePath, profile.ToJsonString());

        var fixture = JsonNode.Parse(File.ReadAllText(FixturePath("synthetic_territory_duty")))!;
        var packets = fixture["messages"]!.AsArray();
        packets.RemoveAt(2); // This case has no separate territory announcement.
        packets[2]!["payload_hex"] = "ae01000000000000"; // duty 430
        packets[3]!["payload_hex"] = "5501000000000000"; // return to housing area 341
        var fixturePath = directory.Combine("region.decoded.json");
        WriteFixture(fixturePath, fixture);

        var original = DecodedReplayRunner.Run(fixturePath, ProfilePathFor(profileId));
        var conflict = Assert.Throws<InvalidDataException>(() =>
            DecodedReplayRunner.Run(fixturePath, profilePath, original.DatabasePath));
        Assert.Contains("replay input conflict", conflict.Message);
        var replay = DecodedReplayRunner.Run(fixturePath, profilePath);
        Assert.NotEqual(original.DatabasePath, replay.DatabasePath);
        Assert.Equal(0, replay.Parser.ParseFailed);
        var run = Assert.Single(replay.Runs);
        Assert.Equal(Region.Global, run.Region);
        Assert.Equal("the Fractal Continuum", run.DutyName);
        Assert.Equal("四人迷宫", run.DutyCategory);
        Assert.Equal(430, run.TerritoryId);
        Assert.Equal(new DateTimeOffset(2026, 9, 4, 3, 0, 10, TimeSpan.Zero), run.MatchedAtUtc);
        Assert.Equal(new DateTimeOffset(2026, 9, 4, 3, 0, 20, TimeSpan.Zero), run.EnteredAtUtc);
        using var database = SqliteDatabase.Open(replay.DatabasePath, SystemClock.Instance);
        var session = new CaptureSessionRepository(database).Get(run.CaptureSessionId!)!;
        Assert.Equal(Region.Global, session.Region);
        Assert.Equal("synthetic-build-3", session.GameBuild);
        Assert.Equal(session.GameBuild, run.GameBuild);
    }

    /// <summary>
    /// The shipped GLOBAL profile on the sequence the testers' rounds showed (2026-11-21 and 11-22),
    /// built from the field values alone with every other byte zero: the job echoed at the queue,
    /// the match notice carrying the roulette, the zone change into the duty, the content-recognised
    /// clear and the zone change out. A mentor match records one completed run in the Clyteum; the
    /// same sequence for the Expert roulette (5) records nothing.
    /// </summary>
    [Theory]
    [InlineData(9, 1)]
    [InlineData(5, 0)]
    public void TheShippedGlobalProfileRecordsOnlyAMentorMatchFromPopToClear(int roulette, int runs)
    {
        var started = new DateTimeOffset(2026, 11, 22, 9, 24, 15, TimeSpan.Zero);
        using var temp = new TempDirectory("DecodedIt");
        var replay = DecodedReplayRunner.Run(
            GlobalFixture(temp.Path, roulette, started),
            Path.Combine(AppContext.BaseDirectory, "protocol-profiles", "global", "global.2026.11.03.json"),
            temp.Combine("replay.db"));

        Assert.True(replay.BuildMatched);
        Assert.True(replay.ProfileUsable);
        Assert.Equal(0, replay.Parser.ParseFailed);
        Assert.Equal(runs, replay.Runs.Count);
        if (runs == 0)
        {
            return;
        }

        var run = Assert.Single(replay.Runs);
        Assert.Equal(Region.Global, run.Region);
        Assert.Equal(RunResult.Completed, run.Result);
        Assert.Equal(1345, run.TerritoryId);
        Assert.Equal("the Clyteum", run.DutyName);
        Assert.Equal(19, run.JobId);
        Assert.Equal(started.AddMilliseconds(373), run.MatchedAtUtc);
        Assert.Equal(started.AddMilliseconds(7_670), run.EnteredAtUtc);
        Assert.NotNull(run.EndedAtUtc);
    }

    /// <summary>A temporary synthetic fixture with the GLOBAL 2026.11.03 opcodes and shapes.</summary>
    private static string GlobalFixture(string directory, int roulette, DateTimeOffset started)
    {
        static string Payload(int length, params (int Offset, byte Value)[] bytes)
        {
            var payload = new byte[length];
            foreach (var (offset, value) in bytes)
            {
                payload[offset] = value;
            }

            return Convert.ToHexString(payload).ToLowerInvariant();
        }

        static JsonObject Message(long t, int opcode, string payload) => new()
        {
            ["t_ms"] = t, ["direction"] = "SERVER_TO_CLIENT", ["segment_type"] = 3, ["opcode"] = opcode,
            ["epoch"] = t, ["payload_hex"] = payload,
        };

        var fixture = new JsonObject
        {
            ["fixture_id"] = "synthetic_global_roulette_" + roulette.ToString(CultureInfo.InvariantCulture),
            ["format_version"] = 1,
            ["synthetic"] = true,
            ["description"] = "国际服 2026.11.03 的报文形状，取值只有字段本身，其余字节为零。",
            ["profile"] = "global.2026.11.03",
            ["game_build"] = "2026.11.03.0000.0000",
            ["started_at_utc"] = UtcTimestamp.ToText(started),
            ["messages"] = new JsonArray(
                // Job 19 at the queue, then the match notice, the duty (territory 1345, content 1011),
                // the clear of director 0x8003_75ca, and the way back to territory 641.
                Message(63, 0x016f, Payload(40, (0, 1), (1, 19), (16, (byte)roulette))),
                Message(373, 0x03bf, Payload(40, (0, 3), (2, (byte)roulette))),
                Message(7_670, 0x00ab, Payload(136, (2, 0x41), (3, 0x05), (6, 0xf3), (7, 0x03))),
                Message(850_000, 0x00a9, Payload(40, (0, 0x6d), (4, 0xca), (5, 0x75), (6, 0x03), (7, 0x80),
                    (8, 0x03), (11, 0x40))),
                Message(861_000, 0x00ab, Payload(136, (2, 0x81), (3, 0x02)))),
        };
        var path = Path.Combine(directory, "global.decoded.json");
        WriteFixture(path, fixture);
        return path;
    }

    [Fact]
    public void ADecodedFixtureCannotBeReplayedWithAFailClosedRegionProfile()
    {
        var regionProfile = Path.Combine(
            AppContext.BaseDirectory, "protocol-profiles", "cn", "cn-unsupported.json");

        using var temp = TempDirectory.Reserve("DecodedIt");
        var result = DecodedReplayRunner.Run(
            FixturePath("synthetic_complete"), regionProfile, temp.Combine("replay.db"));

        Assert.False(result.BuildMatched);
        Assert.False(result.ProfileUsable);
        Assert.Empty(result.Runs);
        Assert.Equal(4, result.Parser.ParseFailed);
    }
}
