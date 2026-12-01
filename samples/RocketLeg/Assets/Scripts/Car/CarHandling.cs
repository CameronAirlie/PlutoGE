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
/// <item>Ground turning follows Rocket League's curvature against speed: tight at
/// low speed and wide at top speed. Yaw is driven to the rate that curvature
/// implies, so the car carves instead of spinning out. Throttle, braking,
/// coasting, tyre slip and the powerslide follow Rocket League's curves.</item>
/// <item>Air control accelerates each axis directly. Roll is always damped;
/// pitch and yaw are damped only when their input is released, so a held input
/// keeps rotating and letting go stops the car where it points.</item>
/// <item>Dodges follow Rocket League: they push along the car's heading flattened to the ground plane.
/// Side dodges gain strength with forward speed.</item>
/// </list>
/// </summary>
public static class CarHandling
{
    // Rocket League's turning curvature against speed (RLBot's measurements, 1/uu at 0, 500, 1000, 1500, 1750 and
    // 2300 uu/s), as fractions of top boost speed and normalised to 1 at rest and 0 at top speed.
    private static readonly float[] CurvatureSpeeds = { 0.0f, 500.0f / 2300.0f, 1000.0f / 2300.0f, 1500.0f / 2300.0f, 1750.0f / 2300.0f, 1.0f };
    private static readonly float[] CurvatureShape = Normalise(new[] { 0.0069f, 0.00398f, 0.00235f, 0.001375f, 0.0011f, 0.00088f });

    // Rocket League's front-wheel steer angle (radians) against speed (uu/s), normally and while powersliding.
    private static readonly float[] SteerAngleSpeeds = { 0.0f, 500.0f, 1000.0f, 1500.0f, 1750.0f, 3000.0f };
    private static readonly float[] SteerAngles = { 0.53356f, 0.31930f, 0.18203f, 0.10570f, 0.08507f, 0.03454f };
    private static readonly float[] PowerslideSteerSpeeds = { 0.0f, 2500.0f };
    private static readonly float[] PowerslideSteerAngles = { 0.39235f, 0.12610f };

    // Rocket League's throttle torque against speed, as a fraction of the drive speed limit (1400 of 1410 uu/s).
    private const float ThrottleTaperStart = 1400.0f / 1410.0f;
    private const float ThrottleTaperLevel = 0.1f;

    /// <summary>
    /// Turning curvature in 1/m for a speed fraction (0 = stopped, 1 = top boost speed). It follows Rocket League's
    /// measured curve, scaled so it is <paramref name="lowSpeedCurvature"/> at rest and
    /// <paramref name="highSpeedCurvature"/> at top speed: tight at low speed, falling off quickly to a wide line.
    /// </summary>
    public static float Curvature(float speedFraction, float lowSpeedCurvature, float highSpeedCurvature) =>
        highSpeedCurvature + (lowSpeedCurvature - highSpeedCurvature) *
        Interpolate(CurvatureSpeeds, CurvatureShape, Math.Clamp(speedFraction, 0.0f, 1.0f));

    /// <summary>
    /// How much a full powerslide changes the turning curvature at a speed fraction of top boost speed: the ratio of
    /// Rocket League's powerslide and normal steering. Slightly wider than normal when nearly stopped, about 1.6x at
    /// 1000 uu/s and about 2.4x near top speed, so a powerslide swings the car round at speed.
    /// </summary>
    public static float PowerslideTurnScale(float speedFraction)
    {
        var speed = Math.Clamp(speedFraction, 0.0f, 1.0f) * 2300.0f;
        return MathF.Tan(Interpolate(PowerslideSteerSpeeds, PowerslideSteerAngles, speed)) /
               MathF.Tan(Interpolate(SteerAngleSpeeds, SteerAngles, speed));
    }

    /// <summary>
    /// Rocket League's lateral tyre friction curve: full grip while the tyre rolls along its heading, falling to a
    /// fifth when it moves fully sideways. The slip ratio is side speed over side plus forward speed, so a car that
    /// lands or slides sideways keeps sliding instead of snapping straight.
    /// </summary>
    public static float LateralFriction(float sideSpeed, float forwardSpeed)
    {
        var side = MathF.Abs(sideSpeed);
        if (side < 0.08f) return 1.0f;
        var slip = side / (side + MathF.Abs(forwardSpeed));
        return 1.0f - 0.8f * slip;
    }

    /// <summary>
    /// Moves the powerslide amount towards held (1) or released (0) at Rocket League's rates: it builds in a fifth of
    /// a second and lets go over half a second, so grip returns gradually after a slide.
    /// </summary>
    public static float Handbrake(float current, bool held, float riseRate, float fallRate, float deltaTime) =>
        held ? MathF.Min(1.0f, current + riseRate * deltaTime) : MathF.Max(0.0f, current - fallRate * deltaTime);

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
    /// Acceleration along the car's heading from throttle, following Rocket League: full
    /// <paramref name="acceleration"/> at rest falling linearly to a tenth just short of
    /// <paramref name="maximumSpeed"/>, then nothing. Throttle against the motion brakes at full
    /// <paramref name="brakeAcceleration"/> whatever the stick deflection. No throttle coasts down at a constant
    /// <paramref name="coastDeceleration"/> (m/s²), easing off as the car stops.
    /// </summary>
    public static float DriveAcceleration(float throttle, float forwardSpeed, float maximumSpeed, float acceleration,
                                          float brakeAcceleration, float coastDeceleration)
    {
        var speed = MathF.Abs(forwardSpeed);
        if (MathF.Abs(throttle) < 0.01f) return -MathF.Sign(forwardSpeed) * MathF.Min(coastDeceleration, speed * 10.0f);
        if (throttle * forwardSpeed < 0.0f && speed > 0.25f) return MathF.Sign(throttle) * brakeAcceleration;
        return throttle * acceleration * ThrottleCurve(speed / MathF.Max(maximumSpeed, 0.01f));
    }

    /// <summary>Rocket League's throttle torque for a speed fraction of the drive limit.</summary>
    public static float ThrottleCurve(float speedFraction)
    {
        if (speedFraction >= 1.0f) return 0.0f;
        if (speedFraction <= ThrottleTaperStart)
            return 1.0f + (ThrottleTaperLevel - 1.0f) * MathF.Max(speedFraction, 0.0f) / ThrottleTaperStart;
        return ThrottleTaperLevel * (1.0f - speedFraction) / (1.0f - ThrottleTaperStart);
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

    private static float Interpolate(float[] keys, float[] values, float x)
    {
        if (x <= keys[0]) return values[0];
        for (var i = 1; i < keys.Length; i++)
        {
            if (x > keys[i]) continue;
            var t = (x - keys[i - 1]) / (keys[i] - keys[i - 1]);
            return values[i - 1] + (values[i] - values[i - 1]) * t;
        }
        return values[^1];
    }

    private static float[] Normalise(float[] values)
    {
        var first = values[0];
        var last = values[^1];
        var result = new float[values.Length];
        for (var i = 0; i < values.Length; i++) result[i] = (values[i] - last) / (first - last);
        return result;
    }
}
