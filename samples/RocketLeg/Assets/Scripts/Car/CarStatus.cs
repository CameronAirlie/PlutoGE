using System;
using System.Numerics;

namespace RocketLeg.Scripts;

[Flags]
public enum CarStatusFlags : ushort
{
    None = 0,
    Boosting = 1 << 0,
    Supersonic = 1 << 1,
    Demolished = 1 << 2,
    Grounded = 1 << 3,
    Powersliding = 1 << 4,
    Flipping = 1 << 5,
    FlipAvailable = 1 << 6,
    Frozen = 1 << 7,
    /// <summary>Wheel n touching is bit <c>WheelTouching0 &lt;&lt; n</c>.</summary>
    WheelTouching0 = 1 << 8,
}

/// <summary>
/// Everything about a car that presentation reads (HUD, camera, <see cref="CarVisuals"/>) apart from its transform.
/// The simulating car captures it; a replica car (a network client's copy) applies it, so presentation code works
/// the same on both without knowing which it is looking at.
/// </summary>
/// <param name="WheelExtension">Suspension extension of wheels FL, FR, RL, RR (X, Y, Z, W) in chassis-height units.</param>
public readonly record struct CarStatus(
    float Boost,
    CarStatusFlags Flags,
    float SteerAngle,
    float FlipTimeRemaining,
    float RespawnTimeRemaining,
    Vector3 Velocity,
    Vector4 WheelExtension)
{
    public bool Has(CarStatusFlags flag) => (Flags & flag) == flag;

    public bool IsWheelTouching(int wheel) =>
        wheel is >= 0 and < ArcadeCarController.WheelCount && Has((CarStatusFlags)((int)CarStatusFlags.WheelTouching0 << wheel));

    public static CarStatusFlags WheelFlag(int wheel) => (CarStatusFlags)((int)CarStatusFlags.WheelTouching0 << wheel);

    public float GetWheelExtension(int wheel) => wheel switch
    {
        0 => WheelExtension.X,
        1 => WheelExtension.Y,
        2 => WheelExtension.Z,
        _ => WheelExtension.W,
    };
}
