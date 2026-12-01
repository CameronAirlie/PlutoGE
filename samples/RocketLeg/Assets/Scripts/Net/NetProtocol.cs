using System;
using System.IO;
using System.Numerics;
using System.Text;

namespace RocketLeg.Scripts.Net;

/// <summary>Message channels. Each channel carries exactly one message type.</summary>
public static class NetChannel
{
    /// <summary>Client to server: <see cref="HelloMessage"/>.</summary>
    public const ushort Hello = 1;
    /// <summary>Server to client: <see cref="WelcomeMessage"/>, the seat assigned to this client.</summary>
    public const ushort Welcome = 2;
    /// <summary>Server to client: <see cref="RejectMessage"/>, sent before the server closes the connection.</summary>
    public const ushort Reject = 3;
    /// <summary>Client to server: the arena has loaded; start streaming snapshots. No payload.</summary>
    public const ushort Ready = 4;
    /// <summary>Client to server: <see cref="InputMessage"/>, the client's latest driving input.</summary>
    public const ushort Input = 5;
    /// <summary>Server to client: a <see cref="WorldSnapshot"/>.</summary>
    public const ushort Snapshot = 6;
    /// <summary>Server to client: a <see cref="NetMatchEvent"/>, timestamped on the snapshot timeline.</summary>
    public const ushort MatchEvent = 7;
    /// <summary>Server to client: <see cref="RosterMessage"/>, who sits in which slot.</summary>
    public const ushort Roster = 8;
    /// <summary>Client to server, echoed back unchanged on <see cref="Pong"/>: round-trip measurement.</summary>
    public const ushort Ping = 9;
    public const ushort Pong = 10;
    /// <summary>Client to server: this player votes to skip the goal replay being shown. No payload.</summary>
    public const ushort ReplaySkip = 11;
}

/// <summary>Protocol identity and limits shared by client and server.</summary>
public static class NetProtocol
{
    /// <summary>"RKLG": rejects connections from other games and stray tools.</summary>
    public const uint Magic = 0x474C4B52;
    /// <summary>Bump whenever any message layout changes; mismatched peers are turned away with a reason.</summary>
    public const ushort Version = 5;
    public const ushort DefaultPort = 7777;
    public const int MaxNameLength = 16;
    /// <summary>Largest message either side accepts; snapshots are a few hundred bytes.</summary>
    public const int MaxPayloadBytes = 64 * 1024;
    public const byte NoSlot = byte.MaxValue;

    /// <summary>
    /// A display-safe player name: letters, digits, spaces and a little punctuation, at most
    /// <see cref="MaxNameLength"/> characters. Names appear in rich-text HUD labels, so markup characters are dropped.
    /// </summary>
    public static string SanitizeName(string? name, string fallback = "PLAYER")
    {
        var builder = new StringBuilder(MaxNameLength);
        foreach (var character in name ?? string.Empty)
        {
            if (builder.Length >= MaxNameLength) break;
            if (char.IsLetterOrDigit(character) || character is ' ' or '-' or '_' or '.' or '!' or '?')
                builder.Append(char.ToUpperInvariant(character));
        }
        var result = builder.ToString().Trim();
        return result.Length > 0 ? result : fallback;
    }
}

public readonly record struct HelloMessage(ushort Version, string Name)
{
    public void Write(PacketWriter writer)
    {
        writer.U32(NetProtocol.Magic);
        writer.U16(Version);
        writer.Str(Name);
    }

    public static HelloMessage Read(ReadOnlySpan<byte> payload)
    {
        var reader = new PacketReader(payload);
        if (reader.U32() != NetProtocol.Magic) throw new InvalidDataException("Not a RocketLeg client.");
        var message = new HelloMessage(reader.U16(), reader.Str());
        reader.End();
        return message;
    }
}

/// <param name="Slot">The roster slot (and so the car) this client drives.</param>
/// <param name="SnapshotRate">Snapshots per second the server will send.</param>
public readonly record struct WelcomeMessage(byte Slot, byte SlotCount, ushort SnapshotRate)
{
    public void Write(PacketWriter writer)
    {
        writer.U8(Slot);
        writer.U8(SlotCount);
        writer.U16(SnapshotRate);
    }

    public static WelcomeMessage Read(ReadOnlySpan<byte> payload)
    {
        var reader = new PacketReader(payload);
        var message = new WelcomeMessage(reader.U8(), reader.U8(), reader.U16());
        reader.End();
        if (message.SlotCount == 0 || message.Slot >= message.SlotCount) throw new InvalidDataException("Invalid seat.");
        return message;
    }
}

public readonly record struct RejectMessage(string Reason)
{
    public void Write(PacketWriter writer) => writer.Str(Reason);

    public static RejectMessage Read(ReadOnlySpan<byte> payload)
    {
        var reader = new PacketReader(payload);
        var message = new RejectMessage(reader.Str());
        reader.End();
        return message;
    }
}

/// <summary>
/// Driving input quantised to a byte per axis, its sequence number, and the newest snapshot tick the client has
/// received (16 bytes). The acknowledgement is the server's flow control: it stops streaming to a client that falls
/// too far behind. The sequence comes back in snapshots (<see cref="CarFrame.InputSequence"/>) so a predicting
/// client can line the server's state up with its own history.
/// </summary>
public readonly record struct InputMessage(CarInput Input, uint AckTick, uint Sequence)
{
    public void Write(PacketWriter writer)
    {
        writer.U32(AckTick);
        writer.U32(Sequence);
        writer.I8(Quantise(Input.Throttle));
        writer.I8(Quantise(Input.Steer));
        writer.I8(Quantise(Input.Pitch));
        writer.I8(Quantise(Input.Roll));
        writer.U8((byte)Input.Buttons);
        writer.U8(Input.JumpPresses);
    }

    public static InputMessage Read(ReadOnlySpan<byte> payload)
    {
        var reader = new PacketReader(payload);
        var ack = reader.U32();
        var sequence = reader.U32();
        var input = new CarInput(reader.I8() / 127.0f, reader.I8() / 127.0f, reader.I8() / 127.0f, reader.I8() / 127.0f,
                                 (CarButtons)reader.U8(), reader.U8());
        reader.End();
        return new InputMessage(input.Sanitized(), ack, sequence);
    }

    private static sbyte Quantise(float value) => (sbyte)MathF.Round(Math.Clamp(value, -1.0f, 1.0f) * 127.0f);
}

public readonly record struct RosterEntry(bool Occupied, string Name);

public readonly record struct RosterMessage(RosterEntry[] Entries)
{
    public void Write(PacketWriter writer)
    {
        writer.U8((byte)Entries.Length);
        foreach (var entry in Entries)
        {
            writer.Bool(entry.Occupied);
            writer.Str(entry.Name);
        }
    }

    public static RosterMessage Read(ReadOnlySpan<byte> payload)
    {
        var reader = new PacketReader(payload);
        var entries = new RosterEntry[reader.U8()];
        for (var index = 0; index < entries.Length; index++)
            entries[index] = new RosterEntry(reader.Bool(), NetProtocol.SanitizeName(reader.Str(), string.Empty));
        reader.End();
        return new RosterMessage(entries);
    }
}

public enum MatchEventKind : byte
{
    Goal = 1,
    Demolition = 2,
    Shot = 3,
    Save = 4,
}

/// <summary>
/// A one-off match event, stamped with the server time it happened so the client plays it when its snapshot
/// playback reaches that moment (in step with what is on screen), not when it arrives.
/// </summary>
/// <param name="ActorSlot">Goal scorer, demolition attacker, or the player who shot or saved;
/// <see cref="NetProtocol.NoSlot"/> for none.</param>
/// <param name="TargetSlot">Demolition victim.</param>
public readonly record struct NetMatchEvent(
    MatchEventKind Kind,
    double Time,
    Team Team,
    byte ActorSlot,
    byte TargetSlot,
    float BallSpeed,
    bool OwnGoal,
    bool Overtime,
    Vector3 Position)
{
    public void Write(PacketWriter writer)
    {
        writer.U8((byte)Kind);
        writer.F64(Time);
        writer.U8((byte)Team);
        writer.U8(ActorSlot);
        writer.U8(TargetSlot);
        writer.F32(BallSpeed);
        writer.U8((byte)((OwnGoal ? 1 : 0) | (Overtime ? 2 : 0)));
        writer.Vec3(Position);
    }

    public static NetMatchEvent Read(ReadOnlySpan<byte> payload)
    {
        var reader = new PacketReader(payload);
        var kind = (MatchEventKind)reader.U8();
        var time = reader.F64();
        var team = (Team)reader.U8();
        var actor = reader.U8();
        var target = reader.U8();
        var speed = reader.F32();
        var flags = reader.U8();
        var position = reader.Vec3();
        reader.End();
        if (!Enum.IsDefined(kind) || !Enum.IsDefined(team)) throw new InvalidDataException("Unknown match event.");
        return new NetMatchEvent(kind, time, team, actor, target, speed, (flags & 1) != 0, (flags & 2) != 0, position);
    }
}

/// <summary>
/// A round-trip probe, echoed back unchanged. <see cref="ReportedRoundTripMs"/> is the sender's latest measured
/// round trip (negative before the first), so the host can show each player's ping.
/// </summary>
public readonly record struct PingMessage(double SentAt, float ReportedRoundTripMs = -1.0f)
{
    public void Write(PacketWriter writer)
    {
        writer.F64(SentAt);
        writer.F32(ReportedRoundTripMs);
    }

    public static PingMessage Read(ReadOnlySpan<byte> payload)
    {
        var reader = new PacketReader(payload);
        var message = new PingMessage(reader.F64(), reader.F32());
        reader.End();
        return message;
    }
}
