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
