using System;
using System.Numerics;

namespace RocketLeg.Scripts;

/// <summary>Aiming and smoothing shared by the arena's cameras (the chase camera and the goal replay's).</summary>
public static class CameraMath
{
    /// <summary>Euler angles in degrees (the engine's convention, looking down -Z) that aim from <paramref name="position"/> at <paramref name="focus"/>.</summary>
    public static Vector3 LookRotation(Vector3 position, Vector3 focus)
    {
        var direction = focus - position;
        if (direction.LengthSquared() <= 0.000001f) return Vector3.Zero;
        direction = Vector3.Normalize(direction);
        var yaw = MathF.Atan2(-direction.X, -direction.Z);
        var horizontal = MathF.Sqrt(direction.X * direction.X + direction.Z * direction.Z);
        var pitch = MathF.Atan2(direction.Y, horizontal);
        var sinYaw = MathF.Sin(yaw);
        var cosYaw = MathF.Cos(yaw);
        var sinPitch = MathF.Sin(pitch);
        var cosPitch = MathF.Cos(pitch);
        const float toDegrees = 180.0f / MathF.PI;
        return new Vector3(
            MathF.Atan2(sinPitch, cosYaw * cosPitch) * toDegrees,
            MathF.Asin(Math.Clamp(sinYaw * cosPitch, -1.0f, 1.0f)) * toDegrees,
            MathF.Atan2(-sinYaw * sinPitch, cosYaw) * toDegrees);
    }

    /// <summary>
    /// The rotation that looks along <paramref name="forward"/> (the engine's cameras look down -Z) with
    /// <paramref name="up"/> as near to the top of the view as it can be, so the view can roll (a car on a wall).
    /// </summary>
    public static Quaternion LookAlong(Vector3 forward, Vector3 up)
    {
        if (forward.LengthSquared() < 1e-8f) return Quaternion.Identity;
        forward = Vector3.Normalize(forward);
        var right = Vector3.Cross(forward, up);
        if (right.LengthSquared() < 1e-6f) right = Vector3.Cross(forward, MathF.Abs(forward.Y) < 0.9f ? Vector3.UnitY : Vector3.UnitX);
        right = Vector3.Normalize(right);
        var trueUp = Vector3.Cross(right, forward);
        // Rows are where the local axes go (System.Numerics row vectors): X -> right, Y -> up, Z -> back.
        var basis = new Matrix4x4(
            right.X, right.Y, right.Z, 0.0f,
            trueUp.X, trueUp.Y, trueUp.Z, 0.0f,
            -forward.X, -forward.Y, -forward.Z, 0.0f,
            0.0f, 0.0f, 0.0f, 1.0f);
        return Quaternion.Normalize(Quaternion.CreateFromRotationMatrix(basis));
    }

    /// <summary><paramref name="vector"/> turned by <paramref name="degrees"/> about <paramref name="axis"/> (right-handed).</summary>
    public static Vector3 Rotate(Vector3 vector, Vector3 axis, float degrees) =>
        axis.LengthSquared() < 1e-8f || degrees == 0.0f
            ? vector
            : Vector3.Transform(vector, Quaternion.CreateFromAxisAngle(Vector3.Normalize(axis), degrees * MathF.PI / 180.0f));

    /// <summary>The signed angle in degrees from <paramref name="from"/> to <paramref name="to"/> about <paramref name="axis"/>.</summary>
    public static float SignedAngle(Vector3 from, Vector3 to, Vector3 axis)
    {
        var angle = MathF.Atan2(Vector3.Dot(Vector3.Cross(from, to), axis), Vector3.Dot(from, to));
        return angle * 180.0f / MathF.PI;
    }

    /// <summary><paramref name="value"/> with its component along <paramref name="normal"/> removed, normalised; zero if nothing is left.</summary>
    public static Vector3 OnPlane(Vector3 value, Vector3 normal)
    {
        var flat = value - normal * Vector3.Dot(value, normal);
        return flat.LengthSquared() > 1e-6f ? Vector3.Normalize(flat) : Vector3.Zero;
    }

    /// <summary>Frame-rate independent blend factor for exponential smoothing.</summary>
    public static float Damp(float sharpness, float deltaTime) =>
        sharpness <= 0.0f ? 1.0f : 1.0f - MathF.Exp(-sharpness * deltaTime);

    /// <summary>Blends between angles in degrees the short way round.</summary>
    public static float LerpAngle(float from, float to, float amount)
    {
        var delta = (to - from) % 360.0f;
        if (delta > 180.0f) delta -= 360.0f;
        if (delta < -180.0f) delta += 360.0f;
        return from + delta * Math.Clamp(amount, 0.0f, 1.0f);
    }
}
