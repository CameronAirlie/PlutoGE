using System;
using System.Numerics;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts.Replay;

/// <summary>
/// One camera angle of a goal replay: where the camera sits and what it looks at for a recorded moment. A shot
/// may decline a moment (its car is a wreck), and the director falls back to another.
/// </summary>
public interface IReplayShot
{
    bool TryFrame(ReplayFrame frame, out Vector3 eye, out Vector3 focus);
}

/// <summary>Behind a car, facing the ball, the way the player's ball cam shows it.</summary>
public sealed class ChaseShot : IReplayShot
{
    private const float Distance = 9.0f;
    private const float Height = 3.4f;

    private readonly int _slot;

    public ChaseShot(int slot) => _slot = slot;

    public bool TryFrame(ReplayFrame frame, out Vector3 eye, out Vector3 focus)
    {
        eye = focus = Vector3.Zero;
        if (_slot < 0 || _slot >= frame.Cars.Length || frame.Cars[_slot].Status.Has(CarStatusFlags.Demolished)) return false;
        var car = frame.Cars[_slot].Body.Position + Vector3.UnitY;
        var ball = frame.BallLive ? frame.Ball.Position : car + Vector3.Transform(-Vector3.UnitZ, frame.Cars[_slot].Body.Rotation) * 10.0f;
        var heading = ball - car;
        heading.Y = 0.0f;
        heading = heading.LengthSquared() > 0.01f ? Vector3.Normalize(heading) : -Vector3.UnitZ;
        eye = car - heading * Distance + Vector3.UnitY * Height;
        focus = Vector3.Lerp(car, ball, 0.6f);
        return true;
    }
}

/// <summary>Chasing the ball from behind its line of travel: for a goal nobody on the scoring team touched.</summary>
public sealed class BallShot : IReplayShot
{
    private const float Distance = 12.0f;
    private const float Height = 4.5f;

    private readonly Vector3 _attack;

    /// <param name="scoringTeam">Whose goal it is: a ball barely moving is filmed heading at their target goal.</param>
    public BallShot(Team scoringTeam) => _attack = scoringTeam == Team.Blue ? Vector3.UnitX : -Vector3.UnitX;

    public bool TryFrame(ReplayFrame frame, out Vector3 eye, out Vector3 focus)
    {
        eye = focus = Vector3.Zero;
        if (!frame.BallLive) return false;
        var travel = frame.Ball.Velocity;
        travel.Y = 0.0f;
        travel = travel.LengthSquared() > 4.0f ? Vector3.Normalize(travel) : _attack;
        focus = frame.Ball.Position;
        eye = focus - travel * Distance + Vector3.UnitY * Height;
        return true;
    }
}

/// <summary>
/// In front of and above the goal the ball went into, looking at the ball (or the goal mouth once it is gone): the moment the
/// goal goes in is seen whole.
/// </summary>
public sealed class GoalShot : IReplayShot
{
    private readonly Vector3 _eye;
    private readonly Vector3 _mouth;

    /// <param name="scoringTeam">The team that scored: it attacks the goal at +X for blue, -X for orange.</param>
    /// <param name="side">Which side of the goal (+1 or -1 along Z) the camera stands on.</param>
    public GoalShot(Team scoringTeam, float side)
    {
        var end = scoringTeam == Team.Blue ? 1.0f : -1.0f;
        _mouth = new Vector3(end * ArenaLayout.GoalLine, ArenaLayout.GoalHeight * 0.35f, 0.0f);
        // Well out in front of the goal, a little to one side and above the crossbar: the goal mouth and the ball's
        // run in are both in view.
        _eye = new Vector3(end * (ArenaLayout.GoalLine - 30.0f), 8.0f, MathF.Sign(side == 0 ? 1 : side) * ArenaLayout.GoalHalfWidth);
    }

    public bool TryFrame(ReplayFrame frame, out Vector3 eye, out Vector3 focus)
    {
        eye = _eye;
        // Lean towards the goal mouth so the goal stays in frame as the ball approaches.
        focus = frame.BallLive ? Vector3.Lerp(frame.Ball.Position, _mouth, 0.3f) : _mouth;
        return true;
    }
}

/// <summary>
/// Drives the arena camera while a replay shows: it takes the camera from the chase camera, frames each shot with a
/// little smoothing (cutting hard between shots) and hands the camera back afterwards.
/// </summary>
public sealed class ReplayCamera
{
    private const float FieldOfView = 72.0f;
    private const float EyeSharpness = 6.0f;
    private const float FocusSharpness = 9.0f;

    private readonly GameObject _camera;
    private readonly CameraComponent? _lens;
    private readonly RocketChaseCamera? _chase;
    private IReplayShot? _shot;
    private Vector3 _eye;
    private Vector3 _focus;
    private float _restoreFov;
    private bool _active;

    public ReplayCamera(GameObject camera, RocketChaseCamera? chase)
    {
        _camera = camera;
        _lens = camera.GetComponent<CameraComponent>();
        _chase = chase;
    }

    public void Begin()
    {
        if (_active) return;
        _active = true;
        _shot = null;
        if (_chase is not null) _chase.Enabled = false;
        _restoreFov = _lens?.Fov ?? FieldOfView;
        if (_lens is not null) _lens.Fov = FieldOfView;
    }

    /// <summary>Frames <paramref name="frame"/> with <paramref name="shot"/>, or <paramref name="fallback"/> if it declines.</summary>
    public void Show(ReplayFrame frame, IReplayShot shot, IReplayShot fallback, float deltaTime)
    {
        if (!_active) return;
        if (!shot.TryFrame(frame, out var eye, out var focus))
        {
            shot = fallback;
            if (!shot.TryFrame(frame, out eye, out focus)) return;
        }
        if (!ReferenceEquals(shot, _shot))
        {
            _shot = shot;
            _eye = eye;
            _focus = focus;
        }
        else
        {
            _eye = Vector3.Lerp(_eye, eye, CameraMath.Damp(EyeSharpness, deltaTime));
            _focus = Vector3.Lerp(_focus, focus, CameraMath.Damp(FocusSharpness, deltaTime));
        }
        _camera.WorldPosition = _eye;
        _camera.WorldRotation = CameraMath.LookRotation(_eye, _focus);
    }

    /// <summary>Hands the camera back to the chase camera, snapped behind the car it follows.</summary>
    public void End()
    {
        if (!_active) return;
        _active = false;
        if (_lens is not null) _lens.Fov = _restoreFov;
        if (_chase is null) return;
        _chase.Enabled = true;
        _chase.Follow(_chase.FollowedCar);
    }
}
