using System;
using System.Numerics;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts;

/// <summary>
/// Presentation for an <see cref="ArcadeCarController"/> on the same entity:
/// suspension-following, steering and spinning wheels, the team-coloured boost
/// flame, the supersonic trail and the demolition burst. It only reads the
/// car's <see cref="ArcadeCarController.PresentedStatus"/>, so the physics
/// controller stays free of rendering concerns and a goal replay, a network
/// replica and the simulating car all look the same.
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
    private ParticleSystemComponent? _boostCore;
    private ParticleSystemComponent? _boostSmoke;
    private RigidbodyComponent? _body;
    private ParticleSystemComponent? _supersonicTrail;
    private ParticleSystemComponent? _demolitionBurst;
    private Vector3 _exhaustIdleEmission;
    private Vector3 _flameColour;
    private bool _flameOn;
    private bool _trailOn;
    private bool _wreckHidden;
    private Vector3 _lastDrivenPosition;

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
        _body = GameObject.GetComponent<RigidbodyComponent>();
        if (_boostFlame is not null)
        {
            // The team's flame glows in its own colour (a particle's glow comes from its material).
            _boostFlame.ParticleSystemAsset = $"project://Effects/BoostFlame{_car.Team}.plutoparticles";
            // A white-hot core inside the flame and smoke trailing behind, made here so the scene needs no edits.
            _boostCore = AddBoostLayer("Boost Core", "BoostCore", Vector3.Zero);
            _boostSmoke = AddBoostLayer("Boost Smoke", "BoostSmoke", new Vector3(0.0f, 0.25f, 0.0f));
        }
        if (_exhaust is not null) _exhaustIdleEmission = _exhaust.Emission;
        _boostFlame?.Stop();
        _boostCore?.Stop();
        _boostSmoke?.Stop();
        _supersonicTrail?.Stop();
        _car.Demolished += OnDemolished;
        _car.PresentationReset += OnPresentationReset;
        _lastDrivenPosition = GameObject.WorldPosition;
    }

    public override void OnDestroy()
    {
        if (_car is null) return;
        _car.Demolished -= OnDemolished;
        _car.PresentationReset -= OnPresentationReset;
    }

    public override void OnLateUpdate(float deltaTime)
    {
        if (_car is null) return;

        var status = _car.PresentedStatus;
        var wrecked = status.Has(CarStatusFlags.Demolished);
        if (wrecked != _wreckHidden)
        {
            // A replay has no Demolished event: it shows the burst where the recorded car went out.
            if (wrecked && _car.IsPuppet) OnDemolished(_car);
            _wreckHidden = wrecked;
            if (_visualRoot is not null) _visualRoot.Active = !wrecked;
        }
        if (wrecked) return;
        _lastDrivenPosition = GameObject.WorldPosition;

        UpdateWheels(status, deltaTime);
        SetFlame(status.Has(CarStatusFlags.Boosting));
        SetTrail(status.Has(CarStatusFlags.Supersonic));
    }

    /// <summary>The car now shows a different source (a replay began or ended): show its state without effects.</summary>
    private void OnPresentationReset()
    {
        _wreckHidden = _car!.PresentedStatus.Has(CarStatusFlags.Demolished);
        if (_visualRoot is not null) _visualRoot.Active = !_wreckHidden;
        _lastDrivenPosition = GameObject.WorldPosition;
        _flameOn = _trailOn = false;
        _boostFlame?.Stop();
        _boostCore?.Stop();
        _boostSmoke?.Stop();
        _supersonicTrail?.Stop();
        if (_exhaust is not null) _exhaust.Emission = _exhaustIdleEmission;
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
        foreach (var layer in new[] { _boostFlame, _boostCore, _boostSmoke })
        {
            if (on) layer?.Play();
            else layer?.Stop(clear: false);
        }
        if (_exhaust is not null) _exhaust.Emission = on ? _flameColour * 6.0f : _exhaustIdleEmission;
    }

    private void SetTrail(bool on)
    {
        if (_trailOn == on) return;
        _trailOn = on;
        if (on) _supersonicTrail?.Play();
        else _supersonicTrail?.Stop(clear: false);
    }

    /// <summary>A child of the boost flame (so it points the same way) playing <paramref name="effect"/>.</summary>
    private ParticleSystemComponent? AddBoostLayer(string name, string effect, Vector3 localPosition)
    {
        var flame = _boostFlame!.GameObject;
        var entity = flame.FindChild(name) ?? GameObject.Create(name, flame);
        if (entity is null) return null;
        entity.Position = localPosition;
        entity.RotationQuaternion = Quaternion.Identity;
        var particles = entity.GetComponent<ParticleSystemComponent>() ?? entity.AddComponent<ParticleSystemComponent>();
        if (particles is not null) particles.ParticleSystemAsset = $"project://Effects/{effect}.plutoparticles";
        return particles;
    }

    /// <summary>Sparks and dust where the car body hits the arena, another car or the ball.</summary>
    public override void OnCollisionEnter(Collision collision)
    {
        if (_car is null || _wreckHidden) return;
        var other = collision.Other;
        // A simulating car knows its velocity from before the solver; replicas and replays carry theirs in the status.
        var velocity = _car.IsReplica || _car.IsPuppet ? _car.PresentedStatus.Velocity : _car.PreContactVelocity;
        var mass = _body?.Mass ?? 0.0f;
        if (other.HasTag("car"))
        {
            var otherCar = other.GetComponent<ArcadeCarController>();
            if (otherCar is null || otherCar.IsDemolished) return;
            var otherVelocity = otherCar.IsReplica || otherCar.IsPuppet ? otherCar.PresentedStatus.Velocity : otherCar.PreContactVelocity;
            var speed = ImpactEffects.ClosingSpeed(velocity, otherVelocity, collision.Normal, collision.Impulse, mass);
            ImpactEffects.CarHitCar(GameObject.EntityId, other.EntityId, collision.Point, collision.Normal, speed);
        }
        else if (other.HasTag("ball"))
        {
            var ballVelocity = other.GetComponent<RocketBall>()?.PreContactVelocity ?? Vector3.Zero;
            // The ball has already been knocked away from the car: judge the hit by the car's approach alone.
            var speed = MathF.Max(-Vector3.Dot(velocity, collision.Normal),
                                  ImpactEffects.ClosingSpeed(velocity, ballVelocity, collision.Normal, 0.0f, 0.0f));
            ImpactEffects.CarHitBall(GameObject.EntityId, other.EntityId, _car.Team, collision.Point, collision.Normal, speed);
        }
        else
        {
            var speed = ImpactEffects.ClosingSpeed(velocity, Vector3.Zero, collision.Normal, collision.Impulse, mass);
            ImpactEffects.CarHitArena(GameObject.EntityId, other.EntityId, collision.Point, collision.Normal, speed);
        }
    }

    private void OnDemolished(ArcadeCarController attacker)
    {
        SetFlame(false);
        SetTrail(false);
        CameraShake.Add(_lastDrivenPosition, 0.8f, 30.0f);
        if (_demolitionBurst is null) return;
        _demolitionBurst.StartColor = _flameColour;
        _demolitionBurst.Emit(_lastDrivenPosition, 90);
    }
}
