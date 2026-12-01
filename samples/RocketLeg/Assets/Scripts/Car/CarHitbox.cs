using System;
using System.Numerics;

namespace RocketLeg.Scripts;

/// <summary>Rocket League's six hitbox types. Every car body in RL uses one of these boxes.</summary>
public enum CarHitbox
{
    Octane,
    Dominus,
    Plank,
    Breakout,
    Hybrid,
    Merc,
}

/// <summary>
/// The collision box for each <see cref="CarHitbox"/>, from Rocket League's measured hitboxes (length x width x
/// height in uu, and the box's offset from the car's origin), at the handling scale (1 uu = 36/2300 m).
/// <para>
/// Every type shares this game's wheels and suspension, so the box is placed against them rather than against RL's
/// per-body wheel positions: the Octane box sits where it did when it was the only box (bottom about 0.28 m above
/// the floor), the others are raised or lowered by how far RL places them above or below the Octane's, and each is
/// pushed forward by how far RL's box centre sits ahead of the middle of its wheelbase.
/// </para>
/// </summary>
public static class CarHitboxes
{
    public const float MetresPerUnit = 36.0f / 2300.0f;

    // Height of the Octane box centre above the chassis origin in metres, from before there were types.
    private const float OctaneCentreHeight = 0.22f;

    private readonly record struct Shape(float Length, float Width, float Height, float Forward, float Up);

    // Length, width and height; forward offset of the box centre from the middle of the wheelbase (RL's hitbox
    // offset minus the midpoint of its front and rear axles); and RL's vertical hitbox offset, all in uu.
    private static readonly Shape[] Shapes =
    {
        new(118.0074f, 84.1994f, 36.1591f, 13.8757f - 8.75f, 20.755f),    // Octane
        new(127.9268f, 83.2799f, 31.3000f, 9.0000f - 7.775f, 15.75f),     // Dominus
        new(128.8198f, 84.6704f, 29.3944f, 9.00857f - 7.27f, 12.0942f),   // Plank
        new(131.4924f, 80.5217f, 30.3000f, 12.5f - 7.875f, 11.75f),       // Breakout
        new(127.0192f, 82.1879f, 34.1591f, 13.8757f - 8.25f, 20.755f),    // Hybrid
        new(120.7207f, 76.7103f, 41.6591f, 11.3757f - 8.75f, 21.505f),    // Merc
    };

    /// <summary>The box size in metres (width, height, length).</summary>
    public static Vector3 SizeMetres(CarHitbox hitbox)
    {
        var shape = Get(hitbox);
        return new Vector3(shape.Width, shape.Height, shape.Length) * MetresPerUnit;
    }

    /// <summary>
    /// The collider's centre and size in the chassis's own (scaled) units, for a car of
    /// <paramref name="chassisScale"/>. The car's nose points along -Z.
    /// </summary>
    public static (Vector3 Center, Vector3 Size) Collider(CarHitbox hitbox, Vector3 chassisScale)
    {
        var shape = Get(hitbox);
        var scale = Vector3.Max(Vector3.Abs(chassisScale), new Vector3(0.01f));
        var octaneUp = Shapes[(int)CarHitbox.Octane].Up;
        var center = new Vector3(0.0f,
                                 OctaneCentreHeight + (shape.Up - octaneUp) * MetresPerUnit,
                                 -shape.Forward * MetresPerUnit) / scale;
        return (center, SizeMetres(hitbox) / scale);
    }

    private static Shape Get(CarHitbox hitbox) => Shapes[Math.Clamp((int)hitbox, 0, Shapes.Length - 1)];
}
