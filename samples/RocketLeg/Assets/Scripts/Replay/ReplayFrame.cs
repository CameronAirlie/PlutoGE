using System;
using RocketLeg.Scripts.Net;

namespace RocketLeg.Scripts.Replay;

/// <summary>One car as a replay shows it: its body and everything presentation reads (boost flame, wheels, wreck).</summary>
public readonly record struct ReplayCarFrame(BodyFrame Body, CarStatus Status);

/// <summary>
/// The cars and ball at one recorded instant, on the clock of the <see cref="IReplayFeed"/> that captured it.
/// Cars are in roster-slot order (<see cref="Session.ArenaWorld"/>).
/// </summary>
/// <param name="BallLive">The ball was in play. It stops being live the moment a goal goes in (it is parked out of
/// the arena), which is how a replay finds the goal.</param>
public sealed record ReplayFrame(double Time, ReplayCarFrame[] Cars, BodyFrame Ball, bool BallLive)
{
    /// <summary>The state a server snapshot describes, stamped with the server's time.</summary>
    public static ReplayFrame From(WorldSnapshot snapshot)
    {
        var cars = new ReplayCarFrame[snapshot.Cars.Length];
        for (var slot = 0; slot < cars.Length; slot++)
            cars[slot] = new ReplayCarFrame(snapshot.Cars[slot].Body, snapshot.Cars[slot].Status);
        return new ReplayFrame(snapshot.Time, cars, snapshot.Ball, !snapshot.BallFrozen);
    }

    /// <summary>
    /// The moment <paramref name="amount"/> (0..1) of the way from <paramref name="from"/> to <paramref name="to"/>:
    /// bodies blend (snapping across teleports), discrete state comes from the nearer frame.
    /// </summary>
    public static ReplayFrame Interpolate(ReplayFrame from, ReplayFrame to, float amount)
    {
        if (amount <= 0.0f || ReferenceEquals(from, to)) return from;
        if (amount >= 1.0f) return to;
        var nearer = amount < 0.5f ? from : to;
        var cars = new ReplayCarFrame[Math.Min(from.Cars.Length, to.Cars.Length)];
        for (var slot = 0; slot < cars.Length; slot++)
            cars[slot] = new ReplayCarFrame(BodyFrame.Interpolate(from.Cars[slot].Body, to.Cars[slot].Body, amount),
                                            nearer.Cars[slot].Status);
        // A ball that left play (or came back) between the frames is shown where the nearer frame has it.
        var ball = from.BallLive == to.BallLive ? BodyFrame.Interpolate(from.Ball, to.Ball, amount) : nearer.Ball;
        return new ReplayFrame(from.Time + (to.Time - from.Time) * amount, cars, ball, nearer.BallLive);
    }
}
