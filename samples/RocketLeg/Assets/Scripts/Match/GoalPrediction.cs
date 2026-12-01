using System;
using System.Numerics;

namespace RocketLeg.Scripts;

/// <summary>
/// Whether a ball left alone would go into a goal: its flight under stadium gravity, bouncing off the floor, is
/// followed for a few seconds. Walls, the ceiling and spin are ignored, so a ball that would only score off a wall
/// does not count. Used to judge shots on goal and saves.
/// </summary>
public static class GoalPrediction
{
    private const float Step = 1.0f / 60.0f;
    private const float Horizon = 3.0f;
    private const float FloorRestitution = 0.6f;
    // The ball must be heading for the goal at least this fast.
    private const float MinimumApproachSpeed = 3.0f;

    /// <summary>
    /// True when the ball, from <paramref name="position"/> at <paramref name="velocity"/>, would wholly cross the
    /// goal line inside the mouth of the goal that <paramref name="defender"/> defends.
    /// </summary>
    public static bool IsOnTarget(Vector3 position, Vector3 velocity, float radius, Team defender)
    {
        var direction = defender.Opponent().AttackSign();
        if (velocity.X * direction < MinimumApproachSpeed) return false;
        var line = ArenaLayout.GoalLine + radius;
        for (var time = 0.0f; time < Horizon; time += Step)
        {
            velocity.Y -= Gravity.Stadium * Step;
            position += velocity * Step;
            if (position.Y < radius && velocity.Y < 0.0f)
            {
                position.Y = radius;
                velocity.Y = -velocity.Y * FloorRestitution;
            }
            if (position.Y > ArenaLayout.CeilingHeight || MathF.Abs(position.Z) > ArenaLayout.FloorHalfWidth) return false;
            if (position.X * direction >= line)
                return MathF.Abs(position.Z) <= ArenaLayout.GoalHalfWidth && position.Y <= ArenaLayout.GoalHeight;
        }
        return false;
    }
}
