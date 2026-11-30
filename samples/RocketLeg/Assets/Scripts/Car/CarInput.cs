using System;

namespace RocketLeg.Scripts;

/// <summary>Held buttons in one frame of <see cref="CarInput"/>.</summary>
[Flags]
public enum CarButtons : byte
{
    None = 0,
    Jump = 1,
    Boost = 2,
    Powerslide = 4,
    FreeAirRoll = 8,
}

/// <summary>
/// One frame of driving input for an <see cref="ArcadeCarController"/>, independent of where it came from
/// (keyboard, gamepad, a remote player or a bot). Axes are in -1..1.
/// </summary>
/// <param name="Throttle">Forwards minus backwards.</param>
/// <param name="Steer">Ground steering and air yaw (right is positive).</param>
/// <param name="Pitch">Air pitch (stick up is positive).</param>
/// <param name="Roll">Air roll buttons (right is positive).</param>
/// <param name="JumpPresses">
/// A wrapping count of jump presses. Consumers compare it with the last value they saw, so a tap shorter than a frame
/// (or one that crossed the network between two snapshots of the held state) is never lost.
/// </param>
public readonly record struct CarInput(float Throttle, float Steer, float Pitch, float Roll, CarButtons Buttons, byte JumpPresses)
{
    public bool Has(CarButtons button) => (Buttons & button) == button;

    /// <summary>No axes or buttons, keeping the press count so a source change never fakes a jump.</summary>
    public CarInput Released() => new(0.0f, 0.0f, 0.0f, 0.0f, CarButtons.None, JumpPresses);

    /// <summary>The same input with every axis clamped to -1..1 and non-finite values zeroed.</summary>
    public CarInput Sanitized() => this with
    {
        Throttle = Clamp(Throttle), Steer = Clamp(Steer), Pitch = Clamp(Pitch), Roll = Clamp(Roll),
        Buttons = Buttons & (CarButtons.Jump | CarButtons.Boost | CarButtons.Powerslide | CarButtons.FreeAirRoll),
    };

    private static float Clamp(float value) => float.IsFinite(value) ? Math.Clamp(value, -1.0f, 1.0f) : 0.0f;
}

/// <summary>
/// Supplies a car's input. The car reads it once per frame (in OnUpdate); sources may keep edge state between reads.
/// </summary>
public interface ICarInputSource
{
    CarInput Read();
}

/// <summary>An idle driver: an open slot, a frozen car, or a replica whose input lives elsewhere.</summary>
public sealed class NeutralCarInput : ICarInputSource
{
    public static readonly NeutralCarInput Instance = new();

    private NeutralCarInput()
    {
    }

    public CarInput Read() => default;
}
