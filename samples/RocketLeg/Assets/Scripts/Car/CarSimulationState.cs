using System.Numerics;

namespace RocketLeg.Scripts;

/// <summary>
/// The input one fixed step of an <see cref="ArcadeCarController"/> used, recorded so the step can be replayed
/// (rollback prediction). <see cref="JumpPressed"/> marks a press read since the previous step, and
/// <see cref="DodgeStick"/> is the (yaw, pitch, roll) stick it was pressed with.
/// </summary>
public readonly record struct CarStepInput(
    float Throttle,
    float Steering,
    float Pitch,
    float Roll,
    bool FreeAirRoll,
    bool Powerslide,
    bool Boosting,
    bool JumpHeld,
    bool JumpPressed,
    Vector3 DodgeStick);

/// <summary>
/// Everything an <see cref="ArcadeCarController"/> carries from one fixed step to the next besides its rigid body
/// (jump, flip and righting timers, steering slew, surface memory, boost). Capture it before a step and restore it,
/// with a body state, to rewind the car. Opaque outside the controller.
/// </summary>
public readonly struct CarSimulationState
{
    internal float Boost { get; init; }
    internal bool Supersonic { get; init; }
    internal float SteerAngle { get; init; }
    internal float GroundSteer { get; init; }
    internal float Handbrake { get; init; }
    internal Vector3 QueuedDodgeStick { get; init; }
    internal bool HasJumped { get; init; }
    internal bool AirJumpAvailable { get; init; }
    internal float FlipTimeRemaining { get; init; }
    internal float FlipElapsed { get; init; }
    internal Vector2 FlipSpin { get; init; }
    internal float RightingTimer { get; init; }
    internal float RestingTimer { get; init; }
    internal bool JumpQueued { get; init; }
    internal bool JumpAvailable { get; init; }
    internal float JumpBufferTimer { get; init; }
    internal float GroundedGraceTimer { get; init; }
    internal float JumpDetachTimer { get; init; }
    internal float JumpHoldTimer { get; init; }
    internal Vector3 JumpHoldNormal { get; init; }
    internal Vector3 LastVelocity { get; init; }
    internal Vector3 PreviousSurfaceNormal { get; init; }
    internal bool HadSurface { get; init; }
    internal Vector3 SurfaceAngularVelocity { get; init; }
    internal bool Grounded { get; init; }
    internal Vector3 SurfaceNormal { get; init; }

    /// <summary>The tank at this moment; prediction corrects it from the server (pickups happen there).</summary>
    public float BoostAmount => Boost;
}
