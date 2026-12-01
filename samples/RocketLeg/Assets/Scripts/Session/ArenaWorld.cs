using System;
using System.Collections.Generic;
using System.Linq;
using System.Numerics;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Net;
using RocketLeg.Scripts.Replay;

namespace RocketLeg.Scripts.Session;

/// <summary>
/// The replicated objects of the arena scene in a stable order that every machine agrees on: cars by team then
/// player number (a car's index is its roster slot), the ball, and boost pads by position. It captures the
/// simulated state into a <see cref="WorldSnapshot"/> and applies one to replicas.
/// </summary>
public sealed class ArenaWorld
{
    private ArenaWorld(ArcadeCarController[] cars, RocketBall? ball, BoostPad[] pads)
    {
        Cars = cars;
        Ball = ball;
        Pads = pads;
    }

    public IReadOnlyList<ArcadeCarController> Cars { get; }
    public RocketBall? Ball { get; }
    public IReadOnlyList<BoostPad> Pads { get; }

    public static ArenaWorld FindInScene(GameObject? ball)
    {
        var cars = GameObject.FindByTag("car")
            .Select(entity => entity.GetComponent<ArcadeCarController>())
            .OfType<ArcadeCarController>()
            .OrderBy(car => car.Team)
            .ThenBy(car => car.PlayerNumber)
            .ThenBy(car => car.GameObject.Name, StringComparer.Ordinal)
            .Take(WorldSnapshot.MaxCars)
            .ToArray();
        var pads = GameObject.FindByTag("boost-pad")
            .Select(entity => entity.GetComponent<BoostPad>())
            .OfType<BoostPad>()
            .OrderBy(pad => MathF.Round(pad.GameObject.WorldPosition.X, 2))
            .ThenBy(pad => MathF.Round(pad.GameObject.WorldPosition.Z, 2))
            .Take(WorldSnapshot.MaxPads)
            .ToArray();
        ball ??= GameObject.Find("Ball");
        return new ArenaWorld(cars, ball?.GetComponent<RocketBall>(), pads);
    }

    public int SlotOf(ArcadeCarController? car)
    {
        if (car is null) return -1;
        for (var slot = 0; slot < Cars.Count; slot++)
            if (Cars[slot].EntityId == car.EntityId) return slot;
        return -1;
    }

    public ArcadeCarController? CarAt(int slot) => slot >= 0 && slot < Cars.Count ? Cars[slot] : null;

    /// <summary>Hands simulation to the server: every car, the ball and the pads become mirrors.</summary>
    public void EnterReplicaMode()
    {
        foreach (var car in Cars) car.EnterReplicaMode();
        Ball?.EnterReplicaMode();
        foreach (var pad in Pads) pad.EnterReplicaMode();
    }

    public WorldSnapshot Capture(IMatchState match, uint tick, double time)
    {
        var cars = new CarFrame[Cars.Count];
        var stats = new PlayerStatsData[Cars.Count];
        for (var slot = 0; slot < Cars.Count; slot++)
        {
            var car = Cars[slot];
            cars[slot] = new CarFrame(BodyOf(car.GameObject, car.Velocity), car.CaptureStatus());
            stats[slot] = PlayerStatsData.From(match.Stats(car));
        }
        var padsReady = 0UL;
        for (var pad = 0; pad < Pads.Count; pad++)
            if (Pads[pad].IsReady) padsReady |= 1UL << pad;
        return new WorldSnapshot
        {
            Tick = tick,
            Time = time,
            Match = match.Snapshot,
            Stats = stats,
            Cars = cars,
            Ball = Ball is null
                ? new BodyFrame(Vector3.Zero, Quaternion.Identity, Vector3.Zero, Vector3.Zero)
                : BodyOf(Ball.GameObject, Ball.Velocity),
            BallFrozen = Ball?.IsFrozen ?? true,
            PadCount = Pads.Count,
            PadsReady = padsReady,
        };
    }

    /// <summary>
    /// Poses the replicas between two snapshots (<paramref name="amount"/> 0..1 from <paramref name="from"/> to
    /// <paramref name="to"/>) and shows the discrete state of the nearer one.
    /// </summary>
    public void ApplyInterpolated(WorldSnapshot from, WorldSnapshot to, float amount)
    {
        var discrete = amount < 0.5f ? from : to;
        var carCount = Math.Min(Cars.Count, Math.Min(from.Cars.Length, to.Cars.Length));
        for (var slot = 0; slot < carCount; slot++)
        {
            var car = Cars[slot];
            SetPose(car.GameObject, BodyFrame.Interpolate(from.Cars[slot].Body, to.Cars[slot].Body, amount));
            car.ApplyStatus(discrete.Cars[slot].Status);
        }
        if (Ball is not null)
        {
            var ball = BodyFrame.Interpolate(from.Ball, to.Ball, amount);
            SetPose(Ball.GameObject, ball);
            Ball.ApplyReplicatedVelocity(ball.Velocity);
        }
        ApplyPads(discrete);
    }

    /// <summary>Shows each boost pad's ready state from <paramref name="snapshot"/>.</summary>
    public void ApplyPads(WorldSnapshot snapshot)
    {
        for (var pad = 0; pad < Math.Min(Pads.Count, snapshot.PadCount); pad++)
            Pads[pad].ApplyReplicatedReady(snapshot.IsPadReady(pad));
    }

    /// <summary>The cars and ball as presentation shows them now, for a goal replay recorded at <paramref name="time"/>.</summary>
    public ReplayFrame CaptureReplayFrame(double time)
    {
        var cars = new ReplayCarFrame[Cars.Count];
        for (var slot = 0; slot < Cars.Count; slot++)
            cars[slot] = new ReplayCarFrame(BodyOf(Cars[slot].GameObject, Cars[slot].Velocity), Cars[slot].PresentedStatus);
        var ball = Ball is null ? default : BodyOf(Ball.GameObject, Ball.Velocity);
        return new ReplayFrame(time, cars, ball, Ball is { IsFrozen: false });
    }

    private static BodyFrame BodyOf(GameObject entity, Vector3 velocity) =>
        new(entity.WorldPosition, entity.WorldRotationQuaternion, velocity, AngularVelocityOf(entity));

    private static Vector3 AngularVelocityOf(GameObject entity) =>
        entity.GetComponent<RigidbodyComponent>() is { IsKinematic: false } body ? body.AngularVelocity : Vector3.Zero;

    /// <summary>Pose and motion of a replica or prediction target, snapped to <paramref name="body"/>.</summary>
    public static void Pose(GameObject entity, in BodyFrame body) => SetPose(entity, body);

    private static void SetPose(GameObject entity, in BodyFrame body)
    {
        entity.WorldPosition = body.Position;
        entity.WorldRotationQuaternion = body.Rotation;
    }
}
