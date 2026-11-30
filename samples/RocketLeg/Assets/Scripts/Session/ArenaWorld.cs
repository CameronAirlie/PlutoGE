using System;
using System.Collections.Generic;
using System.Linq;
using System.Numerics;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Net;

namespace RocketLeg.Scripts.Session;

/// <summary>
/// The replicated objects of the arena scene in a stable order that every machine agrees on: cars by team then
/// player number (a car's index is its roster slot), the ball, and boost pads by position. It captures the
/// simulated state into a <see cref="WorldSnapshot"/> and applies one to replicas.
/// </summary>
public sealed class ArenaWorld
{
    // A body that moves further than this between two snapshots was teleported (kickoff, demolition, respawn):
    // it snaps instead of sweeping across the arena.
    private const float TeleportDistance = 8.0f;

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

    /// <summary>
    /// Takes the replicas out of this machine's physics, except the car in <paramref name="predictedSlot"/>. A
    /// locally simulated car would otherwise hit them as immovable kinematic bodies, shown a little in the past;
    /// instead it passes through and the server's outcome of the contact arrives as a correction.
    /// </summary>
    public void DisableReplicaCollisions(int predictedSlot)
    {
        for (var slot = 0; slot < Cars.Count; slot++)
            if (slot != predictedSlot && Cars[slot].GameObject.GetComponent<ColliderComponent>() is { } collider)
                collider.Enabled = false;
        if (Ball?.GameObject.GetComponent<ColliderComponent>() is { } ballCollider) ballCollider.Enabled = false;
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
            PadCount = Pads.Count,
            PadsReady = padsReady,
        };
    }

    /// <summary>
    /// Poses the replicas between two snapshots (<paramref name="amount"/> 0..1 from <paramref name="from"/> to
    /// <paramref name="to"/>) and shows the discrete state of the nearer one. The car in
    /// <paramref name="skipSlot"/> (this machine's predicted car) is left alone.
    /// </summary>
    public void ApplyInterpolated(WorldSnapshot from, WorldSnapshot to, float amount, int skipSlot = -1)
    {
        var discrete = amount < 0.5f ? from : to;
        var carCount = Math.Min(Cars.Count, Math.Min(from.Cars.Length, to.Cars.Length));
        for (var slot = 0; slot < carCount; slot++)
        {
            if (slot == skipSlot) continue;
            var car = Cars[slot];
            SetPose(car.GameObject, Blend(from.Cars[slot].Body, to.Cars[slot].Body, amount));
            car.ApplyStatus(discrete.Cars[slot].Status);
        }
        if (Ball is not null)
        {
            var ball = Blend(from.Ball, to.Ball, amount);
            SetPose(Ball.GameObject, ball);
            Ball.ApplyReplicatedVelocity(ball.Velocity);
        }
        for (var pad = 0; pad < Math.Min(Pads.Count, discrete.PadCount); pad++)
            Pads[pad].ApplyReplicatedReady(discrete.IsPadReady(pad));
    }

    private static BodyFrame BodyOf(GameObject entity, Vector3 velocity) =>
        new(entity.WorldPosition, entity.WorldRotationQuaternion, velocity, AngularVelocityOf(entity));

    private static Vector3 AngularVelocityOf(GameObject entity) =>
        entity.GetComponent<RigidbodyComponent>() is { IsKinematic: false } body ? body.AngularVelocity : Vector3.Zero;

    /// <summary>Pose and motion of a replica or prediction target, snapped to <paramref name="body"/>.</summary>
    public static void Pose(GameObject entity, in BodyFrame body) => SetPose(entity, body);

    private static BodyFrame Blend(in BodyFrame from, in BodyFrame to, float amount)
    {
        if (Vector3.DistanceSquared(from.Position, to.Position) > TeleportDistance * TeleportDistance)
            return amount < 0.5f ? from : to;
        return new BodyFrame(Vector3.Lerp(from.Position, to.Position, amount),
                             Quaternion.Slerp(from.Rotation, to.Rotation, amount),
                             Vector3.Lerp(from.Velocity, to.Velocity, amount),
                             Vector3.Lerp(from.AngularVelocity, to.AngularVelocity, amount));
    }

    private static void SetPose(GameObject entity, in BodyFrame body)
    {
        entity.WorldPosition = body.Position;
        entity.WorldRotationQuaternion = body.Rotation;
    }
}
