using Machina.Decoders;
using Machina.FFXIV;
using Machina.Headers;
using Machina.Infrastructure;

namespace MentorRecorder.Collector.Capture;

/// <summary>Each owned TCP stream has separate inbound and outbound Machina IP, TCP and bundle state.</summary>
internal sealed class FirstPacketDecoder : IFirstPacketDecoder
{
    private readonly Chain _inbound, _outbound;
    private readonly TCPConnection _connection;
    private readonly Action<TCPConnection, long, byte[], bool> _message;

    internal FirstPacketDecoder(TCPConnection connection, Action<TCPConnection, long, byte[], bool> message)
    {
        _connection = connection; _message = message;
        _inbound = new(connection.RemoteIP, connection.LocalIP, connection.RemotePort, connection.LocalPort);
        _outbound = new(connection.LocalIP, connection.RemoteIP, connection.LocalPort, connection.RemotePort);
    }

    public void Feed(byte[] ipv4, bool inbound)
    {
        var chain = inbound ? _inbound : _outbound;
        chain.IP.FilterAndStoreData(ipv4, ipv4.Length);
        while (chain.IP.GetNextIPPayload() is { } tcp) chain.TCP.FilterAndStoreData(tcp);
        while (chain.TCP.GetNextTCPDatagram() is { } datagram)
        {
            chain.Bundle.StoreData(datagram);
            while (chain.Bundle.GetNextFFXIVMessage() is { } result)
                Deliver(result.Item1, result.Item2, inbound);
        }
    }

    /// <summary>
    /// Hands one message on. What the consumer throws leaves marked (<see cref="FirstPacketConsumerException"/>), so the
    /// buffer does not take it for this decoder failing; running out of memory leaves as it is.
    /// </summary>
    private void Deliver(long epoch, byte[] message, bool inbound)
    {
        try
        {
            _message(_connection, epoch, message, inbound);
        }
        catch (Exception error) when (ExceptionFilter.Recoverable(error))
        {
            throw new FirstPacketConsumerException(error);
        }
    }

    private sealed class Chain(uint source, uint target, ushort sourcePort, ushort targetPort)
    {
        internal readonly IPDecoder IP = new(source, target, IPProtocol.TCP);
        internal readonly TCPDecoder TCP = new(sourcePort, targetPort);
        internal readonly FFXIVBundleDecoder Bundle = new();
    }
}

/// <summary>
/// What the consumer of a decoder's messages threw - the queue, the pipeline and the state machine behind it - carried out
/// of <see cref="IFirstPacketDecoder.Feed"/> as itself (<see cref="Exception.InnerException"/>). It is not the decoder
/// failing, so it does not cost a direction as a decoder failure does: it faults the capture (review 2026-12-16, CR C1).
/// </summary>
/// <param name="consumerError">What the consumer threw.</param>
internal sealed class FirstPacketConsumerException(Exception consumerError)
    : Exception(consumerError.Message, consumerError);
