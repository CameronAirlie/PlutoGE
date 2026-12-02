using System;
using System.Numerics;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts;

/// <summary>
/// A faint ball-sized circle on the pitch directly under the ball (its x/z), so players can judge where the ball
/// is over the floor and where an airborne ball will come down. It stays on the floor plane; it hides while the
/// ball is out of play (parked between goals) or over the banks and walls, where the floor is out of sight.
/// </summary>
public sealed class BallMarker : ScriptBehaviour
{
    [SerializedField] private GameObject? ball;
    [SerializedField] private float surfaceOffset = 0.02f;

    private RocketBall? _ball;
    private float _thickness;

    public override void OnCreate()
    {
        ball ??= GameObject.Find("Ball");
        _thickness = GameObject.Scale.Y;
    }

    public override void OnLateUpdate(float deltaTime)
    {
        // The marker starts before the ball in scene order, so the ball's
        // script may not exist during OnCreate; look it up on first use.
        _ball ??= ball?.GetComponent<RocketBall>();
        if (ball is null || _ball is null) return;
        var centre = ball.WorldPosition;
        var visible = ball.Active && centre.Y < ArenaLayout.CeilingHeight + 2.0f && OverFloor(centre);
        if (GameObject.Active != visible) GameObject.Active = visible;
        if (!visible) return;

        GameObject.WorldPosition = new Vector3(centre.X, surfaceOffset, centre.Z);
        var diameter = 2.0f * _ball.Radius;
        GameObject.Scale = new Vector3(diameter, _thickness, diameter);
    }

    /// <summary>Whether (x, z) is over the flat pitch or a goal's floor.</summary>
    private static bool OverFloor(Vector3 position)
    {
        var x = MathF.Abs(position.X);
        var z = MathF.Abs(position.Z);
        if (z < ArenaLayout.GoalHalfWidth && x < ArenaLayout.GoalLine + ArenaLayout.GoalDepth) return true;
        var dx = MathF.Max(x - (ArenaLayout.FloorHalfLength - ArenaLayout.CornerRadius), 0.0f);
        var dz = MathF.Max(z - (ArenaLayout.FloorHalfWidth - ArenaLayout.CornerRadius), 0.0f);
        return dx * dx + dz * dz <= ArenaLayout.CornerRadius * ArenaLayout.CornerRadius;
    }
}
