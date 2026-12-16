using MentorRecorder.Collector.Capture;
using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.StateMachine;
using MentorRecorder.Collector.Ipc;
using MentorRecorder.Collector.Protocol.Calibration;
using MentorRecorder.Collector.Protocol.Decoded;
using MentorRecorder.Collector.Protocol.Pipeline;
using MentorRecorder.Collector.Protocol.Profiles;
using MentorRecorder.Collector.Storage.Repositories;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// What CalibrationPipelineTests, CalibrationEvidenceOnDiskTests and CalibrationCardWaitTests share: a live
/// pipeline for a CN build no profile matches, calibration services writing local profiles under the test's own
/// folder, and a capture session started on it.
/// </summary>
public abstract class CalibrationPipelineTestBase : IDisposable
{
    protected const string Build = "2026.09.01.0000.0000";
    private protected readonly TempDirectory _localRoot = TempDirectory.Reserve();

    public void Dispose() => _localRoot.Dispose();

    protected static ProfileSelection NoProfile(GameProcessDetection game) => new(
        ProfileCompatibilityStatus.Unsupported, ProfileBinding.FailClosed, null, game.Region, game.GameBuild,
        ProfileSelector.NoProfileMatchesReason);

    protected static GameProcessDetection NewBuild =>
        GameProcessDetection.NotRunning with { Region = Region.Cn, GameBuild = Build };

    /// <summary>Calibration services over the test's local root.</summary>
    /// <param name="template">
    /// Template to calibrate from; <see cref="CalibrationObserverTests.Template"/> by default.
    /// </param>
    protected CalibrationServices Services(CalibrationTemplate? template = null)
    {
        var selected = template ?? CalibrationObserverTests.Template();
        return new(
            _ => selected,
            () =>
            {
                var selector = new ProfileSelector(ProfileCatalog.LoadMerged(null, _localRoot.Path));
                return game => selector.Select(game.Region, game.GameBuild);
            },
            (draft, chosen, build, now) => LocalProfileWriter.Prepare(draft, chosen, build, now, _localRoot.Path));
    }

    private protected static LiveProtocolPipeline Pipeline(TestDatabase db, CalibrationServices services) =>
        new(db.Database, db.Clock, new LiveEventBus(db.Clock), NoProfile, null, services);

    /// <summary>A pipeline refreshed for the new build, with a capture session started on it.</summary>
    private protected static LiveProtocolPipeline Started(TestDatabase db, CalibrationServices services, out string sessionId)
    {
        var pipeline = Pipeline(db, services);
        pipeline.Refresh(NewBuild);
        sessionId = db.OpenCaptureSession(Region.Cn, Build);
        pipeline.OnCaptureStarted(sessionId);
        return pipeline;
    }

    private protected static IReadOnlyList<MentorRun> AllRuns(TestDatabase db) =>
        new RunRepository(db.Database).Query(null, null, 1, 50).Items;

    protected static void Feed(LiveProtocolPipeline pipeline, string sessionId, IEnumerable<DecodedMessage> traffic)
    {
        foreach (var message in traffic)
        {
            pipeline.Accept(message with { CaptureSessionId = sessionId });
        }
    }
}
