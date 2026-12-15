using System.Diagnostics;
using MentorRecorder.Collector.Protocol.Decoded;

namespace MentorRecorder.Collector.Capture;

public sealed partial class CaptureController
{
    /// <summary>Mutable counters of one capture session.</summary>
    private sealed class CaptureRun
    {
        private readonly Stopwatch _mono = Stopwatch.StartNew();
        private readonly Func<TimeSpan>? _uptime;
        private readonly TimeSpan _startedAt;
        private readonly HashSet<string> _connections = new(StringComparer.Ordinal);
        private long _packets;
        private long _decoded;
        private long _ipcDecoded;
        private long _decodeErrors;

        public CaptureRun(
            string captureSessionId,
            DateTimeOffset startedAtUtc,
            GameProcessDetection game,
            CaptureAdapterView? adapter,
            OodleMode oodle,
            bool readsGameExecutable,
            bool adapterWasExplicit = false,
            Func<TimeSpan>? uptime = null)
        {
            CaptureSessionId = captureSessionId;
            StartedAtUtc = startedAtUtc;
            GameProcessId = game.ProcessId;
            GameStartedAtUtc = game.StartedAtUtc;
            Adapter = adapter;
            OpenedAdapter = adapter;
            Oodle = oodle;
            ReadsGameExecutable = readsGameExecutable;
            AdapterWasExplicit = adapterWasExplicit;
            _uptime = uptime;
            _startedAt = uptime?.Invoke() ?? TimeSpan.Zero;
        }

        /// <summary>True when the user named this adapter rather than the software choosing it.</summary>
        public bool AdapterWasExplicit { get; }

        /// <summary>The running plan; grows, under the state gate, when the session takes a new path (ExtendPaths).</summary>
        public CapturePathPlan? PathPlan { get; set; }

        public string CaptureSessionId { get; }

        public DateTimeOffset StartedAtUtc { get; }

        private int? GameProcessId { get; }

        private DateTimeOffset? GameStartedAtUtc { get; }

        public bool Observes(GameProcessDetection game) => game.Running &&
            game.ProcessId == GameProcessId && game.StartedAtUtc is not null && game.StartedAtUtc == GameStartedAtUtc;

        /// <summary>Whether the observed incarnation is still listed; a failed listing says yes.</summary>
        public bool StillListed(GameProcessLocator locator) =>
            GameProcessId is not { } processId || locator.IsRunning(processId, GameStartedAtUtc);

        /// <summary>The planned selection recorded when the session row is created.</summary>
        public CaptureAdapterView? Adapter { get; }

        /// <summary>The primary reader actually opened at startup, published with the running session.</summary>
        public CaptureAdapterView? OpenedAdapter { get; set; }

        /// <summary>
        /// True when the automatic plan's selected card could not be opened at startup and
        /// <see cref="OpenedAdapter"/> is another candidate. Set once, before the run is published.
        /// </summary>
        public bool SelectedAdapterClosed { get; set; }

        public OodleMode Oodle { get; }

        public bool ReadsGameExecutable { get; }

        public TimeSpan Elapsed => _uptime is null ? _mono.Elapsed : _uptime() - _startedAt;

        public long PacketsObserved => Interlocked.Read(ref _packets);

        public long MessagesDecoded => Interlocked.Read(ref _decoded);

        public long IpcMessagesDecoded => Interlocked.Read(ref _ipcDecoded);

        public long DecodeErrors => Interlocked.Read(ref _decodeErrors);

        public int ConnectionCount
        {
            get
            {
                lock (_connections)
                {
                    return _connections.Count;
                }
            }
        }

        public void CountMessage(DecodedMessage message)
        {
            Interlocked.Increment(ref _packets);
            Interlocked.Increment(ref _decoded);
            if (message.SegmentType == FfxivFraming.SegmentTypeIpc)
                Interlocked.Increment(ref _ipcDecoded);

            lock (_connections)
            {
                if (_connections.Count < MaxTrackedConnections)
                {
                    _connections.Add(message.ConnectionKey);
                }
            }
        }

        public void CountDecodeError()
        {
            Interlocked.Increment(ref _packets);
            Interlocked.Increment(ref _decodeErrors);
        }
    }
}
