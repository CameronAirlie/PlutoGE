using System;
using System.Numerics;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts;

/// <summary>
/// Presentation for an <see cref="ArcadeCarController"/> on the same entity:
/// suspension-following, steering and spinning wheels, the team-coloured boost
/// flame, the supersonic trail and the demolition burst. It only reads car
/// state, so the physics controller stays free of rendering concerns.
/// <para>
/// What it draws is a <see cref="CarStatus"/>: the car's own each frame, or a
/// recorded one while a goal replay shows it (<see cref="ShowRecorded"/>).
/// </para>
/// <para>
/// Expected children (created by <c>generate_arena.py</c>): <c>Visual Root</c>,
/// which cancels the chassis scale so everything under it is in metres, holding
/// <c>Wheel FL/FR/RL/RR</c>, <c>Exhaust</c>, <c>Boost Flame</c> and
/// <c>Supersonic Trail</c>. The demolition emitter is a scene-level entity.
/// </para>
/// </summary>
public sealed class CarVisuals : ScriptBehaviour
{
    private static readonly string[] WheelNames = { "Wheel FL", "Wheel FR", "Wheel RL", "Wheel RR" };

    [SerializedField] private float wheelRadius = 0.32f;
    // Highest a compressed wheel may ride, in chassis-height units of travel.
    [SerializedField] private float minimumWheelExtension = 0.35f;
    [SerializedField] private GameObject? demolitionEffect;

    private ArcadeCarController? _car;
    private GameObject? _visualRoot;
    private readonly GameObject?[] _wheels = new GameObject?[ArcadeCarController.WheelCount];
    private readonly float[] _wheelSpin = new float[ArcadeCarController.WheelCount];
    private MeshComponent? _exhaust;
    private ParticleSystemComponent? _boostFlame;
    private ParticleSystemComponent? _supersonicTrail;
    private ParticleSystemComponent? _demolitionBurst;
    private Vector3 _exhaustIdleEmission;
    private Vector3 _flameColour;
    private bool _flameOn;
    private bool _trailOn;
    private bool _wreckHidden;
    private Vector3 _lastDrivenPosition;
    private CarStatus? _recorded;

    public override void OnCreate()
    {
        _car = GameObject.GetComponent<ArcadeCarController>();
        if (_car is null)
        {
            Debug.LogError($"{GameObject.Name}: CarVisuals needs an ArcadeCarController on the same entity.");
            return;
        }

        _visualRoot = GameObject.FindChild("Visual Root");
        for (var wheel = 0; wheel < _wheels.Length; wheel++)
            _wheels[wheel] = _visualRoot?.FindChild(WheelNames[wheel]);
        _exhaust = _visualRoot?.FindChild("Exhaust")?.GetComponent<MeshComponent>();
        _boostFlame = _visualRoot?.FindChild("Boost Flame")?.GetComponent<ParticleSystemComponent>();
        _supersonicTrail = _visualRoot?.FindChild("Supersonic Trail")?.GetComponent<ParticleSystemComponent>();
        demolitionEffect ??= GameObject.Find("Demolition Effect");
        _demolitionBurst = demolitionEffect?.GetComponent<ParticleSystemComponent>();

        _flameColour = _car.Team == Team.Blue ? new Vector3(0.35f, 0.75f, 1.0f) : new Vector3(1.0f, 0.55f, 0.12f);
        if (_boostFlame is not null) _boostFlame.StartColor = _flameColour;
        if (_exhaust is not null) _exhaustIdleEmission = _exhaust.Emission;
        _boostFlame?.Stop();
        _supersonicTrail?.Stop();
        _car.Demolished += OnDemolished;
        _lastDrivenPosition = GameObject.WorldPosition;
    }

    public override void OnDestroy()
    {
        if (_car is not null) _car.Demolished -= OnDemolished;
    }

    /// <summary>
    /// Draws <paramref name="status"/> instead of the car's own state (a goal replay posing the car) until
    /// <see cref="ShowLive"/>. A recorded demolition bursts as the live one does.
    /// </summary>
    public void ShowRecorded(in CarStatus status)
    {
        // Bursts when the recording reaches a demolition, not when a replay starts on a wreck.
        if (_recorded is { } shown && !shown.Has(CarStatusFlags.Demolished) && status.Has(CarStatusFlags.Demolished)) Burst();
        _recorded = status;
    }

    /// <summary>Goes back to drawing the car's own state.</summary>
    public void ShowLive() => _recorded = null;

    public override void OnLateUpdate(float deltaTime)
    {
        if (_car is null) return;
        var status = _recorded ?? _car.CaptureStatus();

        var wrecked = status.Has(CarStatusFlags.Demolished);
        if (wrecked != _wreckHidden)
        {
            _wreckHidden = wrecked;
            if (_visualRoot is not null) _visualRoot.Active = !wrecked;
        }
        if (wrecked)
        {
            SetFlame(false);
            SetTrail(false);
            return;
        }
        _lastDrivenPosition = GameObject.WorldPosition;

        UpdateWheels(status, deltaTime);
        SetFlame(status.Has(CarStatusFlags.Boosting));
        SetTrail(status.Has(CarStatusFlags.Supersonic));
    }

    private void UpdateWheels(in CarStatus status, float deltaTime)
    {
        // Wheels follow suspension travel without adding snagging wheel
        // colliders. The chassis remains the sole body for ball/car impacts.
        var chassisHeight = MathF.Max(MathF.Abs(GameObject.Scale.Y), 0.2f);
        var forwardSpeed = Vector3.Dot(status.Velocity, GameObject.Forward);
        var centre = GameObject.WorldPosition;
        var up = Vector3.Cross(GameObject.Right, GameObject.Forward);
        up = up.LengthSquared() > 0.0001f ? Vector3.Normalize(up) : Vector3.UnitY;
        for (var wheel = 0; wheel < _wheels.Length; wheel++)
        {
            var visual = _wheels[wheel];
            if (visual is null) continue;
            var extension = status.GetWheelExtension(wheel);
            // The suspension measured the ground before the physics step moved
            // the chassis; on a landing the car has since dropped by up to one
            // step of fall. Re-measure from where the chassis is drawn now so a
            // hanging wheel never sinks into the surface it is about to touch.
            var offset = visual.WorldPosition - centre;
            var mount = centre + offset - up * Vector3.Dot(offset, up);
            if (Physics.Raycast(mount, -up, extension * chassisHeight, GameObject, out var hit) &&
                Vector3.Dot(hit.Normal, up) > 0.25f)
                extension = MathF.Min(extension, hit.Distance / chassisHeight);
            extension = MathF.Max(extension, minimumWheelExtension);
            var position = visual.Position;
            position.Y = wheelRadius - extension * chassisHeight;
            visual.Position = position;

            // Free wheels keep spinning down slowly rather than stopping dead.
            var spinRate = status.IsWheelTouching(wheel) ? forwardSpeed / MathF.Max(wheelRadius, 0.05f) : 0.0f;
            _wheelSpin[wheel] = (_wheelSpin[wheel] - spinRate * deltaTime) % (MathF.PI * 2.0f);
            var steer = wheel < 2 ? -status.SteerAngle : 0.0f;
            // The cylinder's axis is local Y: lay it along the axle (X), then spin about the axle.
            visual.RotationQuaternion = Quaternion.CreateFromAxisAngle(Vector3.UnitY, steer) *
                                        Quaternion.CreateFromAxisAngle(Vector3.UnitX, _wheelSpin[wheel]) *
                                        Quaternion.CreateFromAxisAngle(Vector3.UnitZ, MathF.PI * 0.5f);
        }
    }

    private void SetFlame(bool on)
    {
        if (_flameOn == on) return;
        _flameOn = on;
        if (on) _boostFlame?.Play();
        else _boostFlame?.Stop(clear: false);
        if (_exhaust is not null) _exhaust.Emission = on ? _flameColour * 6.0f : _exhaustIdleEmission;
    }

    private void SetTrail(bool on)
    {
        if (_trailOn == on) return;
        _trailOn = on;
        if (on) _supersonicTrail?.Play();
        else _supersonicTrail?.Stop(clear: false);
    }

    private void OnDemolished(ArcadeCarController attacker)
    {
        // A replay draws its own demolitions; this is the live car's.
        if (_recorded is null) Burst();
    }

    private void Burst()
    {
        SetFlame(false);
        SetTrail(false);
        if (_demolitionBurst is null) return;
        _demolitionBurst.StartColor = _flameColour;
        _demolitionBurst.Emit(_lastDrivenPosition, 90);
    }
}
