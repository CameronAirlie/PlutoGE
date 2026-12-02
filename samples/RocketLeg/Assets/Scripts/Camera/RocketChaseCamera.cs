using System;
using System.Numerics;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Settings;

namespace RocketLeg.Scripts;

/// <summary>What the arena camera shows.</summary>
public enum CameraView
{
    /// <summary>Behind the followed car: car cam or ball cam, rear view, swivel.</summary>
    Player,
    /// <summary>A broadcast camera on the sideline tracking the ball, for players sharing one screen.</summary>
    Overview,
}

/// <summary>
/// The arena camera, in the style of car-football games.
/// <list type="bullet">
/// <item><b>Car cam</b> sits behind the followed car, along the surface it drives on (so behind it up the walls
/// too), and never rolls: the horizon stays level everywhere. On the ground it follows the car's nose; in the air
/// it faces the way the car is travelling, so spinning the car mid-air does not turn the view until it lands.</item>
/// <item><b>Ball cam</b> swings round the car so the car is between the camera and the ball. The ball cam button
/// toggles it, or holds the other mode (settings).</item>
/// <item><b>Rear view</b> looks behind the car while held. The right stick <b>swivels</b> the camera round the car
/// and lets go when released.</item>
/// <item>The <b>view</b> button cycles Player and <see cref="CameraView.Overview"/>; switch-car changes the followed
/// car.</item>
/// </list>
/// Distance, height, angle, stiffness, swivel and transition speed come from the player's camera settings. Goals,
/// demolitions and hard hits shake it (<see cref="CameraShake"/>). When the followed car jumps across the arena (a
/// kickoff, a respawn) the view cuts to it instead of sweeping after it; while the car is a wreck it watches the ball.
/// </summary>
public sealed class RocketChaseCamera : ScriptBehaviour
{
    [SerializedField] private GameObject? blueCar;
    [SerializedField] private GameObject? orangeCar;
    [SerializedField] private GameObject? ball;
    [SerializedField] private float lookHeight = 1.0f;
    [SerializedField] private float lookAhead = 4.0f;
    [SerializedField] private float rotationSharpness = 12.0f;
    [SerializedField] private bool startInBallCam = true;
    // Extra field of view while the followed car is boosting or supersonic.
    [SerializedField] private float boostFovKick = 4.0f;
    [SerializedField] private float supersonicFovKick = 8.0f;
    [SerializedField] private float fovSharpness = 4.0f;
    // The ball is ignored above this height (it is parked there between goals).
    [SerializedField] private float ballCamCeiling = 60.0f;
    // Overview: how far outside the sideline and how high the broadcast camera sits.
    [SerializedField] private float overviewSidelineOffset = 22.0f;
    [SerializedField] private float overviewHeight = 26.0f;
    [SerializedField, InputMappingAsset] private string inputMappingAsset = "project://Input/RocketLeg.plutoinput";

    // The camera is free to leave the arena (its walls and ceiling are one-sided, so they vanish from outside, and
    // pulling the camera in front of them gives cramped, steep angles on the walls); it only stays above the floor.
    private const float MinimumEyeHeight = 0.5f;
    // How far beyond the walls it may go: the stands start three metres behind them.
    private const float StandClearance = 2.3f;
    // A followed car that moves further than this in one frame was teleported: cut to it.
    private const float CutDistance = 8.0f;
    // Full right-stick deflection swivels this far round the car and this far up or down.
    private const float SwivelYawRange = 160.0f;
    private const float SwivelPitchRange = 35.0f;
    // Seconds the car may be off its surface before the camera's up returns to the sky.
    private const float SurfaceGrace = 0.3f;
    // Seconds off the ground before car cam stops following the nose and follows the direction of travel (wheels
    // skipping over bumps and seams must not switch it), and the slowest travel that gives a direction.
    private const float AirborneAfter = 0.08f;
    private const float AirHeadingMinimumSpeed = 2.0f;
    // A surface whose up is above LevelUp (within about 15 degrees of level) is treated as level; the frame follows
    // the car's surface fully from SlopedUp (about 30 degrees).
    private const float LevelUp = 0.966f;
    private const float SlopedUp = 0.866f;
    // The car's nose this close to the camera's up or down (|dot| above it) gives no usable heading.
    private const float NoseSteepLimit = 0.8f;
    // Fastest the camera's heading may turn, degrees per second: on the ground, in the air, and in ball cam.
    private const float GroundTurnLimit = 720.0f;
    private const float AirTurnLimit = 220.0f;
    private const float BallTurnLimit = 300.0f;
    // Shake: how fast it dies away (per second) and its largest angles in degrees.
    private const float ShakeDecay = 1.8f;
    private const float ShakeYaw = 2.4f;
    private const float ShakePitch = 2.0f;

    public GameObject? FollowedCar => _target;
    public ArcadeCarController? FollowedController => _targetCar;
    public CameraView View => _view;
    /// <summary>The ball cam is (or is becoming) the view behind the car.</summary>
    public bool BallCamEnabled => _view == CameraView.Player && BallCamWanted;
    public bool RearViewActive => _view == CameraView.Player && _rearView;

    /// <summary>A short name for what the camera shows, for the HUD.</summary>
    public string ModeLabel => _view == CameraView.Overview ? "OVERVIEW"
        : _rearView ? "REAR VIEW"
        : BallCamWanted ? "BALL CAM" : "CAR CAM";

    private GameObject? _target;
    private ArcadeCarController? _targetCar;
    private CameraComponent? _camera;
    private InputActionMap? _inputActions;
    private GameSettings _settings = new();
    private float _baseFov;

    private CameraView _view = CameraView.Player;
    private bool _ballCam;          // the toggled state (in Hold mode: the kickoff default)
    private bool _ballCamHeld;      // Hold mode: the button is down, showing the other mode
    private bool _rearView;
    private Vector2 _swivelInput;
    private float _ballWeight;      // 0 car cam .. 1 ball cam, eased in between
    private Vector2 _swivel;        // degrees: x round the car, y up/down

    // The surface the car drives on (its own up, smoothed; the sky's in the air): "behind the car" and the camera's
    // height are measured against it, so the camera stays behind the car on walls too. The view itself never rolls.
    private Vector3 _surfaceUp = Vector3.UnitY;
    private float _offSurfaceTime;
    private Vector3 _heading = -Vector3.UnitZ;
    private Vector3 _position;
    private Quaternion _rotation = Quaternion.Identity;
    private Vector3 _lastTargetPosition;
    private Vector3 _overviewFocus;
    private bool _snapNext = true;
    private float _shake;
    private float _shakeTime;

    private bool BallCamWanted => _ballCam != _ballCamHeld;

    public override void OnCreate()
    {
        if (!string.IsNullOrWhiteSpace(inputMappingAsset))
        {
            try { _inputActions = InputActionMap.Load(inputMappingAsset); }
            catch (Exception exception)
            {
                Debug.LogError($"Unable to load RocketLeg input map '{inputMappingAsset}': {exception.Message}");
            }
        }

        blueCar ??= GameObject.Find("Blue Car");
        orangeCar ??= GameObject.Find("Orange Car");
        ball ??= GameObject.Find("Ball");
        _camera = GameObject.GetComponent<CameraComponent>();
        _baseFov = _camera?.Fov ?? 70.0f;
        OnSettingsChanged(SettingsService.Current);
        SettingsService.Changed += OnSettingsChanged;
        _ballCam = startInBallCam && _settings.BallCamByDefault;
        _ballWeight = _ballCam ? 1.0f : 0.0f;
        CameraShake.Clear();
        SetTarget(blueCar);
    }

    public override void OnDestroy() => SettingsService.Changed -= OnSettingsChanged;

    /// <summary>Follows <paramref name="car"/> from now on, cutting straight behind it.</summary>
    public void Follow(GameObject? car)
    {
        // Jolts raised while another camera had the view (a replay's explosion) are not this view's to feel.
        CameraShake.Clear();
        _shake = 0.0f;
        if (car is not null) SetTarget(car);
    }

    /// <summary>A kickoff is about to start: back to the player's kickoff camera, cut behind the car.</summary>
    public void OnKickoff()
    {
        _ballCam = startInBallCam && _settings.BallCamByDefault;
        _ballWeight = BallCamWanted ? 1.0f : 0.0f;
        _swivel = Vector2.Zero;
        _snapNext = true;
    }

    public override void OnUpdate(float deltaTime)
    {
        if (PlayerInputGate.IsBlocked || _inputActions is null)
        {
            // A menu has the controls: let go of everything that is held.
            _ballCamHeld = false;
            _rearView = false;
            _swivelInput = Vector2.Zero;
            return;
        }

        if (_settings.BallCamMode == BallCamMode.Hold)
            _ballCamHeld = _inputActions.IsDown("CameraBallToggle");
        else if (_inputActions.WasPressed("CameraBallToggle"))
            _ballCam = !_ballCam;

        var rear = _inputActions.IsDown("CameraRearView");
        if (rear != _rearView)
        {
            _rearView = rear;
            _snapNext = true; // the view behind is a cut, not a swing round
        }
        _swivelInput = _inputActions.GetVector2("CameraSwivelX", "CameraSwivelY");

        if (_inputActions.WasPressed("CameraCycleView"))
        {
            _view = _view == CameraView.Player ? CameraView.Overview : CameraView.Player;
            _snapNext = true;
        }
        if (_inputActions.WasPressed("CameraSwitchCar"))
            SetTarget(_target?.EntityId == blueCar?.EntityId ? orangeCar : blueCar);
    }

    public override void OnLateUpdate(float deltaTime)
    {
        if (deltaTime <= 0.0f) return;
        // Settings changes made from the pause menu apply as they are made.
        _baseFov = Math.Clamp(_settings.FieldOfView, 40.0f, 120.0f);

        var collected = CameraShake.Collect(GameObject.WorldPosition);
        _shake = _settings.CameraShake ? MathF.Min(1.0f, _shake + collected) : 0.0f;
        _shake = MathF.Max(0.0f, _shake - ShakeDecay * deltaTime);
        _shakeTime += deltaTime;

        if (_view == CameraView.Overview)
        {
            UpdateOverview(deltaTime);
            return;
        }
        if (_target is null) return;
        UpdateFov(deltaTime);

        // While the followed car is a wreck, stay put and watch the ball.
        if (_targetCar?.IsDemolished == true)
        {
            if (BallPosition() is { } watched)
                _rotation = Quaternion.Slerp(_rotation, CameraMath.LookAlong(watched - _position, Vector3.UnitY),
                                             CameraMath.Damp(4.0f, deltaTime));
            Apply();
            return;
        }

        var targetPosition = _target.WorldPosition;
        if (Vector3.DistanceSquared(targetPosition, _lastTargetPosition) > CutDistance * CutDistance) _snapNext = true;
        _lastTargetPosition = targetPosition;

        var snap = _snapNext;
        _snapNext = false;
        var wantBall = BallCamWanted && BallPosition() is not null;
        _ballWeight = snap ? (wantBall ? 1.0f : 0.0f)
            : MoveTowards(_ballWeight, wantBall ? 1.0f : 0.0f, Math.Clamp(_settings.CameraTransitionSpeed, 0.1f, 10.0f) * deltaTime * 2.0f);
        var swivelTarget = new Vector2(_swivelInput.X * SwivelYawRange, -_swivelInput.Y * SwivelPitchRange);
        _swivel = snap ? swivelTarget
            : Vector2.Lerp(_swivel, swivelTarget, CameraMath.Damp(Math.Clamp(_settings.CameraSwivelSpeed, 0.5f, 20.0f) * 2.0f, deltaTime));

        UpdateUp(snap, deltaTime);
        var (eye, focus) = PlayerShot(targetPosition, snap, deltaTime);

        var stiffness = Math.Clamp(_settings.CameraStiffness, 0.0f, 1.0f);
        var positionSharpness = 5.0f + 13.0f * stiffness;
        // Ball cam must follow its orbit promptly when the ball crosses behind the car.
        if (_ballWeight > 0.0f) positionSharpness *= 1.0f + 0.8f * _ballWeight;
        _position = snap ? eye : Vector3.Lerp(_position, eye, CameraMath.Damp(positionSharpness, deltaTime));
        _position = InsideStands(targetPosition, AboveFloor(_position));

        var look = CameraMath.LookAlong(focus - _position, Vector3.UnitY);
        // The angle setting tilts the view about its own horizontal axis.
        look = Quaternion.Normalize(look * Quaternion.CreateFromAxisAngle(Vector3.UnitX, _settings.CameraAngle * MathF.PI / 180.0f));
        _rotation = snap ? look : Quaternion.Slerp(_rotation, look, CameraMath.Damp(rotationSharpness, deltaTime));
        Apply();
    }

    /// <summary>Where the camera wants to be and what it aims at, behind the car (car cam and ball cam blended).</summary>
    private (Vector3 Eye, Vector3 Focus) PlayerShot(Vector3 targetPosition, bool snap, float deltaTime)
    {
        // The frame the shot is built in. Car cam uses the car's surface, so it stays behind the car along a wall.
        // Ball cam uses the world's: it puts the camera on the far side of the car from the ball across the
        // arena, which for a car on a wall or bank is outside the arena behind the net. (Measured along the wall
        // instead, the direction to a ball out on the pitch has nothing left but its sideways part, and the camera
        // would slide along the wall away from the car.)
        var ballCam = !_rearView && _ballWeight > 0.0f && BallPosition() is not null;
        var up = ballCam ? Blend(_surfaceUp, Vector3.UnitY, SmoothStep(_ballWeight)) : _surfaceUp;
        var carFocus = targetPosition + up * lookHeight;
        var previous = CameraMath.OnPlane(_heading, up);

        // Car cam heading. On the ground: the car's nose along the surface. While the nose points steeply up or down
        // (a car climbing straight up) its direction on the plane is meaningless and reverses as the nose passes
        // vertical, so the camera keeps the heading it had. In the air: the direction of travel, so air rolls,
        // flips and spins leave the view alone until the car lands (too slow, or straight up: keep the heading).
        Vector3 heading;
        if (_offSurfaceTime > AirborneAfter && _targetCar is not null)
        {
            var velocity = _targetCar.PresentedStatus.Velocity;
            var travel = velocity - up * Vector3.Dot(velocity, up);
            heading = travel.LengthSquared() > AirHeadingMinimumSpeed * AirHeadingMinimumSpeed ? Vector3.Normalize(travel) : previous;
        }
        else
        {
            var nose = _target!.Forward;
            heading = MathF.Abs(Vector3.Dot(nose, up)) < NoseSteepLimit ? CameraMath.OnPlane(nose, up) : Vector3.Zero;
            if (heading == Vector3.Zero) heading = previous;
        }
        if (heading == Vector3.Zero && _targetCar is not null)
            heading = CameraMath.OnPlane(_targetCar.PresentedStatus.Velocity, up);
        if (heading == Vector3.Zero) heading = CameraMath.OnPlane(-Vector3.UnitZ, up);

        var focus = carFocus + heading * lookAhead;
        var distance = Math.Clamp(_settings.CameraDistance, 3.0f, 20.0f);
        var height = Math.Clamp(_settings.CameraHeight, 0.5f, 10.0f);

        if (!_rearView && BallPosition() is { } ballPosition && _ballWeight > 0.0f)
        {
            var ballFocus = ballPosition + Vector3.UnitY * 0.25f;
            var toBall = CameraMath.OnPlane(ballFocus - carFocus, up);
            if (toBall != Vector3.Zero && (ballFocus - carFocus).LengthSquared() > 0.09f)
            {
                // Swing round the car (not through it): turn the heading towards the ball by the blend.
                var eased = SmoothStep(_ballWeight);
                heading = CameraMath.Rotate(heading, up, CameraMath.SignedAngle(heading, toBall, up) * eased);
                // Aim between car and ball so a high ball stays in the frame; back off as it climbs.
                focus = Vector3.Lerp(focus, Vector3.Lerp(carFocus, ballFocus, 0.62f), eased);
                var verticalSeparation = MathF.Abs(Vector3.Dot(ballFocus - carFocus, up));
                distance += MathF.Max(0.0f, verticalSeparation - 3.0f) * 0.55f * eased;
            }
        }

        // The camera turns no faster than a car can on the ground, and more gently in the air, so spins, flips and
        // a ball passing over the car swing the view round rather than whipping it.
        if (!snap && previous != Vector3.Zero && deltaTime > 0.0f)
        {
            var grounded = _offSurfaceTime <= AirborneAfter;
            var limit = (grounded ? GroundTurnLimit : AirTurnLimit) * deltaTime;
            if (_ballWeight > 0.0f) limit = MathF.Max(limit, BallTurnLimit * deltaTime);
            var turn = Math.Clamp(CameraMath.SignedAngle(previous, heading, up), -limit, limit);
            heading = CameraMath.Rotate(previous, up, turn);
        }
        _heading = heading;

        if (_rearView)
        {
            heading = -heading;
            focus = carFocus + heading * lookAhead;
        }

        // A loose camera falls back as the car speeds away from it.
        if (!snap && _targetCar is not null)
        {
            var away = MathF.Max(0.0f, Vector3.Dot(_targetCar.PresentedStatus.Velocity, heading));
            distance += (1.0f - Math.Clamp(_settings.CameraStiffness, 0.0f, 1.0f)) * MathF.Min(away, 46.0f) * 0.06f;
        }

        var offset = -heading * distance + up * height;
        if (_swivel != Vector2.Zero)
        {
            offset = CameraMath.Rotate(offset, up, _swivel.X);
            var side = Vector3.Cross(offset, up);
            offset = CameraMath.Rotate(offset, side, _swivel.Y);
            // Swivelled, the camera looks at the car rather than ahead of where it was pointing.
            focus = Vector3.Lerp(focus, carFocus, MathF.Min(1.0f, MathF.Abs(_swivel.X) / 45.0f));
        }
        return (targetPosition + offset, focus);
    }

    /// <summary>Updates the car's surface frame (see <see cref="_surfaceUp"/>).</summary>
    private void UpdateUp(bool snap, float deltaTime)
    {
        var carUp = Vector3.Cross(_target!.Right, _target.Forward);
        carUp = carUp.LengthSquared() > 1e-6f ? Vector3.Normalize(carUp) : Vector3.UnitY;
        var grounded = _targetCar?.PresentedStatus.Has(CarStatusFlags.Grounded) ?? true;
        _offSurfaceTime = grounded || snap ? 0.0f : _offSurfaceTime + deltaTime;
        // Wheels skip on and off a surface; only a real jump or fall hands the frame back to the sky. A car on the
        // ceiling is about to fall off it, so the ceiling never becomes the frame.
        var onSurface = grounded || _offSurfaceTime < SurfaceGrace;
        // Near-level surfaces count as level, so body roll in corners and suspension pitch never move the frame.
        var surface = onSurface && carUp.Y > -0.1f
            ? Blend(Vector3.UnitY, carUp, SmoothStep(Math.Clamp((LevelUp - carUp.Y) / (LevelUp - SlopedUp), 0.0f, 1.0f)))
            : Vector3.UnitY;
        _surfaceUp = snap ? surface : Blend(_surfaceUp, surface, CameraMath.Damp(onSurface ? 12.0f : 4.0f, deltaTime));
    }

    private static Vector3 Blend(Vector3 from, Vector3 to, float amount)
    {
        var blended = Vector3.Lerp(from, to, amount);
        return blended.LengthSquared() > 1e-6f ? Vector3.Normalize(blended) : to;
    }

    /// <summary>The sideline broadcast camera: tracks the ball along the pitch, high above the side.</summary>
    private void UpdateOverview(float deltaTime)
    {
        var snap = _snapNext;
        _snapNext = false;
        _surfaceUp = Vector3.UnitY;
        var focus = BallPosition() ?? _target?.WorldPosition ?? Vector3.Zero;
        // Between goals the ball is parked out of play: watch the followed car, or the centre spot.
        _overviewFocus = snap ? focus : Vector3.Lerp(_overviewFocus, focus, CameraMath.Damp(3.0f, deltaTime));

        var along = Math.Clamp(_overviewFocus.X * 0.8f, -ArenaLayout.FloorHalfLength * 0.75f, ArenaLayout.FloorHalfLength * 0.75f);
        var eye = new Vector3(along, overviewHeight + MathF.Max(0.0f, _overviewFocus.Y) * 0.3f,
                              -(ArenaLayout.FloorHalfWidth + overviewSidelineOffset));
        _position = snap ? eye : Vector3.Lerp(_position, eye, CameraMath.Damp(2.5f, deltaTime));
        var look = CameraMath.LookAlong(_overviewFocus - _position, Vector3.UnitY);
        _rotation = snap ? look : Quaternion.Slerp(_rotation, look, CameraMath.Damp(6.0f, deltaTime));
        if (_camera is not null)
            _camera.Fov += (_baseFov - 10.0f - _camera.Fov) * (snap ? 1.0f : CameraMath.Damp(fovSharpness, deltaTime));
        Apply();
    }

    /// <summary><paramref name="eye"/> lifted out of the floor if it went below it.</summary>
    private static Vector3 AboveFloor(Vector3 eye) => eye with { Y = MathF.Max(eye.Y, MinimumEyeHeight) };

    /// <summary>
    /// <paramref name="eye"/> pulled in along its line to the car until it is no further than
    /// <see cref="StandClearance"/> outside the arena's walls, so it never ends up among the seats. Pulling along the
    /// line keeps the car (and in ball cam the ball) where they were in the frame.
    /// </summary>
    private static Vector3 InsideStands(Vector3 carPosition, Vector3 eye)
    {
        if (OutsideBy(eye) <= 0.0f) return eye;
        float inside = 0.0f, outside = 1.0f;
        for (var step = 0; step < 14; step++)
        {
            var middle = (inside + outside) * 0.5f;
            if (OutsideBy(Vector3.Lerp(carPosition, eye, middle)) > 0.0f) outside = middle; else inside = middle;
        }
        return Vector3.Lerp(carPosition, eye, inside);
    }

    /// <summary>How far (plan view) <paramref name="point"/> is beyond the allowed band outside the walls.</summary>
    private static float OutsideBy(Vector3 point)
    {
        var dx = MathF.Max(MathF.Abs(point.X) - (ArenaLayout.FloorHalfLength - ArenaLayout.CornerRadius), 0.0f);
        var dz = MathF.Max(MathF.Abs(point.Z) - (ArenaLayout.FloorHalfWidth - ArenaLayout.CornerRadius), 0.0f);
        return MathF.Sqrt(dx * dx + dz * dz) - (ArenaLayout.CornerRadius + ArenaLayout.BankRadius + StandClearance);
    }

    private void Apply()
    {
        var rotation = _rotation;
        if (_shake > 0.0f)
        {
            // Smooth noise from a few incommensurate sines, scaled by shake squared so small jolts stay subtle.
            var amount = _shake * _shake;
            var t = _shakeTime * 24.0f;
            var yaw = (MathF.Sin(t * 1.0f) + MathF.Sin(t * 2.3f + 1.7f) * 0.5f) * ShakeYaw * amount;
            var pitch = (MathF.Sin(t * 1.3f + 0.4f) + MathF.Sin(t * 2.9f + 2.1f) * 0.5f) * ShakePitch * amount;
            const float toRadians = MathF.PI / 180.0f;
            rotation = Quaternion.Normalize(rotation * Quaternion.CreateFromYawPitchRoll(yaw * toRadians, pitch * toRadians, 0.0f));
        }
        GameObject.WorldPosition = _position;
        GameObject.WorldRotationQuaternion = rotation;
    }

    private void SetTarget(GameObject? target)
    {
        _target = target;
        _targetCar = target?.GetComponent<ArcadeCarController>();
        _lastTargetPosition = target?.WorldPosition ?? Vector3.Zero;
        _swivel = Vector2.Zero;
        _snapNext = true;
        // Cut now, so whoever hands the camera over (a replay ending) sees the new view this frame.
        if (target is not null && _view == CameraView.Player && _targetCar?.IsDemolished != true)
        {
            UpdateUp(true, 0.0f);
            _ballWeight = BallCamWanted && BallPosition() is not null ? 1.0f : 0.0f;
            var (eye, focus) = PlayerShot(target.WorldPosition, true, 0.0f);
            _position = InsideStands(target.WorldPosition, AboveFloor(eye));
            _rotation = CameraMath.LookAlong(focus - _position, Vector3.UnitY);
            Apply();
        }
    }

    private void OnSettingsChanged(GameSettings settings)
    {
        _settings = settings.Clone();
        _baseFov = Math.Clamp(settings.FieldOfView, 40.0f, 120.0f);
    }

    private Vector3? BallPosition() =>
        ball is not null && ball.WorldPosition.Y < ballCamCeiling ? ball.WorldPosition : null;

    private void UpdateFov(float deltaTime)
    {
        if (_camera is null) return;
        var kick = _targetCar?.IsSupersonic == true ? supersonicFovKick : _targetCar?.IsBoosting == true ? boostFovKick : 0.0f;
        _camera.Fov += (_baseFov + kick - _camera.Fov) * CameraMath.Damp(fovSharpness, deltaTime);
    }

    private static float MoveTowards(float value, float target, float step) =>
        value < target ? MathF.Min(target, value + step) : MathF.Max(target, value - step);

    private static float SmoothStep(float t) => t * t * (3.0f - 2.0f * t);
}
