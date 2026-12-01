using System;
using System.Numerics;

namespace RocketLeg.Scripts;

/// <summary>Per-axis air control: angular acceleration from input and damping, in local axes (x pitch, y yaw, z roll).</summary>
public readonly record struct AirControlTuning(Vector3 Acceleration, Vector3 Damping);

/// <summary>Dodge strength: speed in m/s, how it grows with forward speed, and the backward-dodge rules.</summary>
public readonly record struct DodgeTuning(float Impulse, float SideMaxSpeedScale, float BackwardMaxSpeedScale,
                                          float BackwardScale, float BackwardSpeedThreshold);

/// <summary>
/// The arcade handling model, as pure functions of input and car state so it
/// can be reasoned about (and tested) without physics. The controller applies
/// the results to the rigidbody.
/// <list type="bullet">
/// <item>Ground turning follows a curvature that tightens at low speed and
/// widens at top speed. Yaw is driven to the rate that curvature implies, so
/// the car carves instead of spinning out.</item>
/// <item>Air control accelerates each axis directly. Roll is always damped;
/// pitch and yaw are damped only when their input is released, so a held input
/// keeps rotating and letting go stops the car where it points.</item>
/// <item>Dodges follow Rocket League: they push along the car's heading flattened to the ground plane.
/// Side dodges gain strength with forward speed.</item>
/// </list>
/// </summary>
public static class CarHandling
{
    /// <summary>
    /// Turning curvature in 1/m for a speed fraction (0 = stopped, 1 = top boost
    /// speed). It eases from the low-speed value with the square of the remaining
    /// speed, so it stays tight through mid speeds and widens near the top.
    /// </summary>
    public static float Curvature(float speedFraction, float lowSpeedCurvature, float highSpeedCurvature)
    {
        var remaining = 1.0f - Math.Clamp(speedFraction, 0.0f, 1.0f);
        return highSpeedCurvature + (lowSpeedCurvature - highSpeedCurvature) * remaining * remaining;
    }

    /// <summary>
    /// Stick response curve: blends a linear and a cubic response so small
    /// deflections give finer control while full deflection is unchanged.
    /// <paramref name="expo"/> 0 is linear; 1 is fully cubic.
    /// </summary>
    public static float ShapeInput(float value, float expo)
    {
        value = Math.Clamp(value, -1.0f, 1.0f);
        expo = Math.Clamp(expo, 0.0f, 1.0f);
        return value * (1.0f - expo + expo * value * value);
    }

    /// <summary>
    /// Moves the applied steering towards the requested value at a limited
    /// rate, like a steering rack: <paramref name="riseRate"/> (per second)
    /// while turning further in, <paramref name="returnRate"/> while easing
    /// back towards or through centre. Digital inputs then build into a turn
    /// instead of snapping to full lock. A rate of zero or less is instant.
    /// </summary>
    public static float SlewSteering(float current, float target, float riseRate, float returnRate, float deltaTime)
    {
        var turningIn = MathF.Abs(target) > MathF.Abs(current) && target * current >= 0.0f;
        var rate = turningIn ? riseRate : returnRate;
        if (rate <= 0.0f) return target;
        var step = rate * deltaTime;
        return current + Math.Clamp(target - current, -step, step);
    }

    /// <summary>
    /// Yaw rate about the surface normal in rad/s. Steering right (positive)
    /// turns clockwise seen from above the surface, a negative rotation; in
    /// reverse the turn flips, as with real steered wheels.
    /// </summary>
    public static float TargetYawRate(float steer, float forwardSpeed, float curvature) => -steer * curvature * forwardSpeed;

    /// <summary>
    /// Acceleration along the car's heading from throttle. Full power fades to
    /// nothing over the last <paramref name="taper"/> fraction of top speed.
    /// Throttle against the motion brakes; no throttle coasts down.
    /// </summary>
    public static float DriveAcceleration(float throttle, float forwardSpeed, float maximumSpeed, float acceleration,
                                          float brakeAcceleration, float coastDeceleration, float taper = 0.12f)
    {
        if (MathF.Abs(throttle) < 0.01f) return -forwardSpeed * coastDeceleration;
        if (throttle * forwardSpeed < 0.0f && MathF.Abs(forwardSpeed) > 0.25f) return throttle * brakeAcceleration;
        var headroom = (maximumSpeed - MathF.Abs(forwardSpeed)) / MathF.Max(maximumSpeed * taper, 0.01f);
        return throttle * acceleration * Math.Clamp(headroom, 0.0f, 1.0f);
    }

    /// <summary>One air-control step: returns the new local angular velocity.</summary>
    public static Vector3 AirControl(Vector3 localAngular, Vector3 input, in AirControlTuning tuning, float deltaTime)
    {
        input = Vector3.Clamp(input, -Vector3.One, Vector3.One);
        var held = new Vector3(MathF.Abs(input.X), MathF.Abs(input.Y), 0.0f);
        var damping = tuning.Damping * (Vector3.One - held);
        var next = localAngular + input * tuning.Acceleration * deltaTime;
        // Implicit damping is stable for any time step.
        return next / (Vector3.One + damping * deltaTime);
    }

    /// <summary>
    /// A dodge's direction as (right, forward), from the stick when jump was pressed, as in Rocket League: stick
    /// forward (negative pitch) dodges forward, and yaw and roll both dodge sideways and add up, so yaw against air
    /// roll cancels out. Zero (a stall) when both parts are under 0.1, else unit length.
    /// </summary>
    public static Vector2 DodgeDirection(float yaw, float pitch, float roll)
    {
        var direction = new Vector2(yaw + roll, -pitch);
        if (MathF.Abs(direction.X) < 0.1f && MathF.Abs(direction.Y) < 0.1f) return Vector2.Zero;
        return Vector2.Normalize(direction);
    }

    /// <summary>
    /// Rocket League's dodge velocity change, in flat car axes (X along the car's right, Y along its heading).
    /// Near-zero parts of the direction are dropped. Side dodges grow with forward speed, up to
    /// <see cref="DodgeTuning.SideMaxSpeedScale"/> at <paramref name="maximumSpeed"/>; a dodge against the car's
    /// motion (or, nearly stopped, a backward stick) is "backward" and grows up to
    /// <see cref="DodgeTuning.BackwardMaxSpeedScale"/>, times <see cref="DodgeTuning.BackwardScale"/> always.
    /// </summary>
    /// <param name="forwardSpeed">Velocity along the car's nose (negative reversing).</param>
    public static Vector2 DodgeImpulse(Vector2 direction, float forwardSpeed, float maximumSpeed, in DodgeTuning tuning)
    {
        if (MathF.Abs(direction.X) < 0.1f) direction.X = 0.0f;
        if (MathF.Abs(direction.Y) < 0.1f) direction.Y = 0.0f;
        if (direction == Vector2.Zero) return Vector2.Zero;
        var speedRatio = Math.Clamp(MathF.Abs(forwardSpeed) / MathF.Max(maximumSpeed, 0.01f), 0.0f, 1.0f);
        var backward = MathF.Abs(forwardSpeed) < tuning.BackwardSpeedThreshold
            ? direction.Y < 0.0f
            : (direction.Y >= 0.0f) != (forwardSpeed >= 0.0f);
        var along = direction.Y * tuning.Impulse *
                    (((backward ? tuning.BackwardMaxSpeedScale : 1.0f) - 1.0f) * speedRatio + 1.0f);
        if (backward) along *= tuning.BackwardScale;
        var side = direction.X * tuning.Impulse * ((tuning.SideMaxSpeedScale - 1.0f) * speedRatio + 1.0f);
        return new Vector2(side, along);
    }

    /// <summary>
    /// Local spin axis for a dodge, as (right, forward) weights: forward dodges
    /// pitch nose-down, side dodges roll towards their side.
    /// </summary>
    public static Vector2 DodgeSpin(Vector2 direction) => new(-direction.Y, direction.X);
}
