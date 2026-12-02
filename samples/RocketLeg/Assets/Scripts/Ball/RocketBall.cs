using System;
using System.Numerics;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts;

/// <summary>
/// The match ball: lively, bounded and recoverable. Car touches get an extra
/// "hit assist" impulse on top of the rigid-body response, so a hit's power
/// depends on how fast the car was closing rather than on the mass ratio, and
/// the last toucher is tracked for goal credit.
/// <para>
/// On a network client the ball is a replica (<see cref="EnterReplicaMode"/>):
/// kinematic, moved from outside, with the server's velocity in
/// <see cref="Velocity"/>.
/// </para>
/// </summary>
public sealed class RocketBall : ScriptBehaviour
{
    [SerializedField] private float maximumSpeed = 65.0f;
    [SerializedField] private float maximumAngularSpeed = 9.0f;
    [SerializedField] private float lostBallHeight = -5.0f;
    // Extra ball speed per unit of closing speed, so a 20 m/s hit adds 20 * hitAssist.
    [SerializedField] private float hitAssist = 0.45f;
    // The assist leans the push this much towards the car's travel direction,
    // so hits go where the car is heading instead of along the contact normal.
    [SerializedField] private float hitAimBlend = 0.35f;
    // Vertical share of the assist is scaled by this, keeping ground hits low.
    [SerializedField] private float hitVerticalScale = 0.6f;
    [SerializedField] private float minimumHitSpeed = 2.0f;
    [SerializedField] private float touchCooldown = 0.1f;

    private RigidbodyComponent? _body;
    private Vector3 _spawnPosition;
    private Vector3 _lastVelocity;
    private float _touchCooldownTimer;
    private float _colliderRadius = 0.5f;

    public Vector3 Position => GameObject.WorldPosition;
    public float Radius => MathF.Abs(GameObject.Scale.X) * _colliderRadius;
    public Vector3 Velocity => IsReplica ? _replicaVelocity : _body?.Velocity ?? Vector3.Zero;
    /// <summary>Velocity at the start of the last fixed step, before that step's contacts changed it.</summary>
    public Vector3 PreContactVelocity => _lastVelocity;
    public ArcadeCarController? LastTouch { get; private set; }
    public bool IsFrozen => _body is null || _body.IsKinematic;
    /// <summary>True on a network client: the server simulates the ball and this copy only mirrors it.</summary>
    public bool IsReplica { get; private set; }

    /// <summary>True while a goal replay poses the ball (<see cref="BeginPuppet"/>): it neither simulates nor collides.</summary>
    public bool IsPuppet { get; private set; }

    private bool _puppetKinematic;
    private bool _puppetCollider;

    private Vector3 _replicaVelocity;

    /// <summary>Raised for every car touch, with the closing speed of the hit.</summary>
    public event Action<ArcadeCarController, float>? Touched;

    /// <summary>
    /// Raised at the start of every simulated fixed step (not replayed ones) while the ball is live, so rollback
    /// prediction can record its state.
    /// </summary>
    public event Action? FixedStepStarting;

    private bool _replaying;

    public override void OnCreate()
    {
        _spawnPosition = GameObject.WorldPosition;
        _body = GameObject.GetComponent<RigidbodyComponent>();
        if (_body is null)
        {
            Debug.LogError("RocketBall needs a RigidbodyComponent.");
            return;
        }

        // Mass, drag, bounce and the sphere collider are authored on the
        // components and used as they are; only the play state is set here.
        if (GameObject.GetComponent<ColliderComponent>() is { Shape: ColliderShape.Sphere } collider)
            _colliderRadius = MathF.Max(collider.Radius, 0.01f);
        _body.UseGravity = true;
        _body.IsKinematic = IsReplica;
        _body.FreezeRotation = false;
    }

    /// <summary>Stops simulating; the transform and <see cref="ApplyReplicatedVelocity"/> come from the server.</summary>
    public void EnterReplicaMode()
    {
        IsReplica = true;
        SetFrozen(true);
    }

    /// <summary>
    /// Leaves replica mode and simulates again (a predicting client taking the ball over when the server releases
    /// it). The transform should already be at the server's pose.
    /// </summary>
    public void ResumeSimulation(Vector3 velocity, Vector3 angularVelocity)
    {
        if (!IsReplica) return;
        IsReplica = false;
        _lastVelocity = velocity;
        _touchCooldownTimer = 0.0f;
        LastTouch = null;
        if (_body is null) return;
        _body.IsKinematic = false;
        _body.Velocity = velocity;
        _body.AngularVelocity = angularVelocity;
    }

    /// <summary>The ball's simulation state besides its rigid body, for rewinding to later.</summary>
    public BallSimulationState CaptureSimulation() => new(LastTouch, _lastVelocity, _touchCooldownTimer);

    /// <summary>Rewinds a simulating ball; the body moves at the next physics step.</summary>
    public void RestoreSimulation(in BallSimulationState state, Vector3 position, Quaternion rotation, Vector3 velocity,
                                  Vector3 angularVelocity)
    {
        if (IsReplica || _body is null) return;
        LastTouch = state.LastTouch;
        _lastVelocity = velocity;
        _touchCooldownTimer = state.TouchCooldown;
        GameObject.WorldPosition = position;
        GameObject.WorldRotationQuaternion = rotation;
        _body.Velocity = velocity;
        _body.AngularVelocity = angularVelocity;
    }

    /// <summary>Replays one fixed step; call inside <see cref="Physics.Resimulate"/>.</summary>
    public void ReplayFixedStep(float fixedDeltaTime)
    {
        if (IsReplica) return;
        _replaying = true;
        try
        {
            OnFixedUpdate(fixedDeltaTime);
        }
        finally
        {
            _replaying = false;
        }
    }

    /// <summary>
    /// Hands the ball to a goal replay: its body goes kinematic and its collider off while it is posed from outside.
    /// <see cref="EndPuppet"/> hands it back as it was.
    /// </summary>
    public void BeginPuppet()
    {
        if (IsPuppet) return;
        IsPuppet = true;
        if (_body is not null)
        {
            _puppetKinematic = _body.IsKinematic;
            _body.Velocity = Vector3.Zero;
            _body.AngularVelocity = Vector3.Zero;
            _body.IsKinematic = true;
        }
        if (GameObject.GetComponent<ColliderComponent>() is { } collider)
        {
            _puppetCollider = collider.Enabled;
            collider.Enabled = false;
        }
    }

    public void EndPuppet()
    {
        if (!IsPuppet) return;
        IsPuppet = false;
        if (_body is not null) _body.IsKinematic = _puppetKinematic || IsReplica;
        if (GameObject.GetComponent<ColliderComponent>() is { } collider) collider.Enabled = _puppetCollider;
    }

    public void ApplyReplicatedVelocity(Vector3 velocity)
    {
        if (IsReplica) _replicaVelocity = velocity;
    }

    public override void OnFixedUpdate(float fixedDeltaTime)
    {
        if (IsReplica || IsPuppet || _body is null || _body.IsKinematic) return;
        if (!_replaying) FixedStepStarting?.Invoke();
        _touchCooldownTimer = MathF.Max(0.0f, _touchCooldownTimer - fixedDeltaTime);

        // A very fast ball can slip through the thin stadium mesh; put it back.
        if (ArenaLayout.TryContain(GameObject.WorldPosition, Radius, out var inside, out var inward))
        {
            GameObject.WorldPosition = inside;
            var outward = Vector3.Dot(_body.Velocity, inward);
            if (outward < 0.0f) _body.Velocity -= inward * outward;
        }

        _body.AddForce(-Vector3.UnitY * (Gravity.Extra * _body.Mass));
        _lastVelocity = ClampMagnitude(_body.Velocity, maximumSpeed);
        _body.Velocity = _lastVelocity;
        _body.AngularVelocity = ClampMagnitude(_body.AngularVelocity, maximumAngularSpeed);

        if (GameObject.WorldPosition.Y < lostBallHeight)
        {
            ResetBall();
        }
    }

    /// <summary>Dust and sparks where the ball bounces off the arena (cars report their own touches).</summary>
    public override void OnCollisionEnter(Collision collision)
    {
        base.OnCollisionEnter(collision);
        var other = collision.Other;
        if (other.HasTag("car") || other.HasTag("ball")) return;
        var velocity = IsPuppet ? _body?.Velocity ?? Vector3.Zero : _lastVelocity;
        var speed = ImpactEffects.ClosingSpeed(velocity, Vector3.Zero, collision.Normal, collision.Impulse, _body?.Mass ?? 0.0f);
        ImpactEffects.BallHitArena(GameObject.EntityId, other.EntityId, collision.Point, collision.Normal, speed);
    }

    public override void OnCollisionEnter(GameObject other)
    {
        if (IsReplica || IsPuppet || _body is null || _body.IsKinematic || !other.HasTag("car")) return;
        var car = other.GetComponent<ArcadeCarController>();
        if (car is null || car.IsDemolished) return;

        var contactDirection = SafeDirection(GameObject.WorldPosition - other.WorldPosition, other.Forward);
        var carVelocity = car.PreContactVelocity;
        var closingSpeed = Vector3.Dot(carVelocity - _lastVelocity, contactDirection);
        var sameCarTouch = LastTouch is not null && LastTouch.EntityId == car.EntityId && _touchCooldownTimer > 0.0f;
        LastTouch = car;
        _touchCooldownTimer = touchCooldown;
        if (sameCarTouch) return;
        Touched?.Invoke(car, MathF.Max(closingSpeed, 0.0f));
        if (closingSpeed < minimumHitSpeed) return;

        var aim = SafeDirection(contactDirection * (1.0f - hitAimBlend) +
                                SafeDirection(carVelocity, contactDirection) * hitAimBlend, contactDirection);
        aim.Y *= hitVerticalScale;
        aim = SafeDirection(aim, contactDirection);
        _body.AddImpulse(aim * (closingSpeed * hitAssist * _body.Mass));
    }

    public void ResetBall() => ResetBall(_spawnPosition);

    public void ResetBall(Vector3 worldPosition)
    {
        GameObject.WorldPosition = worldPosition;
        GameObject.WorldRotation = Vector3.Zero;
        LastTouch = null;
        _lastVelocity = Vector3.Zero;
        if (_body is not null)
        {
            _body.Velocity = Vector3.Zero;
            _body.AngularVelocity = Vector3.Zero;
        }
    }

    public void SetFrozen(bool frozen)
    {
        if (_body is null) return;
        frozen |= IsReplica || IsPuppet;
        _body.Velocity = Vector3.Zero;
        _body.AngularVelocity = Vector3.Zero;
        _body.IsKinematic = frozen;
    }

    private static Vector3 SafeDirection(Vector3 value, Vector3 fallback) =>
        value.LengthSquared() > 0.0001f ? Vector3.Normalize(value) : fallback;

    private static Vector3 ClampMagnitude(Vector3 value, float maximumLength)
    {
        var lengthSquared = value.LengthSquared();
        if (lengthSquared <= maximumLength * maximumLength) return value;
        return Vector3.Normalize(value) * maximumLength;
    }
}

/// <summary>A <see cref="RocketBall"/>'s state besides its rigid body: who touched it last and its touch cooldown.</summary>
public readonly record struct BallSimulationState(ArcadeCarController? LastTouch, Vector3 LastVelocity, float TouchCooldown);
