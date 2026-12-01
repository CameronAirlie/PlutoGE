namespace RocketLeg.Scripts;

/// <summary>
/// Gravity in the stadium: Rocket League's 650 uu/s² at this game's scale (2300 uu/s top speed -> 36 m/s), which
/// gives jumps, aerials and ball flight RL's hang time. The engine's physics world pulls at <see cref="Engine"/>;
/// cars and the ball add the rest themselves.
/// </summary>
public static class Gravity
{
    public const float Engine = 9.81f;
    public const float Stadium = 10.17f;

    /// <summary>Extra downward acceleration a body applies on top of the engine's.</summary>
    public const float Extra = Stadium - Engine;
}
