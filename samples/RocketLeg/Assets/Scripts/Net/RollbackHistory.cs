using System;
using System.Collections.Generic;
using System.Numerics;

namespace RocketLeg.Scripts.Net;

/// <summary>
/// One recorded fixed step: the state of the predicted car and ball just before the step, and the car's input for
/// it. <see cref="Time"/> is on this client's clock.
/// </summary>
public readonly record struct RollbackStep(
    double Time,
    CarStepInput CarInput,
    CarSimulationState Car,
    BodyFrame CarBody,
    BallSimulationState Ball,
    BodyFrame BallBody);

/// <summary>
/// The predicted steps of the last couple of seconds, oldest first. Rollback finds the step nearest the moment a
/// snapshot describes, rewinds to it with the server's state, and replays the later steps, rewriting them.
/// </summary>
public sealed class RollbackHistory
{
    public const float FixedStep = 1.0f / 60.0f;

    private readonly List<RollbackStep> _steps = new();
    private readonly double _keepSeconds;

    public RollbackHistory(double keepSeconds = 2.0) => _keepSeconds = keepSeconds;

    public int Count => _steps.Count;
    public RollbackStep this[int index] => _steps[index];

    public void Clear() => _steps.Clear();

    /// <summary>
    /// The time to stamp on a new step. Steps are 1/60 s apart even when several run in one frame (and so share a
    /// wall-clock reading); the sequence re-anchors to <paramref name="now"/> when it drifts more than two steps.
    /// </summary>
    public double NextStepTime(double now)
    {
        if (_steps.Count == 0) return now;
        var next = _steps[^1].Time + FixedStep;
        return Math.Abs(next - now) > 2.0 * FixedStep ? now : next;
    }

    public void Add(in RollbackStep step)
    {
        _steps.Add(step);
        var expired = 0;
        while (expired < _steps.Count && _steps[expired].Time < step.Time - _keepSeconds) expired++;
        if (expired > 0) _steps.RemoveRange(0, expired);
    }

    /// <summary>Rewrites a step after a rollback replayed it from corrected state.</summary>
    public void Replace(int index, in RollbackStep step) => _steps[index] = step;

    /// <summary>The step nearest <paramref name="time"/>, or -1 when none is within one step of it.</summary>
    public int IndexNearest(double time)
    {
        var best = -1;
        var bestDistance = double.MaxValue;
        for (var index = _steps.Count - 1; index >= 0; index--)
        {
            var distance = Math.Abs(_steps[index].Time - time);
            if (distance < bestDistance)
            {
                best = index;
                bestDistance = distance;
            }
            else if (_steps[index].Time < time) break;
        }
        return bestDistance <= FixedStep ? best : -1;
    }
}

/// <summary>
/// Maps server time onto this client's clock. Every snapshot that echoes this client's input gives a sample: the
/// input's send time plus how long the server had applied it is the client moment matching the snapshot's server
/// time. Samples are smoothed, rejecting the occasional delayed one, so the mapping is steady when no echo arrives
/// (the car frozen, say).
/// </summary>
public sealed class ServerClock
{
    private const double Smoothing = 0.1;
    private const double OutlierSeconds = 0.1;

    public bool HasEstimate { get; private set; }

    /// <summary>Client time minus server time.</summary>
    public double Offset { get; private set; }

    public void AddSample(double clientTime, double serverTime)
    {
        var sample = clientTime - serverTime;
        if (!HasEstimate)
        {
            Offset = sample;
            HasEstimate = true;
            return;
        }
        // A sample far from the estimate is usually one stalled packet; follow it only gently.
        var weight = Math.Abs(sample - Offset) > OutlierSeconds ? Smoothing * 0.1 : Smoothing;
        Offset += (sample - Offset) * weight;
    }

    public double ToClient(double serverTime) => serverTime + Offset;
}

/// <summary>Moves a body state forward (or back, for small negative times) at its velocities.</summary>
public static class BodyExtrapolation
{
    public static BodyFrame Advance(in BodyFrame body, float seconds)
    {
        var position = body.Position + body.Velocity * seconds;
        var spin = body.AngularVelocity * seconds;
        var angle = spin.Length();
        var rotation = angle > 1e-6f
            ? Quaternion.Normalize(Quaternion.CreateFromAxisAngle(spin / angle, angle) * body.Rotation)
            : body.Rotation;
        return body with { Position = position, Rotation = rotation };
    }

    /// <summary>Whether a predicted state is far enough from the server's to roll back (tolerances in metres, m/s, radians).</summary>
    public static bool Diverged(in BodyFrame server, in BodyFrame predicted, float position, float velocity, float angle)
    {
        if (Vector3.DistanceSquared(server.Position, predicted.Position) > position * position) return true;
        if (Vector3.DistanceSquared(server.Velocity, predicted.Velocity) > velocity * velocity) return true;
        var dot = MathF.Abs(Quaternion.Dot(Quaternion.Normalize(server.Rotation), Quaternion.Normalize(predicted.Rotation)));
        return 2.0f * MathF.Acos(Math.Clamp(dot, 0.0f, 1.0f)) > angle;
    }
}
