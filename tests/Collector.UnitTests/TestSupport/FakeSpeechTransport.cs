using System.Collections.Concurrent;
using System.Text;
using MentorRecorder.Collector.Speech;

namespace MentorRecorder.Collector.UnitTests;

/// <summary>
/// A speech transport that answers from a script and remembers what it was asked. No test in this
/// project opens a connection: everything goes through this delegate.
/// </summary>
internal sealed class FakeSpeechTransport
{
    private readonly Func<SpeechHttpRequest, CancellationToken, Task<SpeechTransportResponse>> _answer;
    private readonly ConcurrentQueue<SpeechHttpRequest> _requests = new();

    public FakeSpeechTransport(Func<SpeechHttpRequest, CancellationToken, Task<SpeechTransportResponse>>? answer = null)
    {
        _answer = answer ?? ((request, _) => Task.FromResult(Wav(request)));
    }

    public IReadOnlyList<SpeechHttpRequest> Requests => _requests.ToArray();

    public Task<SpeechTransportResponse> Send(SpeechHttpRequest request, CancellationToken cancellationToken)
    {
        _requests.Enqueue(request);
        return _answer(request, cancellationToken);
    }

    public static SpeechTransportResponse Wav(SpeechHttpRequest request, byte[]? body = null, string? mediaType = "audio/wav") =>
        new(200, request.Uri, mediaType, null, new MemoryStream(body ?? WaveFile.Silence()));

    public static SpeechTransportResponse Status(SpeechHttpRequest request, int status, string body = "") =>
        new(status, request.Uri, "text/plain", null, new MemoryStream(Encoding.UTF8.GetBytes(body)));

    /// <summary>An audio/wav answer from the address asked, with this body, declared length and status.</summary>
    public static SpeechTransportResponse Body(
        SpeechHttpRequest request, Stream body, long? declaredLength = null, int status = 200) =>
        new(status, request.Uri, "audio/wav", declaredLength, body);

    /// <summary>A transport that never answers: every request waits until it is cancelled.</summary>
    public static FakeSpeechTransport NeverAnswers() => new(async (request, token) =>
    {
        await Task.Delay(Timeout.Infinite, token);
        return Wav(request);
    });
}
