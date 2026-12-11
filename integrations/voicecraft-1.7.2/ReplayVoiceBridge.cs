using System;
using System.Buffers.Binary;
using System.Net;
using System.Net.Sockets;
using System.Text;

namespace VoiceCraft.ReplayIntegration;

/// <summary>
/// Мост VoiceCraft 1.7.2 -> BedrockReplay (локальный UDP 127.0.0.1:24455).
/// Отправляет моно-аудио каждого игрока (ПОСЛЕ пользовательских голосовых эффектов app:fx,
/// но ДО 3D-позиционирования слушателя), чтобы в Replay-режиме голос двигался
/// в реальном 3D относительно камеры повтора и попадал в MP4-экспорт.
/// </summary>
public sealed class ReplayVoiceBridge : IDisposable
{
    public const int DefaultPort = 24455;
    private const byte ProtocolVersion = 1;

    [Flags]
    public enum PacketFlags : byte
    {
        Spatial3D = 1 << 0,
        Ambient2D = 1 << 1,
        Float32Samples = 1 << 2,
        HasVoiceFx = 1 << 3
    }

    private readonly UdpClient _udp;
    private readonly IPEndPoint _target;
    private uint _sequence;
    private bool _disposed;

    public ReplayVoiceBridge(string host = "127.0.0.1", int port = DefaultPort)
    {
        _target = new IPEndPoint(IPAddress.Parse(host), port);
        _udp = new UdpClient();
    }

    /// <summary>
    /// Отправляет моно PCM (float32 [-1..1]) одного игрока.
    /// Вызывайте в аудио-пайплайне VoiceCraft 1.7.2 для:
    /// 1) входящих декодированных кадров других игроков (после их голосовых эффектов app:fx);
    /// 2) собственного микрофона локального игрока (после гейта/усиления/эффектов).
    /// </summary>
    public void SendSpeakerFloatPcm(
        string playerName,
        ReadOnlySpan<float> monoSamples,
        ushort sampleRate = 48000,
        ushort fxId = 0,
        ushort rangeBlocks = 48,
        bool spatial3D = true)
    {
        if (_disposed || string.IsNullOrWhiteSpace(playerName) || monoSamples.IsEmpty) return;

        // Режем длинные буферы на кадры по 960 сэмплов (20 мс @ 48 кГц) для UDP MTU
        const int maxPerPacket = 960;
        var offset = 0;
        while (offset < monoSamples.Length)
        {
            var count = Math.Min(maxPerPacket, monoSamples.Length - offset);
            SendChunkFloat(playerName, monoSamples.Slice(offset, count), sampleRate, fxId, rangeBlocks, spatial3D);
            offset += count;
        }
    }

    /// <summary>
    /// Отправляет моно PCM (int16) одного игрока.
    /// </summary>
    public void SendSpeakerInt16Pcm(
        string playerName,
        ReadOnlySpan<short> monoSamples,
        ushort sampleRate = 48000,
        ushort fxId = 0,
        ushort rangeBlocks = 48,
        bool spatial3D = true)
    {
        if (_disposed || string.IsNullOrWhiteSpace(playerName) || monoSamples.IsEmpty) return;

        const int maxPerPacket = 960;
        var offset = 0;
        while (offset < monoSamples.Length)
        {
            var count = Math.Min(maxPerPacket, monoSamples.Length - offset);
            SendChunkInt16(playerName, monoSamples.Slice(offset, count), sampleRate, fxId, rangeBlocks, spatial3D);
            offset += count;
        }
    }

    private void SendChunkFloat(
        string playerName,
        ReadOnlySpan<float> samples,
        ushort sampleRate,
        ushort fxId,
        ushort rangeBlocks,
        bool spatial3D)
    {
        var nameBytes = Encoding.UTF8.GetBytes(playerName);
        if (nameBytes.Length == 0 || nameBytes.Length > 64) return;

        var totalBytes = 19 + nameBytes.Length + samples.Length * 4;
        var packet = new byte[totalBytes];
        var flags = (spatial3D ? PacketFlags.Spatial3D : PacketFlags.Ambient2D)
            | PacketFlags.Float32Samples
            | (fxId != 0 ? PacketFlags.HasVoiceFx : 0);

        WriteHeader(packet, flags, sampleRate, ++_sequence, fxId, rangeBlocks, (byte)nameBytes.Length, (ushort)samples.Length);
        Buffer.BlockCopy(nameBytes, 0, packet, 19, nameBytes.Length);
        var payloadOffset = 19 + nameBytes.Length;
        for (var i = 0; i < samples.Length; i++)
        {
            BinaryPrimitives.WriteSingleLittleEndian(packet.AsSpan(payloadOffset + i * 4, 4), samples[i]);
        }

        try { _udp.Send(packet, packet.Length, _target); } catch { /* BedrockReplay может быть не запущен */ }
    }

    private void SendChunkInt16(
        string playerName,
        ReadOnlySpan<short> samples,
        ushort sampleRate,
        ushort fxId,
        ushort rangeBlocks,
        bool spatial3D)
    {
        var nameBytes = Encoding.UTF8.GetBytes(playerName);
        if (nameBytes.Length == 0 || nameBytes.Length > 64) return;

        var totalBytes = 19 + nameBytes.Length + samples.Length * 2;
        var packet = new byte[totalBytes];
        var flags = (spatial3D ? PacketFlags.Spatial3D : PacketFlags.Ambient2D)
            | (fxId != 0 ? PacketFlags.HasVoiceFx : 0);

        WriteHeader(packet, flags, sampleRate, ++_sequence, fxId, rangeBlocks, (byte)nameBytes.Length, (ushort)samples.Length);
        Buffer.BlockCopy(nameBytes, 0, packet, 19, nameBytes.Length);
        var payloadOffset = 19 + nameBytes.Length;
        for (var i = 0; i < samples.Length; i++)
        {
            BinaryPrimitives.WriteInt16LittleEndian(packet.AsSpan(payloadOffset + i * 2, 2), samples[i]);
        }

        try { _udp.Send(packet, packet.Length, _target); } catch { /* ignore */ }
    }

    private static void WriteHeader(
        byte[] packet,
        PacketFlags flags,
        ushort sampleRate,
        uint sequence,
        ushort fxId,
        ushort rangeBlocks,
        byte nameLen,
        ushort sampleCount)
    {
        packet[0] = (byte)'V';
        packet[1] = (byte)'C';
        packet[2] = (byte)'R';
        packet[3] = (byte)'V';
        packet[4] = ProtocolVersion;
        packet[5] = (byte)flags;
        BinaryPrimitives.WriteUInt16LittleEndian(packet.AsSpan(6, 2), sampleRate);
        BinaryPrimitives.WriteUInt32LittleEndian(packet.AsSpan(8, 4), sequence);
        BinaryPrimitives.WriteUInt16LittleEndian(packet.AsSpan(12, 2), fxId);
        BinaryPrimitives.WriteUInt16LittleEndian(packet.AsSpan(14, 2), rangeBlocks);
        packet[16] = nameLen;
        BinaryPrimitives.WriteUInt16LittleEndian(packet.AsSpan(17, 2), sampleCount);
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        _udp.Dispose();
    }
}
