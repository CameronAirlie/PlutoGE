using System;
using System.IO;
using System.Numerics;

namespace RocketLeg.Scripts.Net;

/// <summary>A rigid body's pose and motion at one instant.</summary>
public readonly record struct BodyFrame(Vector3 Position, Quaternion Rotation, Vector3 Velocity, Vector3 AngularVelocity)
{
    /// <summary>
    /// A body that moves further than this between two frames was teleported (kickoff, demolition, respawn): it
    /// snaps instead of sweeping across the arena.
    /// </summary>
    public const float TeleportDistance = 8.0f;

    /// <summary>
    /// The body <paramref name="amount"/> (0..1) of the way from <paramref name="from"/> to <paramref name="to"/>;
    /// the nearer frame when it teleported between them.
    /// </summary>
    public static BodyFrame Interpolate(in BodyFrame from, in BodyFrame to, float amount)
    {
        if (Vector3.DistanceSquared(from.Position, to.Position) > TeleportDistance * TeleportDistance)
            return amount < 0.5f ? from : to;
        return new BodyFrame(Vector3.Lerp(from.Position, to.Position, amount),
                             Quaternion.Slerp(from.Rotation, to.Rotation, amount),
                             Vector3.Lerp(from.Velocity, to.Velocity, amount),
                             Vector3.Lerp(from.AngularVelocity, to.AngularVelocity, amount));
    }
}

/// <param name="InputSequence">The last input the driving client sent that the server has received; 0 for none.</param>
/// <param name="InputAge">Seconds between that input arriving and this snapshot.</param>
public readonly record struct CarFrame(BodyFrame Body, CarStatus Status, uint InputSequence = 0, float InputAge = 0.0f);

/// <summary>
/// The whole replicated game state at one server instant: match, per-slot stats, cars in slot order, ball and boost
/// pads. The server sends one at its snapshot rate; clients play them back with interpolation.
/// </summary>
public sealed class WorldSnapshot
{
    /// <summary>The pads' ready flags travel as one 64-bit mask.</summary>
    public const int MaxPads = 64;
    public const int MaxCars = 8;

    public uint Tick { get; init; }
    /// <summary>Server seconds since it started hosting.</summary>
    public double Time { get; init; }
    public MatchSnapshot Match { get; init; }
    public PlayerStatsData[] Stats { get; init; } = Array.Empty<PlayerStatsData>();
    public CarFrame[] Cars { get; init; } = Array.Empty<CarFrame>();
    public BodyFrame Ball { get; init; }
    /// <summary>The server holds the ball still (kickoff countdown, parked after a goal); clients stop predicting it.</summary>
    public bool BallFrozen { get; init; }
    public int PadCount { get; init; }
    public ulong PadsReady { get; init; }

    public bool IsPadReady(int pad) => pad is >= 0 and < MaxPads && (PadsReady & (1UL << pad)) != 0;

    public void Write(PacketWriter writer)
    {
        writer.U32(Tick);
        writer.F64(Time);
        WriteMatch(writer, Match);
        writer.U8((byte)Cars.Length);
        for (var slot = 0; slot < Cars.Length; slot++)
        {
            var stats = slot < Stats.Length ? Stats[slot] : default;
            writer.U16((ushort)Math.Clamp(stats.Goals, 0, ushort.MaxValue));
            writer.U16((ushort)Math.Clamp(stats.Demolitions, 0, ushort.MaxValue));
            writer.U16((ushort)Math.Clamp(stats.Touches, 0, ushort.MaxValue));
            writer.U16((ushort)Math.Clamp(stats.Shots, 0, ushort.MaxValue));
            writer.U16((ushort)Math.Clamp(stats.Saves, 0, ushort.MaxValue));
            WriteBody(writer, Cars[slot].Body);
            WriteStatus(writer, Cars[slot].Status);
            writer.U32(Cars[slot].InputSequence);
            writer.F32(Cars[slot].InputAge);
        }
        WriteBody(writer, Ball);
        writer.Bool(BallFrozen);
        writer.U8((byte)PadCount);
        writer.U64(PadsReady);
    }

    public static WorldSnapshot Read(ReadOnlySpan<byte> payload)
    {
        var reader = new PacketReader(payload);
        var tick = reader.U32();
        var time = reader.F64();
        var match = ReadMatch(ref reader);
        var carCount = reader.U8();
        if (carCount > MaxCars) throw new InvalidDataException("Too many cars in snapshot.");
        var stats = new PlayerStatsData[carCount];
        var cars = new CarFrame[carCount];
        for (var slot = 0; slot < carCount; slot++)
        {
            stats[slot] = new PlayerStatsData(reader.U16(), reader.U16(), reader.U16(), reader.U16(), reader.U16());
            cars[slot] = new CarFrame(ReadBody(ref reader), ReadStatus(ref reader), reader.U32(), reader.F32());
        }
        var ball = ReadBody(ref reader);
        var ballFrozen = reader.Bool();
        var padCount = reader.U8();
        var pads = reader.U64();
        reader.End();
        if (padCount > MaxPads) throw new InvalidDataException("Too many pads in snapshot.");
        return new WorldSnapshot
        {
            Tick = tick, Time = time, Match = match, Stats = stats, Cars = cars, Ball = ball, BallFrozen = ballFrozen, PadCount = padCount, PadsReady = pads,
        };
    }

    private static void WriteMatch(PacketWriter writer, in MatchSnapshot match)
    {
        writer.U8((byte)match.Phase);
        writer.U16((ushort)Math.Clamp(match.BlueScore, 0, ushort.MaxValue));
        writer.U16((ushort)Math.Clamp(match.OrangeScore, 0, ushort.MaxValue));
        writer.F32(match.ClockSeconds);
        writer.F32(match.CountdownSeconds);
        var flags = (match.Overtime ? 1 : 0) | (match.ClockRunning ? 2 : 0) |
                    (match.Winner is not null ? 4 : 0) | (match.Winner == Team.Orange ? 8 : 0);
        writer.U8((byte)flags);
        writer.F32(match.Replay.SecondsRemaining);
        writer.U8((byte)Math.Clamp(match.Replay.SkipVotes, 0, byte.MaxValue));
        writer.U8((byte)Math.Clamp(match.Replay.VotersNeeded, 0, byte.MaxValue));
    }

    private static MatchSnapshot ReadMatch(ref PacketReader reader)
    {
        var phase = (MatchPhase)reader.U8();
        if (!Enum.IsDefined(phase)) throw new InvalidDataException("Unknown match phase.");
        var blue = reader.U16();
        var orange = reader.U16();
        var clock = reader.F32();
        var countdown = reader.F32();
        var flags = reader.U8();
        Team? winner = (flags & 4) == 0 ? null : (flags & 8) != 0 ? Team.Orange : Team.Blue;
        var replay = new ReplayStatus(reader.F32(), reader.U8(), reader.U8());
        return new MatchSnapshot(phase, blue, orange, clock, (flags & 1) != 0, (flags & 2) != 0, countdown, winner, replay);
    }

    private static void WriteBody(PacketWriter writer, in BodyFrame body)
    {
        writer.Vec3(body.Position);
        writer.Quat(body.Rotation);
        writer.Vec3(body.Velocity);
        writer.Vec3(body.AngularVelocity);
    }

    private static BodyFrame ReadBody(ref PacketReader reader) => new(reader.Vec3(), reader.Quat(), reader.Vec3(), reader.Vec3());

    // Small, bounded values travel as half floats: plenty for a gauge, a wheel or a countdown.
    private static void WriteStatus(PacketWriter writer, in CarStatus status)
    {
        writer.U16((ushort)status.Flags);
        writer.F16(status.Boost);
        writer.F16(status.SteerAngle);
        writer.F16(status.FlipTimeRemaining);
        writer.F16(status.RespawnTimeRemaining);
        writer.Vec3(status.Velocity);
        writer.F16(status.WheelExtension.X);
        writer.F16(status.WheelExtension.Y);
        writer.F16(status.WheelExtension.Z);
        writer.F16(status.WheelExtension.W);
    }

    private static CarStatus ReadStatus(ref PacketReader reader)
    {
        var flags = (CarStatusFlags)reader.U16();
        var boost = reader.F16();
        var steer = reader.F16();
        var flip = reader.F16();
        var respawn = reader.F16();
        var velocity = reader.Vec3();
        var wheels = new Vector4(reader.F16(), reader.F16(), reader.F16(), reader.F16());
        return new CarStatus(boost, flags, steer, flip, respawn, velocity, wheels);
    }
}
