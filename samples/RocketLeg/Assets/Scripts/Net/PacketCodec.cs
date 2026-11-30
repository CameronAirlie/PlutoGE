using System;
using System.Buffers.Binary;
using System.IO;
using System.Numerics;
using System.Text;

namespace RocketLeg.Scripts.Net;

/// <summary>Builds one little-endian message payload. Reuse an instance with <see cref="Reset"/>.</summary>
public sealed class PacketWriter
{
    private byte[] _buffer;
    private int _length;

    public PacketWriter(int capacity = 256) => _buffer = new byte[Math.Max(capacity, 16)];

    public ReadOnlySpan<byte> Written => _buffer.AsSpan(0, _length);

    public PacketWriter Reset()
    {
        _length = 0;
        return this;
    }

    public void U8(byte value) => Reserve(1)[0] = value;
    public void Bool(bool value) => U8(value ? (byte)1 : (byte)0);
    public void I8(sbyte value) => U8(unchecked((byte)value));
    public void U16(ushort value) => BinaryPrimitives.WriteUInt16LittleEndian(Reserve(2), value);
    public void U32(uint value) => BinaryPrimitives.WriteUInt32LittleEndian(Reserve(4), value);
    public void U64(ulong value) => BinaryPrimitives.WriteUInt64LittleEndian(Reserve(8), value);
    public void F16(float value) => BinaryPrimitives.WriteHalfLittleEndian(Reserve(2), (Half)value);
    public void F32(float value) => BinaryPrimitives.WriteSingleLittleEndian(Reserve(4), value);
    public void F64(double value) => BinaryPrimitives.WriteDoubleLittleEndian(Reserve(8), value);

    public void Vec3(Vector3 value)
    {
        F32(value.X);
        F32(value.Y);
        F32(value.Z);
    }

    public void Quat(Quaternion value)
    {
        F32(value.X);
        F32(value.Y);
        F32(value.Z);
        F32(value.W);
    }

    /// <summary>A UTF-8 string of at most 255 bytes, cut at a character boundary if longer.</summary>
    public void Str(string value)
    {
        var bytes = Encoding.UTF8.GetBytes(value ?? string.Empty);
        var length = Math.Min(bytes.Length, 255);
        while (length > 0 && length < bytes.Length && (bytes[length] & 0xC0) == 0x80) length--;
        U8((byte)length);
        bytes.AsSpan(0, length).CopyTo(Reserve(length));
    }

    private Span<byte> Reserve(int count)
    {
        if (_length + count > _buffer.Length) Array.Resize(ref _buffer, Math.Max(_buffer.Length * 2, _length + count));
        var span = _buffer.AsSpan(_length, count);
        _length += count;
        return span;
    }
}

/// <summary>
/// Reads one little-endian message payload. Every read is bounds-checked: malformed or truncated data throws
/// <see cref="InvalidDataException"/>, which the session treats as a protocol violation.
/// </summary>
public ref struct PacketReader
{
    private readonly ReadOnlySpan<byte> _data;
    private int _position;

    public PacketReader(ReadOnlySpan<byte> data)
    {
        _data = data;
        _position = 0;
    }

    public byte U8() => Take(1)[0];
    public bool Bool() => U8() != 0;
    public sbyte I8() => unchecked((sbyte)U8());
    public ushort U16() => BinaryPrimitives.ReadUInt16LittleEndian(Take(2));
    public uint U32() => BinaryPrimitives.ReadUInt32LittleEndian(Take(4));
    public ulong U64() => BinaryPrimitives.ReadUInt64LittleEndian(Take(8));
    public float F16() => Finite((float)BinaryPrimitives.ReadHalfLittleEndian(Take(2)));
    public float F32() => Finite(BinaryPrimitives.ReadSingleLittleEndian(Take(4)));
    public double F64()
    {
        var value = BinaryPrimitives.ReadDoubleLittleEndian(Take(8));
        return double.IsFinite(value) ? value : throw new InvalidDataException("Non-finite number in packet.");
    }

    public Vector3 Vec3() => new(F32(), F32(), F32());

    /// <summary>A rotation, renormalised; a degenerate one becomes the identity.</summary>
    public Quaternion Quat()
    {
        var value = new Quaternion(F32(), F32(), F32(), F32());
        var length = value.Length();
        return length > 1e-4f ? Quaternion.Normalize(value) : Quaternion.Identity;
    }

    public string Str() => Encoding.UTF8.GetString(Take(U8()));

    /// <summary>Rejects trailing bytes, which a well-formed message never has.</summary>
    public void End()
    {
        if (_position != _data.Length) throw new InvalidDataException("Unexpected trailing bytes in packet.");
    }

    private ReadOnlySpan<byte> Take(int count)
    {
        if (count < 0 || _position + count > _data.Length) throw new InvalidDataException("Truncated packet.");
        var span = _data.Slice(_position, count);
        _position += count;
        return span;
    }

    private static float Finite(float value) =>
        float.IsFinite(value) ? value : throw new InvalidDataException("Non-finite number in packet.");
}
