using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Sharing;
using MentorRecorder.Collector.Storage;
using Bed = MentorRecorder.Collector.UnitTests.SharedCalibrationTestBed;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// Where downloaded codes and the fetch bookkeeping live (plans/shared-calibration.md §3.3, §4.1 step 6).
/// The store is strictly monotonic about codes - nothing a failed or empty fetch says removes one - and
/// tolerates a state file it cannot understand. Every test works in its own temp directory.
/// </summary>
public sealed class SharedCalibrationStoreTests : IDisposable
{
    private const string Build = SharedCalibrationIndexTests.Build;
    private const string OtherBuild = "2026.08.05.0000.0000";
    private static readonly string Template = new('0', 64);
    private static readonly string OtherTemplate = new('1', 64);
    private static readonly DateTimeOffset T0 = new(2026, 9, 15, 12, 0, 0, TimeSpan.Zero);

    private readonly TempDirectory _root = TempDirectory.Reserve();
    private readonly SharedCalibrationStore _store;

    public SharedCalibrationStoreTests()
    {
        _store = new SharedCalibrationStore(_root.Path);
    }

    public void Dispose() => _root.Dispose();

    private string Directory_ => SharedCalibrationStore.DirectoryFor(_root.Path, Region.Cn, Build);

    private string StateFile => Path.Combine(Directory_, SharedCalibrationStore.StateFileName);

    private string FileOf(SharedCalibrationCandidate candidate) => Path.Combine(Directory_, candidate.CodeSha256[..12] + ".mrc");

    private static SharedCalibrationCandidate Candidate(int opcode, int submitters = 1, string build = Build)
    {
        var payload = ShareCodeTests.Payload(CalibrationMatchSource.Announcement, new ShareCodePop((ushort)opcode, Length: 64)) with
        {
            GameBuild = build,
        };
        return new SharedCalibrationCandidate(
            ShareCode.Sha256(payload), ShareCode.Encode(payload), payload, submitters, T0.AddDays(-submitters),
            SharedCalibrationIndexTests.Commit());
    }

    // ------------------------------------------------------------------------ layout

    [Fact]
    public void CodesLiveUnderRegionThenBuildInTheSharedCalibrationsDirectory()
    {
        Assert.Equal(Path.Combine(DatabasePaths.RootDirectory, "shared-calibrations"), SharedCalibrationStore.RootPath);
        Assert.Equal(Path.Combine("r", "cn", Build), SharedCalibrationStore.DirectoryFor("r", Region.Cn, Build));
        Assert.Equal(Path.Combine("r", "global", "2026-a.b"), SharedCalibrationStore.DirectoryFor("r", Region.Global, "2026_A.b"));
        // Windows drops a trailing dot from a directory name, which would merge two builds.
        Assert.Equal(Path.Combine("r", "cn", "2026-"), SharedCalibrationStore.DirectoryFor("r", Region.Cn, "2026."));
        Assert.Throws<ArgumentException>(() => SharedCalibrationStore.DirectoryFor("r", Region.Unknown, Build));
        Assert.Throws<ArgumentException>(() => SharedCalibrationStore.DirectoryFor("r", Region.Cn, ".."));
    }

    [Fact]
    public void ArgumentsThatCannotNameABuildOrCodeAreRefusedBeforeTouchingTheDisk()
    {
        Assert.Throws<ArgumentException>(() => _store.LoadCandidates(Region.Unknown, Build, Template));
        Assert.Throws<ArgumentException>(() => _store.LoadCandidates(Region.Cn, "..", Template));
        Assert.Throws<ArgumentException>(() => _store.LoadCandidates(Region.Cn, Build, "abc"));
        Assert.Throws<ArgumentException>(() => _store.RecordContradiction(Region.Cn, Build, Template, "abc", "session", T0));
        Assert.Throws<ArgumentException>(() => _store.RecordContradiction(Region.Cn, Build, Template, Template, " ", T0));
        Assert.False(Directory.Exists(_root.Path));
    }

    // -------------------------------------------------------------------------- codes

    [Fact]
    public void AFetchedCodeIsStoredAsItsOwnFileAndLoadsBackAsACandidate()
    {
        var few = Candidate(0xF001, submitters: 1);
        var many = Candidate(0xF002, submitters: 3);

        var written = _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, few, many), T0);

        Assert.True(written.Recorded);
        Assert.Equal(2, written.CodesWritten);
        Assert.Empty(written.Refused);
        Assert.Equal(few.Code, File.ReadAllText(FileOf(few)));
        Assert.True(File.Exists(StateFile));
        Assert.Empty(Directory.GetFiles(Directory_, "*.tmp*"));

        var loaded = _store.LoadCandidates(Region.Cn, Build, Template);

        Assert.Equal(new[] { many.CodeSha256, few.CodeSha256 }, loaded.Select(candidate => candidate.CodeSha256));
        Assert.Equal(many.Code, loaded[0].Code);
        Assert.Equal(many.Payload, loaded[0].Payload);
        Assert.Equal(3, loaded[0].Submitters);
        Assert.Equal(many.FirstPublishedAtUtc, loaded[0].FirstPublishedAtUtc);
    }

    [Fact]
    public void CandidatesAreOnlyThoseForThisRegionBuildAndTemplate()
    {
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, Candidate(0xF001)), T0);

        Assert.Single(_store.LoadCandidates(Region.Cn, Build, Template));
        Assert.Empty(_store.LoadCandidates(Region.Cn, Build, OtherTemplate));
        Assert.Empty(_store.LoadCandidates(Region.Cn, OtherBuild, Template));
        Assert.Empty(_store.LoadCandidates(Region.Global, Build, Template));
    }

    [Fact]
    public void OnlyACodeThatDecodesAndHashesToWhatItClaimsIsWritten()
    {
        var good = Candidate(0xF001);
        var wrongHash = Candidate(0xF002) with { CodeSha256 = new string('e', 64) };
        var garbage = Candidate(0xF003) with { Code = "MRC1.not-a-code" };
        var otherBuild = Candidate(0xF004, build: OtherBuild);

        var result = _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, good, wrongHash, garbage, otherBuild), T0);

        Assert.Equal(1, result.CodesWritten);
        Assert.Equal(3, result.Refused.Count);
        Assert.Contains(result.Refused, reason => reason == "eeeeeeeeeeee:HASH_MISMATCH");
        Assert.Contains(result.Refused, reason => reason.StartsWith(garbage.CodeSha256[..12] + ":UNDECODABLE:", StringComparison.Ordinal));
        Assert.Contains(result.Refused, reason => reason == otherBuild.CodeSha256[..12] + ":PAYLOAD_MISMATCH:game_build");
        Assert.Equal(new[] { FileOf(good) }, Directory.GetFiles(Directory_, "*.mrc"));
    }

    [Fact]
    public void AFailedOrEmptyFetchNeverRemovesWhatIsStored()
    {
        var code = Candidate(0xF001);
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0);

        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.IndexUnavailable), T0.AddHours(1));
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.CodesUnavailable), T0.AddHours(2));
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Cancelled), T0.AddHours(3));

        Assert.Equal(code.CodeSha256, Assert.Single(_store.LoadCandidates(Region.Cn, Build, Template)).CodeSha256);
        var record = _store.LastFetch(Region.Cn, Build, Template)!;
        Assert.Equal(T0.AddHours(3), record.LastAttemptAtUtc);
        Assert.Equal(T0, record.LastSuccessAtUtc);
        Assert.Equal(SharedFetchStatus.Cancelled, record.Status);

        // An index that no longer lists the code is an answer, not a reason to forget it.
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.NoneForBuild), T0.AddHours(4));

        Assert.Single(_store.LoadCandidates(Region.Cn, Build, Template));
        Assert.Equal(T0.AddHours(4), _store.LastFetch(Region.Cn, Build, Template)!.LastSuccessAtUtc);
    }

    [Fact]
    public void AStoredCodeIsNotRewrittenButACorruptFileOfTheSameNameIsReplaced()
    {
        var code = Candidate(0xF001);

        Assert.Equal(1, _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0).CodesWritten);
        Assert.Equal(0, _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0.AddHours(7)).CodesWritten);

        File.WriteAllText(FileOf(code), "scribbled over");
        Assert.Empty(_store.LoadCandidates(Region.Cn, Build, Template));

        Assert.Equal(1, _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0.AddHours(14)).CodesWritten);
        Assert.Equal(code.Code, File.ReadAllText(FileOf(code)));
    }

    /// <summary>
    /// The publisher lets a new code take a file name held only by a code the repository revoked (audit 2026-10-03,
    /// TL3-X1). A stored file holding such a code is replaced, so the new code reaches this machine; a file holding a
    /// code that still stands keeps its name.
    /// </summary>
    [Fact]
    public void AFileNameHeldByARevokedCodeIsHandedToTheCodePublishedUnderIt()
    {
        var revoked = Candidate(0xF001);
        var successor = Candidate(0xF002);
        // Two codes sharing a 12-digit prefix cannot be made to order, so the old code is put under the new one's
        // name: exactly what the store finds on disk when the prefixes do collide.
        Directory.CreateDirectory(Directory_);
        File.WriteAllText(FileOf(successor), revoked.Code);
        var listed = Bed.Fetched(SharedFetchStatus.Ok, successor);

        Assert.Equal(
            new[] { successor.CodeSha256[..12] + ":NAME_TAKEN" },
            _store.RecordFetch(Region.Cn, Build, Template, listed, T0).Refused);
        Assert.Equal(revoked.Code, File.ReadAllText(FileOf(successor)));

        var result = _store.RecordFetch(
            Region.Cn, Build, Template, listed with { RevokedCodeSha256s = new[] { revoked.CodeSha256 } }, T0.AddHours(1));

        Assert.Equal(1, result.CodesWritten);
        Assert.Empty(result.Refused);
        Assert.Equal(successor.Code, File.ReadAllText(FileOf(successor)));
        Assert.Equal(successor.CodeSha256, Assert.Single(_store.LoadCandidates(Region.Cn, Build, Template)).CodeSha256);
    }

    [Fact]
    public void FilesThatAreNotWhatTheirNameSaysAreIgnoredOnLoad()
    {
        var code = Candidate(0xF001);
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0);
        var renamed = Candidate(0xF002);
        var foreign = Candidate(0xF003, build: OtherBuild);
        File.WriteAllText(Path.Combine(Directory_, "000000000000.mrc"), renamed.Code);
        File.WriteAllText(Path.Combine(Directory_, foreign.CodeSha256[..12] + ".mrc"), foreign.Code);
        File.WriteAllText(Path.Combine(Directory_, "dddddddddddd.mrc"), new string(' ', SharedCalibrationClient.MaxCodeBytes) + renamed.Code);
        File.WriteAllText(Path.Combine(Directory_, "notes.txt"), renamed.Code);

        Assert.Equal(code.CodeSha256, Assert.Single(_store.LoadCandidates(Region.Cn, Build, Template)).CodeSha256);
    }

    [Fact]
    public void ACodeWhoseTextIsNotWellFormedUnicodeIsNeitherWrittenNorLoaded()
    {
        var code = Candidate(0xF001);
        var illFormed = ShareCodeTests.IllFormedCode();
        var damaged = new SharedCalibrationCandidate(
            new string('e', 64), illFormed, code.Payload, 1, T0, SharedCalibrationIndexTests.Commit());

        var write = _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code, damaged), T0);
        File.WriteAllText(Path.Combine(Directory_, "dddddddddddd.mrc"), illFormed);

        Assert.Equal(1, write.CodesWritten);
        Assert.Equal(new[] { "eeeeeeeeeeee:UNDECODABLE:E_SHARE_CODE_JSON" }, write.Refused);
        Assert.False(File.Exists(Path.Combine(Directory_, "eeeeeeeeeeee.mrc")));
        Assert.Equal(code.CodeSha256, Assert.Single(_store.LoadCandidates(Region.Cn, Build, Template)).CodeSha256);
    }

    // ------------------------------------------------------------------ fetch records

    [Fact]
    public void TheLastAttemptIsRememberedPerTemplateWithEachSourcesOutcome()
    {
        var failed = new SharedCalibrationFetchResult(
            SharedFetchStatus.CodesUnavailable,
            new[]
            {
                new SharedSourceAttempt(SharedCalibrationSource.GithubRaw, SharedFetchOutcome.DnsOrConnect, null, "NAME_RESOLUTION_ERROR"),
                new SharedSourceAttempt(SharedCalibrationSource.Gitcode, SharedFetchOutcome.HttpStatus, 503),
                new SharedSourceAttempt(SharedCalibrationSource.CdnPrimary, SharedFetchOutcome.Ok, 200),
            },
            Array.Empty<SharedCalibrationCandidate>(),
            new[]
            {
                new SharedCodeDiscard(new string('e', 64), "HASH_MISMATCH", new[]
                {
                    new SharedSourceAttempt(SharedCalibrationSource.CdnPrimary, SharedFetchOutcome.Malformed, 200, "HASH_MISMATCH"),
                    new SharedSourceAttempt(SharedCalibrationSource.Gitcode, SharedFetchOutcome.Timeout),
                    new SharedSourceAttempt(SharedCalibrationSource.GithubRaw, SharedFetchOutcome.Timeout),
                }),
            },
            Array.Empty<SharedIndexSkip>(),
            Array.Empty<string>());

        _store.RecordFetch(Region.Cn, Build, Template, failed, T0);
        var record = _store.LastFetch(Region.Cn, Build, Template);

        Assert.NotNull(record);
        Assert.Equal(Template, record!.TemplateSha256);
        Assert.Equal(T0, record.LastAttemptAtUtc);
        Assert.Null(record.LastSuccessAtUtc);
        Assert.Equal(SharedFetchStatus.CodesUnavailable, record.Status);
        Assert.Equal(failed.IndexAttempts, record.IndexAttempts);
        var discard = Assert.Single(record.Discards);
        Assert.Equal(failed.Discards[0].CodeSha256, discard.CodeSha256);
        Assert.Equal("HASH_MISMATCH", discard.Reason);
        Assert.Equal(failed.Discards[0].Attempts, discard.Attempts);
        Assert.Null(_store.LastFetch(Region.Cn, Build, OtherTemplate));
        Assert.Null(_store.LastFetch(Region.Global, Build, Template));
        Assert.False(SharedCalibrationStore.ShouldAutoFetch(record.LastAttemptAtUtc, T0.AddHours(1), manual: false));
        Assert.True(SharedCalibrationStore.ShouldAutoFetch(_store.LastFetch(Region.Cn, Build, OtherTemplate)?.LastAttemptAtUtc, T0.AddHours(1), manual: false));
    }

    [Fact]
    public void AFetchThatNeverWentOutRecordsNothingAndCreatesNoDirectory()
    {
        var result = _store.RecordFetch(Region.Cn, Build, Template, SharedCalibrationFetchResult.Disabled, T0);

        Assert.False(result.Recorded);
        Assert.Equal(0, result.CodesWritten);
        Assert.False(Directory.Exists(_root.Path));
        Assert.Null(_store.LastFetch(Region.Cn, Build, Template));
    }

    public static TheoryData<string, TimeSpan?, bool, bool> Throttle() => new()
    {
        { "never fetched", null, false, true },
        { "fetched just now", TimeSpan.Zero, false, false },
        { "fetched 5 h 59 min ago", TimeSpan.FromHours(6) - TimeSpan.FromMinutes(1), false, false },
        { "fetched exactly 6 h ago", TimeSpan.FromHours(6), false, true },
        { "fetched a day ago", TimeSpan.FromDays(1), false, true },
        { "a manual check a minute later", TimeSpan.FromMinutes(1), true, true },
        { "a stamp from the future after the clock moved back", TimeSpan.FromHours(-2), false, true },
    };

    [Theory]
    [MemberData(nameof(Throttle))]
    public void AnAutomaticFetchIsDueEverySixHoursAndAManualCheckAlways(string why, TimeSpan? ago, bool manual, bool due)
    {
        DateTimeOffset? last = ago is { } elapsed ? T0 - elapsed : null;

        Assert.True(due == SharedCalibrationStore.ShouldAutoFetch(last, T0, manual), why);
        Assert.Equal(TimeSpan.FromHours(6), SharedCalibrationStore.AutoFetchInterval);
    }

    /// <summary>
    /// The repository never takes a revocation back (quarantine is its reversible tool), so a later index that no longer
    /// says so - a mirror still serving the index from before the revocation - leaves the code revoked (audit 2026-10-20,
    /// E-1; until then the stored list was replaced by every readable index, and this test pinned that).
    /// </summary>
    [Fact]
    public void ACodeTheIndexRevokedStaysRevokedWhenALaterIndexNoLongerSaysSo()
    {
        var code = Candidate(0xF001);
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0);

        _store.RecordFetch(Region.Cn, Build, Template,
            Bed.Fetched(SharedFetchStatus.NoneForBuild) with { RevokedCodeSha256s = new[] { code.CodeSha256 } }, T0.AddHours(7));
        Assert.Empty(_store.LoadCandidates(Region.Cn, Build, Template));

        // A fetch that never read an index says nothing either way about revocation.
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.IndexUnavailable), T0.AddHours(14));
        Assert.Empty(_store.LoadCandidates(Region.Cn, Build, Template));

        // A stale index that lists the code again, and one that no longer mentions it at all.
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0.AddHours(21));
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.NoneForBuild), T0.AddHours(28));

        Assert.Empty(_store.LoadCandidates(Region.Cn, Build, Template));
        Assert.Equal(SharedPublication.Revoked, _store.Publication(Region.Cn, Build, code.CodeSha256));
        Assert.Equal(new[] { code.CodeSha256 }, _store.RevokedCodes(Region.Cn, Build));
        Assert.Null(_store.CodeText(Region.Cn, Build, code.CodeSha256));
        Assert.True(File.Exists(FileOf(code)));
    }

    [Fact]
    public void TheRevocationListIsBoundedAndANewRevocationIsNeverTheOneDropped()
    {
        var earlier = Enumerable.Range(0, SharedCalibrationIndex.MaxEntries).Select(index => index.ToString("x64")).ToArray();
        var full = SharedCalibrationState.Empty.WithRevoked(earlier);
        var fresh = new string('f', 64);

        var next = full.WithMoreRevoked(new[] { fresh });

        Assert.Equal(SharedCalibrationIndex.MaxEntries, next.Revoked.Count);
        Assert.Contains(fresh, next.Revoked);
        Assert.Equal(next.Revoked.Order(StringComparer.Ordinal), next.Revoked);
        Assert.Equal(earlier, full.WithMoreRevoked(Array.Empty<string>()).Revoked);
    }

    // -------------------------------------------------------------------- rejections

    [Fact]
    public void ContradictionsCountDistinctSessionsAndRejectAtTheSecond()
    {
        var code = Candidate(0xF001);
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0);

        Assert.Equal(new SharedContradictionResult(1, false, true),
            _store.RecordContradiction(Region.Cn, Build, Template, code.CodeSha256, "session-a", T0));
        Assert.Equal(new SharedContradictionResult(1, false, true),
            _store.RecordContradiction(Region.Cn, Build, Template, code.CodeSha256, "session-a", T0.AddMinutes(5)));
        Assert.False(_store.IsRejected(Region.Cn, Build, Template, code.CodeSha256));
        Assert.Single(_store.LoadCandidates(Region.Cn, Build, Template));

        Assert.Equal(new SharedContradictionResult(2, true, true),
            _store.RecordContradiction(Region.Cn, Build, Template, code.CodeSha256, "session-b", T0.AddHours(1)));

        Assert.Equal(2, SharedCalibrationStore.RejectionThreshold);
        Assert.True(_store.IsRejected(Region.Cn, Build, Template, code.CodeSha256));
        Assert.Empty(_store.LoadCandidates(Region.Cn, Build, Template));
        // Keyed by template too: under another template the same code is still worth a try.
        Assert.False(_store.IsRejected(Region.Cn, Build, OtherTemplate, code.CodeSha256));
        // Rejection hides a code; it never deletes it.
        Assert.True(File.Exists(FileOf(code)));
    }

    [Fact]
    public void ClearingRejectionsForABuildLetsItsCodesBeTriedAgain()
    {
        var code = Candidate(0xF001);
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0);
        _store.RecordContradiction(Region.Cn, Build, Template, code.CodeSha256, "session-a", T0);
        _store.RecordContradiction(Region.Cn, Build, Template, code.CodeSha256, "session-b", T0);
        Assert.True(_store.IsRejected(Region.Cn, Build, Template, code.CodeSha256));

        Assert.True(_store.ClearRejections(Region.Cn, Build));

        Assert.False(_store.IsRejected(Region.Cn, Build, Template, code.CodeSha256));
        Assert.Single(_store.LoadCandidates(Region.Cn, Build, Template));
        Assert.Equal(1, _store.RecordContradiction(Region.Cn, Build, Template, code.CodeSha256, "session-a", T0.AddHours(1)).Sessions);
        Assert.NotNull(_store.LastFetch(Region.Cn, Build, Template));
        Assert.True(_store.ClearRejections(Region.Global, Build));
    }

    // ------------------------------------------------------------- damaged state file

    [Theory]
    [InlineData("{ this is not json")]
    [InlineData("[]")]
    [InlineData("{\"schema_version\":1,\"\\ud800\":1,\"fetches\":[]}")]
    [InlineData("{\"schema_version\":1,\"revoked\":[\"\\udc00\"],\"codes\":[{\"code_sha256\":\"\\ud800\"}]}")]
    [InlineData("{\"schema_version\":99,\"fetches\":[]}")]
    [InlineData("{\"schema_version\":1,\"fetches\":7,\"codes\":{\"x\":1},\"revoked\":[1,2],\"rejections\":[{\"template_sha256\":5,\"sessions\":\"a\"}]}")]
    public void AStateFileThatCannotBeUnderstoodIsNeitherTrustedNorOverwritten(string text)
    {
        var code = Candidate(0xF001, submitters: 5);
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0);
        File.WriteAllText(StateFile, text);

        AssertUnknownAndKept(code, File.ReadAllBytes(StateFile));
    }

    /// <summary>
    /// Review 2026-12-14, item 4. A state file this version cannot read as a whole - too large, not UTF-8 - is an
    /// unknown like one it cannot open, never an empty bookkeeping that the next write replaces.
    /// </summary>
    [Fact]
    public void AStateFileTooLargeOrNotUtf8IsNeitherTrustedNorOverwritten()
    {
        var code = Candidate(0xF001, submitters: 5);
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0);
        var text = File.ReadAllText(StateFile);

        var notUtf8 = System.Text.Encoding.UTF8.GetBytes(text).Concat(new byte[] { 0xff, 0xfe, 0x20 }).ToArray();
        File.WriteAllBytes(StateFile, notUtf8);
        AssertUnknownAndKept(code, notUtf8);

        var tooLarge = System.Text.Encoding.UTF8.GetBytes(text.TrimEnd().TrimEnd('}') + ",\"padding\":\"" +
            new string(' ', (int)SharedCalibrationState.MaxBytes) + "\"}");
        File.WriteAllBytes(StateFile, tooLarge);
        AssertUnknownAndKept(code, tooLarge);
    }

    /// <summary>
    /// Review 2026-12-14, item 4, the case that mattered: a state file holding a revocation that this version cannot
    /// read - most plausibly one a newer version wrote, after a downgrade. Read as empty, the revoked code was offered
    /// again, and the next write replaced the revocation for good; an offline player could not get it back.
    /// </summary>
    [Fact]
    public void ARevocationSurvivesAStateFileOfAnotherSchema()
    {
        var revoked = Candidate(0xF001, submitters: 5);
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, revoked), T0);
        Assert.True(_store.RecordFetch(Region.Cn, Build, Template,
            Bed.Fetched(SharedFetchStatus.NoneForBuild) with { RevokedCodeSha256s = new[] { revoked.CodeSha256 } },
            T0.AddHours(7)).Recorded);
        Assert.Empty(_store.LoadCandidates(Region.Cn, Build, Template));
        var newer = File.ReadAllText(StateFile).Replace("\"schema_version\": 1", "\"schema_version\": 2", StringComparison.Ordinal)
            .Replace("\"schema_version\":1", "\"schema_version\":2", StringComparison.Ordinal);
        Assert.Contains("\"schema_version\"", newer, StringComparison.Ordinal);
        File.WriteAllText(StateFile, newer);

        // Offline: the index cannot be read, and nothing may be written over the revocation.
        Assert.False(_store.RecordFetch(Region.Cn, Build, Template,
            Bed.Fetched(SharedFetchStatus.IndexUnavailable), T0.AddHours(14)).Recorded);
        AssertUnknownAndKept(revoked, System.Text.Encoding.UTF8.GetBytes(newer));
        Assert.Contains(revoked.CodeSha256, File.ReadAllText(StateFile), StringComparison.Ordinal);
    }

    /// <summary>
    /// What an unknown state file means (E-2, review 2026-12-14 item 4): nothing stored is offered, the code's rejection
    /// and the player's refusal are unknown, no record is written, and the file stays exactly as it was. The code file
    /// stays too.
    /// </summary>
    private void AssertUnknownAndKept(SharedCalibrationCandidate code, byte[] stateBytes)
    {
        Assert.Null(_store.LastFetch(Region.Cn, Build, Template));
        Assert.Empty(_store.LoadCandidates(Region.Cn, Build, Template));
        Assert.Null(_store.IsRejected(Region.Cn, Build, Template, code.CodeSha256));
        Assert.Null(_store.IsUserRejected(Region.Cn, Build));
        Assert.False(_store.RecordContradiction(Region.Cn, Build, Template, code.CodeSha256, "session-a", T0.AddHours(1)).Persisted);
        Assert.False(_store.RecordUserRejection(Region.Cn, Build, T0.AddHours(1)));
        Assert.False(_store.ClearRejections(Region.Cn, Build));
        Assert.False(_store.RecordSettled(Region.Cn, Build, Template, T0.AddHours(1)));
        Assert.False(_store.RecordBound(Region.Cn, Build, Template, code.CodeSha256, T0.AddHours(1)));
        // A fetch that did not read the index has nothing to rebuild the state from.
        Assert.False(_store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.IndexUnavailable), T0.AddHours(21)).Recorded);
        // Not handed out either: whether it was revoked cannot be read (review 2026-12-14, second round, item 3).
        Assert.Null(_store.CodeText(Region.Cn, Build, code.CodeSha256));
        Assert.Equal(stateBytes, File.ReadAllBytes(StateFile));
        Assert.True(File.Exists(FileOf(code)));
    }

    /// <summary>
    /// Review 2026-12-14, second round, item 4. An empty or blank state file says nothing - it cannot hold a revocation
    /// either - so it reads as missing instead of locking the build's shared calibration away.
    /// </summary>
    [Theory]
    [InlineData("")]
    [InlineData(" \r\n\t ")]
    public void AnEmptyOrBlankStateFileReadsAsMissing(string text)
    {
        var code = Candidate(0xF001);
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0);
        File.WriteAllText(StateFile, text);

        Assert.Single(_store.LoadCandidates(Region.Cn, Build, Template));
        Assert.False(_store.IsRejected(Region.Cn, Build, Template, code.CodeSha256));
        Assert.True(_store.RecordContradiction(Region.Cn, Build, Template, code.CodeSha256, "session-a", T0.AddHours(1)).Persisted);
    }

    [Fact]
    public void ResetPreservesOversizedEvidenceAndDoesNotOfferCachedCodesBeforeAReadableIndex()
    {
        var cached = Candidate(0xF001);
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, cached), T0);
        using (var file = File.OpenWrite(StateFile))
            file.SetLength(SharedCalibrationState.MaxBytes + 1);
        var original = File.ReadAllBytes(StateFile);
        var fingerprint = Assert.IsType<string>(_store.RecoveryFingerprint(Region.Cn, Build));
        var backup = Assert.IsType<string>(_store.RecoverState(Region.Cn, Build, fingerprint, T0));
        Assert.Equal(original, File.ReadAllBytes(Path.Combine(Directory_, backup)));
        Assert.True(File.Exists(FileOf(cached)));
        Assert.True(_store.ClearRejections(Region.Cn, Build));
        Assert.True(_store.RecordFetch(Region.Cn, Build, Template,
            Bed.Fetched(SharedFetchStatus.IndexUnavailable), T0.AddHours(1)).Recorded);
        Assert.Empty(_store.LoadCandidates(Region.Cn, Build, Template));
        Assert.Null(_store.LoadCandidate(Region.Cn, Build, Template, cached.CodeSha256));
        Assert.Null(_store.CodeText(Region.Cn, Build, cached.CodeSha256));
        Assert.Null(_store.IsRejected(Region.Cn, Build, Template, cached.CodeSha256));
        Assert.True(_store.RecordFetch(Region.Cn, Build, Template,
            Bed.Fetched(SharedFetchStatus.NoneForBuild) with { RevokedCodeSha256s = [cached.CodeSha256] },
            T0.AddHours(2)).Recorded);
        Assert.Equal(SharedPublication.Revoked, _store.Publication(Region.Cn, Build, cached.CodeSha256));
        Assert.Empty(_store.LoadCandidates(Region.Cn, Build, Template));
    }

    /// <summary>
    /// Review 2026-12-14, second round, item 4. An unreadable state stays unknown only until a fetch reads an index: the
    /// old file is then kept beside it as evidence and the state rebuilt from that index, its revocations first, so the
    /// revoked code stays hidden and the rest of the index is offered again.
    /// </summary>
    [Fact]
    public void AnIndexReadRebuildsAnUnreadableStateKeepingTheOldFileAndTheRevocations()
    {
        var revoked = Candidate(0xF001, submitters: 5);
        var fresh = Candidate(0xF002, submitters: 3);
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, revoked), T0);
        File.WriteAllText(StateFile, "{\"schema_version\":2,\"revoked\":[]}");
        var unreadable = File.ReadAllBytes(StateFile);

        var rebuilt = _store.RecordFetch(Region.Cn, Build, Template,
            Bed.Fetched(SharedFetchStatus.Ok, fresh) with { RevokedCodeSha256s = new[] { revoked.CodeSha256 } }, T0.AddHours(7));

        Assert.True(rebuilt.Recorded);
        Assert.NotNull(rebuilt.PreservedUnreadableState);
        Assert.StartsWith(SharedCalibrationStore.StateFileName + SharedCalibrationStore.UnreadableSuffix, rebuilt.PreservedUnreadableState);
        Assert.Equal(unreadable, File.ReadAllBytes(Path.Combine(Directory_, rebuilt.PreservedUnreadableState!)));
        Assert.Equal(fresh.CodeSha256, Assert.Single(_store.LoadCandidates(Region.Cn, Build, Template)).CodeSha256);
        Assert.Contains(revoked.CodeSha256, _store.RevokedCodes(Region.Cn, Build));
        Assert.Null(_store.CodeText(Region.Cn, Build, revoked.CodeSha256));
        Assert.Equal(SharedPublication.Revoked, _store.Publication(Region.Cn, Build, revoked.CodeSha256));
        Assert.True(File.Exists(FileOf(revoked)));
    }

    /// <summary>
    /// Review 2026-12-16: the rebuild started from nothing, so the contradiction records, the settled profile, the binding
    /// and the player's refusal - none of which an index says again - went with the file it could not read as a whole. It
    /// now keeps what the file still says record by record, a refusal whose stamp it cannot read included.
    /// </summary>
    [Theory]
    [InlineData("another schema")]
    [InlineData("an unreadable refusal stamp")]
    public void AnIndexRebuildKeepsWhatThisMachineDecidedThatTheOldFileStillSays(string damage)
    {
        var contradicted = Candidate(0xF001, submitters: 5);
        var fresh = Candidate(0xF002, submitters: 3);
        var profile = new string('9', 64);
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, contradicted), T0);
        _store.RecordContradiction(Region.Cn, Build, Template, contradicted.CodeSha256, "session-a", T0.AddHours(1));
        _store.RecordContradiction(Region.Cn, Build, Template, contradicted.CodeSha256, "session-b", T0.AddHours(2));
        Assert.True(_store.RecordSettled(Region.Cn, Build, profile, T0.AddHours(3)));
        Assert.True(_store.RecordBound(Region.Cn, Build, profile, contradicted.CodeSha256, T0.AddHours(3)));
        Assert.True(_store.RecordUserRejection(Region.Cn, Build, T0.AddHours(4)));
        var text = File.ReadAllText(StateFile);
        var stamp = System.Text.RegularExpressions.Regex.Match(text, "\"user_rejected_at\": ?\"[^\"]+\"").Value;
        Assert.NotEmpty(stamp);
        File.WriteAllText(StateFile, damage == "another schema"
            ? text.Replace("\"schema_version\": 1", "\"schema_version\": 2", StringComparison.Ordinal)
            : text.Replace(stamp, "\"user_rejected_at\": \"yesterday\"", StringComparison.Ordinal));
        Assert.Null(_store.IsUserRejected(Region.Cn, Build));

        var rebuilt = _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, fresh), T0.AddHours(7));

        Assert.True(rebuilt.Recorded);
        Assert.NotNull(rebuilt.PreservedUnreadableState);
        Assert.True(_store.IsRejected(Region.Cn, Build, Template, contradicted.CodeSha256));
        Assert.True(_store.IsSettled(Region.Cn, Build, profile));
        Assert.Equal(contradicted.CodeSha256, _store.BoundCode(Region.Cn, Build, profile));
        Assert.True(_store.IsUserRejected(Region.Cn, Build));
    }

    /// <summary>
    /// Review 2026-12-16: builds that differ only in letter case or separators share a directory, and the one state file
    /// in it was read as either build's - one build's refusal answered for the other. A state written for another build is
    /// now an unknown, as a file that cannot be opened is: never read as this build's, never replaced by this build's
    /// writes or by an index rebuild, and still the other build's own.
    /// </summary>
    [Fact]
    public void AStateWrittenForAnotherBuildSharingItsDirectoryIsNeitherReadNorOverwritten()
    {
        const string Written = "2026_09_01";
        const string Sharing = "2026-09-01";
        Assert.Equal(SharedCalibrationStore.DirectoryFor(_root.Path, Region.Cn, Written),
            SharedCalibrationStore.DirectoryFor(_root.Path, Region.Cn, Sharing));
        Assert.True(_store.RecordUserRejection(Region.Cn, Written, T0));
        var state = Path.Combine(SharedCalibrationStore.DirectoryFor(_root.Path, Region.Cn, Written), SharedCalibrationStore.StateFileName);
        var bytes = File.ReadAllBytes(state);

        Assert.Null(_store.IsUserRejected(Region.Cn, Sharing));
        Assert.False(_store.RecordUserRejection(Region.Cn, Sharing, T0.AddHours(1)));
        Assert.False(_store.RecordFetch(Region.Cn, Sharing, Template,
            Bed.Fetched(SharedFetchStatus.NoneForBuild), T0.AddHours(2)).Recorded);
        Assert.Null(_store.RecoveryFingerprint(Region.Cn, Sharing));

        Assert.Equal(bytes, File.ReadAllBytes(state));
        Assert.True(_store.IsUserRejected(Region.Cn, Written));
    }

    /// <summary>
    /// A state file that exists but cannot be opened is an unknown, not an empty bookkeeping: what it would say about
    /// revocations, rejections and the player's refusal cannot be read, so nothing stored is offered, and both the code's
    /// rejection and the player's refusal answer "unknown" - which no caller keeps, the paths that offer or admit a code
    /// read as refused, and the withdrawal of the profile in use does not act on (audit 2026-10-20, E-2; until then the
    /// stored code was offered, and this test pinned that. Re-review RV2-1: for a while the code's rejection answered
    /// "rejected" here, which withdrew the profile in use over a passing lock).
    /// </summary>
    [Fact]
    public void AStateFileThatCannotBeOpenedIsNeitherTrustedNorOverwritten()
    {
        var code = Candidate(0xF001);
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0);
        var before = File.ReadAllText(StateFile);

        using (new FileStream(StateFile, FileMode.Open, FileAccess.Read, FileShare.None))
        {
            Assert.False(_store.RecordContradiction(Region.Cn, Build, Template, code.CodeSha256, "session-a", T0).Persisted);
            Assert.False(_store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0.AddHours(7)).Recorded);
            Assert.False(_store.ClearRejections(Region.Cn, Build));
            Assert.Null(_store.LastFetch(Region.Cn, Build, Template));
            Assert.Empty(_store.LoadCandidates(Region.Cn, Build, Template));
            Assert.Null(_store.IsRejected(Region.Cn, Build, Template, code.CodeSha256));
            Assert.Null(_store.IsUserRejected(Region.Cn, Build));
            Assert.Empty(_store.RevokedCodes(Region.Cn, Build));
        }

        Assert.Equal(before, File.ReadAllText(StateFile));
        Assert.Single(_store.LoadCandidates(Region.Cn, Build, Template));
        Assert.False(_store.IsRejected(Region.Cn, Build, Template, code.CodeSha256));
        Assert.False(_store.IsUserRejected(Region.Cn, Build));
    }

    /// <summary>
    /// docs/privacy-boundary.md section 4.4. Elevated, codes and the state file are written, read, kept aside when
    /// unreadable and replaced on recovery in the data directory as before - but a build directory an ordinary program
    /// turned into a junction is neither read nor written: what it points to is not offered, answers "unknown", and
    /// stays exactly as it was.
    /// </summary>
    [Fact]
    public void ElevatedTheStoreWorksInPlaceButNeverThroughAJunctionedBuildDirectory()
    {
        using var root = new PinnedDataRoot("SharedCalibrationStore");
        var store = new SharedCalibrationStore(root.Combine("shared-calibrations"));
        var code = Candidate(0xF001);
        Assert.Equal(1, store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0).CodesWritten);
        Assert.Single(store.LoadCandidates(Region.Cn, Build, Template));
        var directory = SharedCalibrationStore.DirectoryFor(root.Combine("shared-calibrations"), Region.Cn, Build);
        var state = Path.Combine(directory, SharedCalibrationStore.StateFileName);
        File.WriteAllText(state, "{\"schema_version\":2}");
        Assert.NotNull(store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0.AddHours(7))
            .PreservedUnreadableState);
        File.WriteAllText(state, "{\"schema_version\":2}");
        var fingerprint = Assert.IsType<string>(store.RecoveryFingerprint(Region.Cn, Build));
        var backup = Assert.IsType<string>(store.RecoverState(Region.Cn, Build, fingerprint, T0.AddHours(8)));
        Assert.Equal("{\"schema_version\":2}", File.ReadAllText(Path.Combine(directory, backup)));
        Assert.False(store.IsUserRejected(Region.Cn, Build) is null);

        var other = Candidate(0xF002, build: OtherBuild);
        new SharedCalibrationStore(root.Protected).RecordFetch(Region.Cn, OtherBuild, Template,
            Bed.Fetched(SharedFetchStatus.Ok, other), T0);
        var before = root.ProtectedContents();
        Junction.Create(SharedCalibrationStore.DirectoryFor(root.Combine("shared-calibrations"), Region.Cn, OtherBuild),
            SharedCalibrationStore.DirectoryFor(root.Protected, Region.Cn, OtherBuild));

        Assert.Empty(store.LoadCandidates(Region.Cn, OtherBuild, Template));
        Assert.Null(store.CodeText(Region.Cn, OtherBuild, other.CodeSha256));
        Assert.Null(store.IsUserRejected(Region.Cn, OtherBuild));
        Assert.False(store.RecordUserRejection(Region.Cn, OtherBuild, T0.AddHours(1)));
        Assert.False(store.RecordFetch(Region.Cn, OtherBuild, Template,
            Bed.Fetched(SharedFetchStatus.Ok, other), T0.AddHours(7)).Recorded);
        Assert.Equal(before, root.ProtectedContents());
    }

    // -------------------------------------------------------------------------- inert

    [Fact]
    public void TheInertStoreRemembersNothingAndTouchesNoDisk()
    {
        var inert = SharedCalibrationStore.Inert;

        Assert.IsNotType<SharedCalibrationStore>(inert);
        Assert.False(inert.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, Candidate(0xF001)), T0).Recorded);
        Assert.Empty(inert.LoadCandidates(Region.Cn, Build, Template));
        Assert.Null(inert.LastFetch(Region.Cn, Build, Template));
        Assert.False(inert.RecordContradiction(Region.Cn, Build, Template, Template, "session-a", T0).Persisted);
        Assert.False(inert.IsRejected(Region.Cn, Build, Template, Template));
        // Nothing is ever on record, so a clear leaves nothing standing: 清空校准进度 does not report a failure for it.
        Assert.True(inert.ClearRejections(Region.Cn, Build));
        Assert.Equal(SharedPublication.Unknown, inert.Publication(Region.Cn, Build, Template));
        Assert.Empty(inert.RevokedCodes(Region.Cn, Build));
    }

    // ------------------------------------------------------------------------ publication (plan §18.5)

    [Fact]
    public void PublicationReadsTheLastIndexOnlyAndNeverTheNetwork()
    {
        var stored = Candidate(0xF001);
        var discarded = Candidate(0xF002);
        var revoked = Candidate(0xF003);
        var unknown = Candidate(0xF004);
        Assert.Equal(SharedPublication.Unknown, _store.Publication(Region.Cn, Build, stored.CodeSha256));

        var result = Bed.Fetched(SharedFetchStatus.Ok, stored) with
        {
            Discards = new[]
            {
                new SharedCodeDiscard(discarded.CodeSha256, "TIMEOUT",
                    new[] { new SharedSourceAttempt(SharedCalibrationSource.GithubRaw, SharedFetchOutcome.Timeout) }),
            },
            RevokedCodeSha256s = new[] { revoked.CodeSha256 },
        };
        _store.RecordFetch(Region.Cn, Build, Template, result, T0);

        Assert.Equal(SharedPublication.Published, _store.Publication(Region.Cn, Build, stored.CodeSha256));
        // Listed by the index though its file never arrived: published all the same.
        Assert.Equal(SharedPublication.Published, _store.Publication(Region.Cn, Build, discarded.CodeSha256));
        Assert.Equal(SharedPublication.Revoked, _store.Publication(Region.Cn, Build, revoked.CodeSha256));
        Assert.Equal(SharedPublication.Unknown, _store.Publication(Region.Cn, Build, unknown.CodeSha256));
        // Another build's bookkeeping says nothing about this one.
        Assert.Equal(SharedPublication.Unknown, _store.Publication(Region.Cn, OtherBuild, stored.CodeSha256));
        Assert.Throws<ArgumentException>(() => _store.Publication(Region.Cn, Build, "not-a-sha"));
    }

    /// <summary>
    /// Review 2026-12-14, item 42. A pasted code is looked up by its hash, not among the eight best: one the index
    /// published behind eight better-attested codes keeps what the index said about it - its submitters and its
    /// quarantine - instead of reading as an unattested, unrestricted code until the next download.
    /// </summary>
    [Fact]
    public void ACodeBehindTheEightBestIsStillFoundByItsHashWithItsHints()
    {
        var better = Enumerable.Range(0, SharedCalibrationIndex.MaxCandidates)
            .Select(index => Candidate(0xF100 + index, submitters: 5)).ToArray();
        var behind = Candidate(0xF001, submitters: 2) with { Quarantined = true, QuarantineEpoch = 3 };
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, better.Append(behind).ToArray()), T0);
        Assert.DoesNotContain(_store.LoadCandidates(Region.Cn, Build, Template), item => item.CodeSha256 == behind.CodeSha256);

        var found = _store.LoadCandidate(Region.Cn, Build, Template, behind.CodeSha256);

        Assert.NotNull(found);
        Assert.Equal(2, found!.Submitters);
        Assert.True(found.Quarantined);
        Assert.Equal(3, found.QuarantineEpoch);
        Assert.Null(_store.LoadCandidate(Region.Cn, Build, OtherTemplate, behind.CodeSha256));
        Assert.Null(_store.LoadCandidate(Region.Cn, Build, Template, Candidate(0xF0FF).CodeSha256));
    }

    /// <summary>
    /// Plan §18.6: the index's conflict mark survives in the state file. It puts a stored code after an equally
    /// attested one, never after one fewer players submitted - the order the index is downloaded in (audit
    /// 2026-10-03, ON1-1; until then it put a marked code last whatever its submitters, and this test pinned that).
    /// </summary>
    [Fact]
    public void AConflictingCodeIsOfferedAfterAnEquallyAttestedCodeButNotAfterALesserOne()
    {
        var conflicting = Candidate(0xF001, submitters: 9) with { Conflicting = true };
        var lone = Candidate(0xF002, submitters: 1);
        var tied = Candidate(0xF003, submitters: 1) with { Conflicting = true };
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, conflicting, tied, lone), T0);

        var offered = _store.LoadCandidates(Region.Cn, Build, Template);

        Assert.Equal(
            new[] { conflicting.CodeSha256, lone.CodeSha256, tied.CodeSha256 },
            offered.Select(candidate => candidate.CodeSha256).ToArray());
        Assert.True(offered[0].Conflicting);
        Assert.False(offered[1].Conflicting);
        Assert.Contains("\"conflicting\": true", File.ReadAllText(StateFile), StringComparison.Ordinal);
    }

    /// <summary>
    /// Plan §20.3: the index's shape prior survives in the state file, three-valued, and orders stored codes the way the
    /// index is downloaded - after submitters and the conflict mark, before age. A state file written before the field
    /// existed, or holding something else under its key, reads as "nothing known".
    /// </summary>
    [Fact]
    public void AShapePriorSurvivesTheStateFileAndOrdersCodesAfterTheConflictMark()
    {
        // Older publication first, so only the prior can put the newer code ahead of it.
        var older = Candidate(0xF001, submitters: 1) with { FirstPublishedAtUtc = T0.AddDays(-9) };
        var prior = Candidate(0xF002, submitters: 1) with { FirstPublishedAtUtc = T0.AddDays(-1), ShapePrior = true };
        var against = Candidate(0xF003, submitters: 1) with { FirstPublishedAtUtc = T0.AddDays(-10), ShapePrior = false };
        var marked = Candidate(0xF004, submitters: 1) with { FirstPublishedAtUtc = T0.AddDays(-11), ShapePrior = true, Conflicting = true };
        var many = Candidate(0xF005, submitters: 2);
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, older, prior, against, marked, many), T0);

        var offered = _store.LoadCandidates(Region.Cn, Build, Template);

        Assert.Equal(
            new[] { many.CodeSha256, prior.CodeSha256, against.CodeSha256, older.CodeSha256, marked.CodeSha256 },
            offered.Select(candidate => candidate.CodeSha256).ToArray());
        Assert.Null(offered[0].ShapePrior);
        Assert.True(offered[1].ShapePrior);
        Assert.False(offered[2].ShapePrior);
        Assert.Null(offered[3].ShapePrior);
        var state = File.ReadAllText(StateFile);
        Assert.Contains("\"shape_prior\": true", state, StringComparison.Ordinal);
        Assert.Contains("\"shape_prior\": false", state, StringComparison.Ordinal);

        // Written by a build before §20: no key at all. Something that is not a boolean reads the same way.
        File.WriteAllText(StateFile, state
            .Replace("\"shape_prior\": true", "\"shape_prior\": \"yes\"", StringComparison.Ordinal)
            .Replace(",\r\n      \"shape_prior\": false", string.Empty, StringComparison.Ordinal)
            .Replace(",\n      \"shape_prior\": false", string.Empty, StringComparison.Ordinal));
        Assert.DoesNotContain("\"shape_prior\": false", File.ReadAllText(StateFile), StringComparison.Ordinal);

        var reread = _store.LoadCandidates(Region.Cn, Build, Template);

        Assert.All(reread, candidate => Assert.Null(candidate.ShapePrior));
        Assert.Equal(5, reread.Count);
    }

    /// <summary>
    /// Plan §20.5: the text of a stored code, for 这份校准好用，告诉其他玩家 - only for exactly that code, only while it
    /// still decodes to it, and not once the index revoked it.
    /// </summary>
    [Fact]
    public void TheTextOfAStoredCodeIsGivenOnlyForThatCodeWhileItIsIntactAndNotRevoked()
    {
        var code = Candidate(0xF001);
        var other = Candidate(0xF002);
        Assert.Null(_store.CodeText(Region.Cn, Build, code.CodeSha256));

        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0);

        Assert.Equal(code.Code.Trim(), _store.CodeText(Region.Cn, Build, code.CodeSha256));
        Assert.Null(_store.CodeText(Region.Cn, Build, other.CodeSha256));
        Assert.Null(_store.CodeText(Region.Cn, OtherBuild, code.CodeSha256));
        Assert.Null(SharedCalibrationStore.Inert.CodeText(Region.Cn, Build, code.CodeSha256));
        Assert.Throws<ArgumentException>(() => _store.CodeText(Region.Cn, Build, "not-a-sha"));

        // Another code under the same twelve-digit name is not this code.
        File.WriteAllText(FileOf(code), other.Code);
        Assert.Null(_store.CodeText(Region.Cn, Build, code.CodeSha256));
        File.WriteAllText(FileOf(code), "not a code");
        Assert.Null(_store.CodeText(Region.Cn, Build, code.CodeSha256));
        File.WriteAllText(FileOf(code), code.Code);
        Assert.Equal(code.Code, _store.CodeText(Region.Cn, Build, code.CodeSha256));

        var revoking = Bed.Fetched(SharedFetchStatus.NoneForBuild) with { RevokedCodeSha256s = new[] { code.CodeSha256 } };
        _store.RecordFetch(Region.Cn, Build, Template, revoking, T0.AddHours(1));
        Assert.Null(_store.CodeText(Region.Cn, Build, code.CodeSha256));
    }

    /// <summary>Plan §18.4: the settled mark names one profile document and survives the other bookkeeping.</summary>
    [Fact]
    public void SettledIsKeyedByTheProfileDocumentAndSurvivesOtherWrites()
    {
        var document = new string('a', 64);
        var other = new string('b', 64);
        Assert.False(_store.IsSettled(Region.Cn, Build, document));

        Assert.True(_store.RecordSettled(Region.Cn, Build, document, T0));

        Assert.True(_store.IsSettled(Region.Cn, Build, document));
        Assert.False(_store.IsSettled(Region.Cn, Build, other));
        Assert.False(_store.IsSettled(Region.Cn, OtherBuild, document));
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, Candidate(0xF001)), T0.AddHours(1));
        _store.ClearRejections(Region.Cn, Build);
        Assert.True(_store.IsSettled(Region.Cn, Build, document));
        // A newly written document replaces the mark; the old one is no longer settled.
        Assert.True(_store.RecordSettled(Region.Cn, Build, other, T0.AddHours(2)));
        Assert.False(_store.IsSettled(Region.Cn, Build, document));
        Assert.True(_store.IsSettled(Region.Cn, Build, other));
        Assert.Throws<ArgumentException>(() => _store.IsSettled(Region.Cn, Build, "not-a-sha"));
    }

    /// <summary>
    /// Audit 2026-10-03, OE-2/OE-4: when a shared profile document began recording is kept with its hash and its
    /// code, survives the other bookkeeping, and is replaced by the next document written to the build's path.
    /// </summary>
    [Fact]
    public void TheBindTimeIsKeptPerProfileDocumentAndSurvivesOtherWrites()
    {
        var document = new string('a', 64);
        var other = new string('b', 64);
        var code = new string('c', 64);
        Assert.Null(_store.BoundSince(Region.Cn, Build, document));

        Assert.Null(_store.BoundCode(Region.Cn, Build, document));
        Assert.True(_store.RecordBound(Region.Cn, Build, document, code, T0));

        Assert.Equal(T0, _store.BoundSince(Region.Cn, Build, document));
        Assert.Equal(code, _store.BoundCode(Region.Cn, Build, document));
        Assert.Null(_store.BoundCode(Region.Cn, Build, other));
        Assert.Null(_store.BoundCode(Region.Cn, OtherBuild, document));
        Assert.Null(SharedCalibrationStore.Inert.BoundCode(Region.Cn, Build, document));
        Assert.Null(_store.BoundSince(Region.Cn, Build, other));
        Assert.Null(_store.BoundSince(Region.Cn, OtherBuild, document));
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, Candidate(0xF001)), T0.AddHours(1));
        _store.ClearRejections(Region.Cn, Build);
        _store.RecordSettled(Region.Cn, Build, document, T0.AddHours(1));
        Assert.Equal(T0, _store.BoundSince(Region.Cn, Build, document));
        Assert.Contains("\"records_from\"", File.ReadAllText(StateFile), StringComparison.Ordinal);

        Assert.True(_store.RecordBound(Region.Cn, Build, other, code, T0.AddHours(2)));
        Assert.Null(_store.BoundSince(Region.Cn, Build, document));
        Assert.Null(_store.BoundCode(Region.Cn, Build, document));
        Assert.Equal(code, _store.BoundCode(Region.Cn, Build, other));
        Assert.Equal(T0.AddHours(2), _store.BoundSince(Region.Cn, Build, other));
        Assert.Throws<ArgumentException>(() => _store.BoundSince(Region.Cn, Build, "not-a-sha"));
        Assert.Throws<ArgumentException>(() => _store.RecordBound(Region.Cn, Build, document, "not-a-sha", T0));
    }

    [Fact]
    public void AFetchThatReachedNoSourceChangesNoPublication()
    {
        var code = Candidate(0xF001);
        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.Ok, code), T0);

        _store.RecordFetch(Region.Cn, Build, Template, Bed.Fetched(SharedFetchStatus.IndexUnavailable), T0.AddHours(1));

        Assert.Equal(SharedPublication.Published, _store.Publication(Region.Cn, Build, code.CodeSha256));
    }
}
