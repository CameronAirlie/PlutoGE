using System;
using System.Numerics;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Settings;

namespace RocketLeg.Scripts;

/// <summary>
/// Rocket-style third-person camera. C toggles ball focus and Tab changes the
/// followed car. The session points it at the local player's car with
/// <see cref="Follow"/>; field of view and the starting ball cam come from the
/// player's settings. When the followed car jumps across the arena (a kickoff,
/// a respawn) the view cuts to it instead of sweeping after it.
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
    private Vector3 _lastTargetPosition;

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
        if (_target is null || deltaTime <= 0.0f) return;
        // Hold the last view while the followed car is a parked wreck.
        if (_targetCar?.IsDemolished == true) return;
        if (Vector3.DistanceSquared(_target.WorldPosition, _lastTargetPosition) > CutDistance * CutDistance)
        {
            SnapToTarget();
            return;
        }
        UpdateFov(deltaTime);

        var forward = FlatDirection(_target.Forward, -Vector3.UnitZ);
        var targetPosition = _target.WorldPosition;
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
                _target,
                out var hit))
        {
            desiredPosition = targetPosition + Vector3.UnitY * lookHeight +
                              cameraRay / rayLength * MathF.Max(1.0f, hit.Distance - 0.25f);
        }

        var desiredRotation = CameraMath.LookRotation(desiredPosition, focus);
        // Ball cam must follow its orbit promptly when the ball crosses behind
        // the car; a slow positional blend can pass through the car and lose it.
        var positionAmount = CameraMath.Damp(_ballCam ? positionSharpness * 1.8f : positionSharpness, deltaTime);
        var rotationAmount = CameraMath.Damp(rotationSharpness, deltaTime);
        _smoothedPosition = Vector3.Lerp(_smoothedPosition, desiredPosition, positionAmount);
        _smoothedRotation = new Vector3(
            CameraMath.LerpAngle(_smoothedRotation.X, desiredRotation.X, rotationAmount),
            CameraMath.LerpAngle(_smoothedRotation.Y, desiredRotation.Y, rotationAmount),
            CameraMath.LerpAngle(_smoothedRotation.Z, desiredRotation.Z, rotationAmount));

        GameObject.WorldPosition = _smoothedPosition;
        GameObject.WorldRotation = _smoothedRotation;
        _lastTargetPosition = targetPosition;
    }

    private void SnapToTarget()
    {
        if (_target is null) return;
        var forward = FlatDirection(_target.Forward, -Vector3.UnitZ);
        var targetPosition = _target.WorldPosition;
        _lastTargetPosition = targetPosition;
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
        _smoothedRotation = CameraMath.LookRotation(_smoothedPosition, focus);
        GameObject.WorldPosition = _smoothedPosition;
        GameObject.WorldRotation = _smoothedRotation;
    }

    private void SetTarget(GameObject? target)
    {
        _target = target;
        _targetCar = target?.GetComponent<ArcadeCarController>();
        SnapToTarget();
    }

    private void OnSettingsChanged(GameSettings settings) => _baseFov = Math.Clamp(settings.FieldOfView, 40.0f, 120.0f);

    private bool BallInPlay() => _ballCam && ball is not null && ball.WorldPosition.Y < ballCamCeiling;

    private void UpdateFov(float deltaTime)
    {
        if (_camera is null) return;
        var kick = _targetCar?.IsSupersonic == true ? supersonicFovKick : _targetCar?.IsBoosting == true ? boostFovKick : 0.0f;
        _camera.Fov += (_baseFov + kick - _camera.Fov) * CameraMath.Damp(fovSharpness, deltaTime);
    }

    private static Vector3 FlatDirection(Vector3 value, Vector3 fallback)
    {
        value.Y = 0.0f;
        return value.LengthSquared() > 0.0001f ? Vector3.Normalize(value) : fallback;
    }
}
