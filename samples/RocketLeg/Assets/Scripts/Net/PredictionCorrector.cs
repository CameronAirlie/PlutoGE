using System;
using System.Collections.Generic;
using System.Numerics;

namespace RocketLeg.Scripts.Net;

/// <summary>A predicted body's state at one moment, as prediction records and compares it.</summary>
public readonly record struct PredictedState(Vector3 Position, Quaternion Rotation, Vector3 Velocity, Vector3 AngularVelocity, float Boost);

/// <summary>A difference between two <see cref="PredictedState"/>s; rotation is a world-space delta (left-multiplied).</summary>
public readonly record struct StateCorrection(Vector3 Position, Quaternion Rotation, Vector3 Velocity, Vector3 AngularVelocity, float Boost)
{
    public static StateCorrection None => new(Vector3.Zero, Quaternion.Identity, Vector3.Zero, Vector3.Zero, 0.0f);

    /// <summary>Rotation angle in radians.</summary>
    public float Angle => 2.0f * MathF.Acos(Math.Clamp(MathF.Abs(Rotation.W), 0.0f, 1.0f));

    public bool IsNegligible => Position.LengthSquared() < 1e-6f && Velocity.LengthSquared() < 1e-6f &&
                                AngularVelocity.LengthSquared() < 1e-6f && Angle < 1e-4f && MathF.Abs(Boost) < 1e-3f;

    public StateCorrection Scaled(float amount) =>
        new(Position * amount, Quaternion.Slerp(Quaternion.Identity, Rotation, amount), Velocity * amount,
            AngularVelocity * amount, Boost * amount);

    public StateCorrection Minus(in StateCorrection part) =>
        new(Position - part.Position, Quaternion.Normalize(Rotation * Quaternion.Inverse(part.Rotation)),
            Velocity - part.Velocity, AngularVelocity - part.AngularVelocity, Boost - part.Boost);
}

/// <summary>
/// The engine-free core of client-side prediction: a history of predicted states, the error between the server's
/// state and the history at the moment it describes, and a pending correction blended out over time.
/// <para>
/// Every correction that is applied to the live body must also go through <see cref="Shift"/>, so the history
/// describes where the body would have been with it. A later measurement then sees only the error that remains,
/// and replaces (never adds to) the pending correction, which is what keeps corrections from being counted twice.
/// </para>
/// </summary>
public sealed class PredictionCorrector
{
    private readonly List<(double Time, PredictedState State)> _history = new();
    private readonly double _historySeconds;

    /// <param name="snapDistance">Errors beyond this (metres) are applied at once rather than blended.</param>
    /// <param name="snapAngle">Rotation errors beyond this (radians) are applied at once.</param>
    /// <param name="correctionRate">How quickly blended errors fade, per second.</param>
    public PredictionCorrector(float snapDistance = 4.0f, float snapAngle = 0.9f, float correctionRate = 12.0f,
                               double historySeconds = 3.0)
    {
        SnapDistance = snapDistance;
        SnapAngle = snapAngle;
        CorrectionRate = correctionRate;
        _historySeconds = historySeconds;
    }

    public float SnapDistance { get; }
    public float SnapAngle { get; }
    public float CorrectionRate { get; }
    public StateCorrection Pending { get; private set; } = StateCorrection.None;
    public int HistoryCount => _history.Count;

    public void Clear()
    {
        _history.Clear();
        Pending = StateCorrection.None;
    }

    /// <summary>Records the live state; times must not go backwards.</summary>
    public void Record(double time, in PredictedState state)
    {
        if (_history.Count > 0 && time < _history[^1].Time) return;
        _history.Add((time, state));
        var expired = 0;
        while (expired < _history.Count && _history[expired].Time < time - _historySeconds) expired++;
        if (expired > 0) _history.RemoveRange(0, expired);
    }

    /// <summary>
    /// Compares the server's <paramref name="server"/> state at <paramref name="time"/> (this client's clock) with
    /// the history. Returns the correction to apply now: all of the error when it is past the snap limits, otherwise
    /// none (the error becomes <see cref="Pending"/> and <see cref="Step"/> blends it out). False when the history
    /// does not reach back to <paramref name="time"/>.
    /// </summary>
    public bool Reconcile(double time, in PredictedState server, out StateCorrection immediate, out float positionError)
    {
        immediate = StateCorrection.None;
        positionError = 0.0f;
        if (!TrySample(time, out var past)) return false;
        var rotation = server.Rotation;
        if (Quaternion.Dot(rotation, past.Rotation) < 0.0f) rotation = -rotation;
        var error = new StateCorrection(server.Position - past.Position,
                                        Quaternion.Normalize(rotation * Quaternion.Inverse(past.Rotation)),
                                        server.Velocity - past.Velocity, server.AngularVelocity - past.AngularVelocity,
                                        server.Boost - past.Boost);
        positionError = error.Position.Length();
        if (positionError > SnapDistance || error.Angle > SnapAngle)
        {
            immediate = error;
            Pending = StateCorrection.None;
        }
        else
        {
            // Boost is a count, not motion: it is corrected at once rather than blended.
            immediate = StateCorrection.None with { Boost = error.Boost };
            Pending = error with { Boost = 0.0f };
        }
        return true;
    }

    /// <summary>The share of <see cref="Pending"/> to apply this frame; it is removed from what remains pending.</summary>
    public StateCorrection Step(float deltaTime)
    {
        if (Pending.IsNegligible || deltaTime <= 0.0f) return StateCorrection.None;
        var step = Pending.Scaled(1.0f - MathF.Exp(-CorrectionRate * deltaTime));
        Pending = Pending.Minus(step);
        return step;
    }

    /// <summary>Moves the whole history by a correction that was applied to the live body.</summary>
    public void Shift(in StateCorrection correction)
    {
        for (var index = 0; index < _history.Count; index++)
        {
            var (time, state) = _history[index];
            _history[index] = (time, new PredictedState(state.Position + correction.Position,
                                                        Quaternion.Normalize(correction.Rotation * state.Rotation),
                                                        state.Velocity + correction.Velocity,
                                                        state.AngularVelocity + correction.AngularVelocity,
                                                        state.Boost + correction.Boost));
        }
    }

    /// <summary>The recorded state at <paramref name="time"/>, interpolated; the newest entry when slightly past it.</summary>
    public bool TrySample(double time, out PredictedState state)
    {
        state = default;
        if (_history.Count == 0 || time < _history[0].Time) return false;
        if (time >= _history[^1].Time)
        {
            state = _history[^1].State;
            return true;
        }
        var upper = _history.Count - 1;
        while (upper > 0 && _history[upper - 1].Time > time) upper--;
        var (aTime, a) = _history[upper - 1];
        var (bTime, b) = _history[upper];
        var t = (float)((time - aTime) / Math.Max(bTime - aTime, 1e-6));
        state = new PredictedState(Vector3.Lerp(a.Position, b.Position, t), Quaternion.Slerp(a.Rotation, b.Rotation, t),
                                   Vector3.Lerp(a.Velocity, b.Velocity, t), Vector3.Lerp(a.AngularVelocity, b.AngularVelocity, t),
                                   a.Boost + (b.Boost - a.Boost) * t);
        return true;
    }
}
