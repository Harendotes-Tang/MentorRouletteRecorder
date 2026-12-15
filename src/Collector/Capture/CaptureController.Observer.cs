using MentorRecorder.Collector.Contracts.Texts;
using MentorRecorder.Collector.Protocol.Decoded;

namespace MentorRecorder.Collector.Capture;

public sealed partial class CaptureController
{
    /// <summary>Bridges one capture source to this session's counters and bounded queue.</summary>
    private sealed class Observer : ICaptureSourceObserver
    {
        private readonly CaptureController _controller;
        private readonly CaptureRun _run;
        private readonly DecodedMessageQueue _queue;
        private readonly long _generation;

        public Observer(CaptureController controller, CaptureRun run, DecodedMessageQueue queue, long generation)
        {
            _controller = controller;
            _run = run;
            _queue = queue;
            _generation = generation;
        }

        public void OnMessage(DecodedMessage message)
        {
            var clock = _controller._services.Clock;
            message.QueuedAt = (clock, clock.Elapsed);
            _run.CountMessage(message);
            message.PreviousDecodeErrors = _run.DecodeErrors;
            _queue.Offer(message);
            if (message.SegmentType == FfxivFraming.SegmentTypeIpc)
                _controller.NoteDecoded(_generation);
        }

        public void OnDecodeError()
        {
            _run.CountDecodeError();
            _controller.NoteDecodeError(_generation);
        }

        public void OnFault(string reason, Exception? error) => _controller.OnFault(reason, error, _generation);

        public void OnFault(UserText reason, Exception? error) => _controller.OnFault(reason, error, _generation);

        public void OnConnectionClosed() => _controller.OnConnectionLost(_queue, _generation);

        public void OnDirectionDamaged(string connectionKey, MessageDirection direction) =>
            _controller.OnDirectionDamaged(_queue, _generation, connectionKey, direction);
    }
}
