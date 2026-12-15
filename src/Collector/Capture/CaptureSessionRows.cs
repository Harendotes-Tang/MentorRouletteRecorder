using MentorRecorder.Collector.Domain;
using MentorRecorder.Collector.Domain.Time;

namespace MentorRecorder.Collector.Capture;

/// <summary>
/// The <c>capture_sessions</c> row of each capture <see cref="CaptureController"/> starts. Without a database every
/// call succeeds and writes nothing; a failure is logged, and only <see cref="Record"/> reports one.
/// </summary>
/// <param name="services">The controller's services: database, session repository, clock, logger and version.</param>
internal sealed class CaptureSessionRows(CaptureServices services)
{
    /// <summary>Inserts the row a capture starts with; false, with the reason, when it could not be written.</summary>
    /// <param name="captureSessionId">The session.</param>
    /// <param name="startedAtUtc">When it started.</param>
    /// <param name="adapterId">The card it was started on, if any.</param>
    /// <param name="game">The client it observes.</param>
    /// <param name="profile">The profile in force.</param>
    /// <param name="failure">Why the row could not be written.</param>
    internal bool Record(
        string captureSessionId, DateTimeOffset startedAtUtc, string? adapterId, GameProcessDetection game,
        ProfileStatusSnapshot profile, out Exception? failure)
    {
        failure = null;
        if (services.Database is not { } database || services.Sessions is not { } sessions)
        {
            return true;
        }

        try
        {
            var inserted = database.RunInTransaction(tx => sessions.Insert(
                new CaptureSession
                {
                    CaptureSessionId = captureSessionId,
                    StartedAtUtc = startedAtUtc,
                    CollectorVersion = services.CollectorVersion,
                    Region = game.Region,
                    GameBuild = game.GameBuild,
                    ProtocolProfileId = profile.ProfileId,
                    ProfileStatus = profile.Status,
                    AdapterId = adapterId,
                },
                tx));
            if (!inserted)
            {
                failure = new InvalidDataException("capture session already exists");
                services.Logger.WriteError("capture", "session_row_duplicate", failure);
                return false;
            }

            return true;
        }
        catch (Exception ex) when (ExceptionFilter.Recoverable(ex))
        {
            // Diagnostics-only capture may continue without the audit row, but a verified live
            // session cannot: later run writes would fail their capture_session foreign key.
            services.Logger.WriteError("capture", "session_row_failed", ex);
            failure = ex;
            return false;
        }
    }

    /// <summary>Closes the row of a capture that ended; a failure is only logged.</summary>
    /// <param name="captureSessionId">The session.</param>
    /// <param name="reason">Why it ended.</param>
    internal void Close(string captureSessionId, CaptureEndReason reason)
    {
        if (services.Database is not { } database || services.Sessions is not { } sessions)
        {
            return;
        }

        try
        {
            database.RunInTransaction(tx => sessions.Close(
                captureSessionId, UtcTimestamp.Truncate(services.Clock.UtcNow), reason, tx));
        }
        catch (Exception ex) when (ExceptionFilter.Recoverable(ex))
        {
            services.Logger.WriteError("capture", "session_close_failed", ex);
        }
    }
}
