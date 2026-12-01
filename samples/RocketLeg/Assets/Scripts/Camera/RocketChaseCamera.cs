using System;
using System.Numerics;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Settings;

namespace RocketLeg.Scripts;

/// <summary>
/// Rocket-style third-person camera. C toggles ball focus and Tab changes the
/// followed car. The session points it at the local player's car with
/// <see cref="Follow"/>; field of view and the starting ball cam come from the
/// player's settings. A goal replay takes the view over with
/// <see cref="DirectView"/>. When the followed car jumps across the arena
/// (a kickoff, a respawn) the view cuts to it instead of sweeping after it.
/// </summary>
public sealed class RocketChaseCamera : ScriptBehaviour
{
    [SerializedField] private GameObject? blueCar;
    [SerializedField] private GameObject? orangeCar;
    [SerializedField] private GameObject? ball;
    [SerializedField] private float distance = 8.5f;
    [SerializedField] private float height = 3.3f;
    [SerializedField] private float lookHeight = 1.0f;
    [SerializedField] private float lookAhead = 4.0f;
    [SerializedField] private float positionSharpness = 9.0f;
    [SerializedField] private float rotationSharpness = 12.0f;
    [SerializedField] private bool startInBallCam = true;
    // Extra field of view while the followed car is boosting or supersonic.
    [SerializedField] private float boostFovKick = 4.0f;
    [SerializedField] private float supersonicFovKick = 8.0f;
    [SerializedField] private float fovSharpness = 4.0f;
    // The ball is ignored above this height (it is parked there between goals).
    [SerializedField] private float ballCamCeiling = 60.0f;
    // A followed car that moves further than this in one frame was teleported: cut to it.
    private const float CutDistance = 8.0f;
    [SerializedField, InputMappingAsset] private string inputMappingAsset = "project://Input/RocketLeg.plutoinput";

    public GameObject? FollowedCar => _target;
    public ArcadeCarController? FollowedController => _targetCar;
    public bool BallCamEnabled => _ballCam;
    private GameObject? _target;
    private ArcadeCarController? _targetCar;
    private CameraComponent? _camera;
    private float _baseFov;
    private Vector3 _smoothedPosition;
    private Vector3 _smoothedRotation;
    private bool _ballCam;
    private InputActionMap? _inputActions;
    // While set, the view follows this car in ball cam, whatever the player chose (a goal replay).
    private GameObject? _directed;
    private ArcadeCarController? _directedCar;
    private Vector3 _lastViewTargetPosition;

    private GameObject? ViewTarget => _directed ?? _target;
    private ArcadeCarController? ViewCar => _directed is not null ? _directedCar : _targetCar;
    private bool ViewBallCam => _directed is not null || _ballCam;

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
        _ballCam = startInBallCam && SettingsService.Current.BallCamByDefault;
        OnSettingsChanged(SettingsService.Current);
        SettingsService.Changed += OnSettingsChanged;
        SetTarget(blueCar);
    }

    public override void OnDestroy() => SettingsService.Changed -= OnSettingsChanged;

    /// <summary>Follows <paramref name="car"/> from now on, snapping straight behind it.</summary>
    public void Follow(GameObject? car)
    {
        if (car is not null) SetTarget(car);
    }

    /// <summary>
    /// Cuts to <paramref name="car"/> in ball cam and stays on it until <see cref="EndDirectedView"/>, overriding the
    /// player's car and ball cam choice (which still change meanwhile and apply afterwards).
    /// </summary>
    public void DirectView(GameObject car)
    {
        _directed = car;
        _directedCar = car.GetComponent<ArcadeCarController>();
        SnapToTarget();
    }

    /// <summary>Cuts back to the player's own view.</summary>
    public void EndDirectedView()
    {
        if (_directed is null) return;
        _directed = null;
        _directedCar = null;
        SnapToTarget();
    }

    public override void OnUpdate(float deltaTime)
    {
        if (PlayerInputGate.IsBlocked) return;
        if (_inputActions?.WasPressed("CameraBallToggle") == true) _ballCam = !_ballCam;
        if (_inputActions?.WasPressed("CameraSwitchCar") == true)
        {
            SetTarget(_target?.EntityId == blueCar?.EntityId ? orangeCar : blueCar);
        }
    }

    public override void OnLateUpdate(float deltaTime)
    {
        var target = ViewTarget;
        if (target is null || deltaTime <= 0.0f) return;
        // Hold the last view while the followed car is a parked wreck.
        if (ViewCar?.IsDemolished == true) return;
        if (Vector3.DistanceSquared(target.WorldPosition, _lastViewTargetPosition) > CutDistance * CutDistance)
        {
            SnapToTarget();
            return;
        }
        UpdateFov(deltaTime);

        var forward = FlatDirection(target.Forward, -Vector3.UnitZ);
        var targetPosition = target.WorldPosition;
        var carFocus = targetPosition + Vector3.UnitY * lookHeight;
        var cameraHeading = forward;
        var focus = carFocus + forward * lookAhead;
        var cameraDistance = distance;

        if (BallInPlay())
        {
            var ballFocus = ball!.WorldPosition + Vector3.UnitY * 0.25f;
            var flatToBall = ballFocus - carFocus;
            flatToBall.Y = 0.0f;
            if (flatToBall.LengthSquared() > 0.09f)
            {
                // Orbit opposite the ball. The car is then geometrically between
                // camera and ball instead of being allowed to drift behind view.
                cameraHeading = Vector3.Normalize(flatToBall);
            }

            // Aim between the subjects. Horizontal alignment comes from the
            // orbit above; this blend keeps both a grounded car and an airborne
            // ball inside the vertical field of view.
            focus = Vector3.Lerp(carFocus, ballFocus, 0.62f);
            var verticalSeparation = MathF.Abs(ballFocus.Y - carFocus.Y);
            cameraDistance += MathF.Max(0.0f, verticalSeparation - 3.0f) * 0.55f;
        }

        var desiredPosition = targetPosition - cameraHeading * cameraDistance + Vector3.UnitY * height;

        // Pull the camera in when the wall behind the car would obscure it.
        var cameraRay = desiredPosition - (targetPosition + Vector3.UnitY * lookHeight);
        var rayLength = cameraRay.Length();
        if (rayLength > 0.001f && Physics.Raycast(
                targetPosition + Vector3.UnitY * lookHeight,
                cameraRay / rayLength,
                rayLength,
                target,
                out var hit))
        {
            desiredPosition = targetPosition + Vector3.UnitY * lookHeight +
                              cameraRay / rayLength * MathF.Max(1.0f, hit.Distance - 0.25f);
        }

        var desiredRotation = LookRotation(desiredPosition, focus);
        // Ball cam must follow its orbit promptly when the ball crosses behind
        // the car; a slow positional blend can pass through the car and lose it.
        var positionAmount = Damp(ViewBallCam ? positionSharpness * 1.8f : positionSharpness, deltaTime);
        var rotationAmount = Damp(rotationSharpness, deltaTime);
        _smoothedPosition = Vector3.Lerp(_smoothedPosition, desiredPosition, positionAmount);
        _smoothedRotation = new Vector3(
            LerpAngle(_smoothedRotation.X, desiredRotation.X, rotationAmount),
            LerpAngle(_smoothedRotation.Y, desiredRotation.Y, rotationAmount),
            LerpAngle(_smoothedRotation.Z, desiredRotation.Z, rotationAmount));

        GameObject.WorldPosition = _smoothedPosition;
        GameObject.WorldRotation = _smoothedRotation;
        _lastViewTargetPosition = targetPosition;
    }

    private void SnapToTarget()
    {
        var target = ViewTarget;
        if (target is null) return;
        var forward = FlatDirection(target.Forward, -Vector3.UnitZ);
        var targetPosition = target.WorldPosition;
        _lastViewTargetPosition = targetPosition;
        var carFocus = targetPosition + Vector3.UnitY * lookHeight;
        var cameraHeading = forward;
        var focus = carFocus + forward * lookAhead;
        if (BallInPlay())
        {
            var ballFocus = ball!.WorldPosition + Vector3.UnitY * 0.25f;
            var flatToBall = ballFocus - carFocus;
            flatToBall.Y = 0.0f;
            if (flatToBall.LengthSquared() > 0.09f) cameraHeading = Vector3.Normalize(flatToBall);
            focus = Vector3.Lerp(carFocus, ballFocus, 0.62f);
        }
        _smoothedPosition = targetPosition - cameraHeading * distance + Vector3.UnitY * height;
        _smoothedRotation = LookRotation(_smoothedPosition, focus);
        GameObject.WorldPosition = _smoothedPosition;
        GameObject.WorldRotation = _smoothedRotation;
    }

    private void SetTarget(GameObject? target)
    {
        _target = target;
        _targetCar = target?.GetComponent<ArcadeCarController>();
        if (_directed is null) SnapToTarget();
    }

    private void OnSettingsChanged(GameSettings settings) => _baseFov = Math.Clamp(settings.FieldOfView, 40.0f, 120.0f);

    private bool BallInPlay() => ViewBallCam && ball is not null && ball.WorldPosition.Y < ballCamCeiling;

    private void UpdateFov(float deltaTime)
    {
        if (_camera is null) return;
        var car = ViewCar;
        var kick = car?.IsSupersonic == true ? supersonicFovKick : car?.IsBoosting == true ? boostFovKick : 0.0f;
        _camera.Fov += (_baseFov + kick - _camera.Fov) * Damp(fovSharpness, deltaTime);
    }

    private static Vector3 LookRotation(Vector3 position, Vector3 focus)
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

    private static Vector3 FlatDirection(Vector3 value, Vector3 fallback)
    {
        value.Y = 0.0f;
        return value.LengthSquared() > 0.0001f ? Vector3.Normalize(value) : fallback;
    }

    private static float Damp(float sharpness, float deltaTime) =>
        sharpness <= 0.0f ? 1.0f : 1.0f - MathF.Exp(-sharpness * deltaTime);

    private static float LerpAngle(float from, float to, float amount)
    {
        var delta = (to - from) % 360.0f;
        if (delta > 180.0f) delta -= 360.0f;
        if (delta < -180.0f) delta += 360.0f;
        return from + delta * Math.Clamp(amount, 0.0f, 1.0f);
    }
}
