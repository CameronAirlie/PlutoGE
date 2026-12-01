using System;
using System.Numerics;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts;

/// <summary>
/// Physics-backed arcade car controller. It drives from whatever
/// <see cref="InputSource"/> the session assigns (a local player's keyboard or
/// gamepad, a remote player, or nothing for an open slot). The car's team comes
/// from its "blue"/"orange" scene tag. Presentation lives in
/// <see cref="CarVisuals"/>, which reads the state exposed here.
/// <para>
/// On a network client the car is a replica (<see cref="EnterReplicaMode"/>):
/// it stops simulating, its body turns kinematic, and the server's state arrives
/// through <see cref="ApplyStatus"/> while the transform is set from outside.
/// </para>
/// </summary>
public sealed class ArcadeCarController : ScriptBehaviour
{
    public const int WheelCount = 4;

    [SerializedField] private int playerNumber  = 1;
    // Rocket League hitbox type; it replaces the authored collider box when the car is created (CarHitboxes).
    [SerializedField] private CarHitbox hitbox = CarHitbox.Octane;
    public CarHitbox Hitbox => hitbox;
    // Handling follows Rocket League (RocketSim's constants and RLBot's measurements), with distances scaled by this
    // car's top boost speed against RL's: 2300 uu/s -> 36 m/s, so 1 uu = 1.565 cm and RL's gravity is 10.2 m/s².
    // Throttle acceleration at rest; it falls linearly to a tenth just short of maximumSpeed (RL's 1600 uu/s²).
    [SerializedField] private float acceleration  = 25.0f;
    // Throttle against the direction of travel brakes at this, whatever the deflection (RL's 3500 uu/s²).
    [SerializedField] private float brakeAcceleration = 54.8f;
    // Constant slowdown in m/s² with no throttle (RL's 525 uu/s²).
    [SerializedField] private float coastDeceleration = 8.2f;
    [SerializedField] private float boostCapacity = 100.0f;
    [SerializedField] private float boostConsumption = 25.0f;
    public float BoostAmount { get; private set; } = 100.0f;
    public float BoostFraction => BoostAmount / MathF.Max(boostCapacity, 1.0f);
    public bool IsBoosting { get; private set; }
    public bool IsFrozen => IsReplica ? _replicaStatus.Has(CarStatusFlags.Frozen) : _body is null || _body.IsKinematic;

    public bool CollectBoost(float amount)
    {
        if (IsFrozen || BoostAmount >= MathF.Max(boostCapacity, 1.0f)) return false;
        BoostAmount = Math.Clamp(BoostAmount + MathF.Max(amount, 0.0f), 0.0f, MathF.Max(boostCapacity, 1.0f));
        return true;
    }

    // Boost counts as full throttle and adds this on the ground (RL's 991.7 uu/s²), airBoostAcceleration in the air.
    [SerializedField] private float boostAcceleration  = 15.5f;
    [SerializedField] private float airBoostAcceleration = 16.6f;
    // maximumSpeed is the unboosted drive limit. maximumBoostSpeed is also the
    // hard cap for total linear velocity from boost, impacts, and falling.
    [SerializedField] private float maximumSpeed  = 22.07f;
    [SerializedField] private float maximumBoostSpeed  = 36.0f;
    // Cap on air-control spin; flips may briefly exceed it.
    [SerializedField] private float maximumAngularSpeed  = 5.5f;
    // Side-slip removed per second at each tyre; powerslide scales it down.
    [SerializedField] private float lateralGrip  = 32.0f;
    // Most side force the tyres can supply, in m/s² (enough to hold a top-speed turn).
    [SerializedField] private float maximumGripAcceleration = 120.0f;
    // Turning curvature (1/turning radius) when stopped and at top boost speed; between them it follows RL's curve
    // (CarHandling.Curvature): a turn of about 3.6 m at 8 m/s and 12 m at top drive speed.
    [SerializedField] private float lowSpeedCurvature = 0.441f;
    [SerializedField] private float highSpeedCurvature = 0.0562f;
    // Extra scale on RL's powerslide steering (CarHandling.PowerslideTurnScale); 1 is RL's.
    [SerializedField] private float powerslideTurnBoost = 1.0f;
    // The powerslide's grip loss builds and fades at these rates per second (RL's 5 and 2).
    [SerializedField] private float handbrakeRiseRate = 5.0f;
    [SerializedField] private float handbrakeFallRate = 2.0f;
    // How quickly yaw follows the steering target, in 1/s.
    [SerializedField] private float steeringResponse = 14.0f;
    // Stick response curve for steering and air control (0 linear, 1 cubic). RL is linear.
    [SerializedField] private float steeringExpo = 0.0f;
    [SerializedField] private float airInputExpo = 0.0f;
    // Ground steering builds at steerRiseRate and unwinds at steerReturnRate (full lock per second); 0 is instant,
    // as in RL, where only the tyres' yaw response (steeringResponse) smooths the turn in.
    [SerializedField] private float steerRiseRate = 0.0f;
    [SerializedField] private float steerReturnRate = 0.0f;
    // Visual front-wheel angle only; turning comes from the curvature above.
    [SerializedField] private float maximumSteerAngle = 32.0f;
    [SerializedField] private float powerslideFrontGrip = 0.45f;
    [SerializedField] private float powerslideRearGrip = 0.08f;
    // Dodges follow Rocket League's (as reproduced by RocketSim, which these values come from). Times and spin
    // rates are RL's; speeds are scaled by this car's top boost speed against RL's 23 m/s (500 uu/s -> 7.8 m/s).
    // The second jump or dodge must come within flipWindow of the end of a surface jump; a car that left the
    // surface without jumping keeps it until it lands.
    [SerializedField] private float flipWindow = 1.25f;
    // Dodge speed along the stick direction, flattened onto the ground plane.
    [SerializedField] private float dodgeImpulse = 7.8f;
    // At top speed, side dodges are this much stronger, and dodges against the car's motion this much.
    [SerializedField] private float dodgeSideMaxSpeedScale = 1.9f;
    [SerializedField] private float dodgeBackwardMaxSpeedScale = 2.5f;
    // Backward dodges are always this much stronger, and a car slower than dodgeBackwardSpeedThreshold judges
    // "backward" by the stick alone.
    [SerializedField] private float dodgeBackwardScale = 16.0f / 15.0f;
    [SerializedField] private float dodgeBackwardSpeedThreshold = 1.6f;
    // The dodge drives its spin (rad/s², capped by maximumAngularSpeed) for flipTorqueTime. Pitch held against
    // a forward or backward dodge removes that share of its pitch spin and hands back air control: a flip cancel.
    [SerializedField] private float flipPitchTorque = 224.0f;
    [SerializedField] private float flipRollTorque = 260.0f;
    [SerializedField] private float flipTorqueTime = 0.65f;
    // Pitch input does nothing during the dodge and for this long after it. From the dodge until landing, a
    // released pitch stick damps at flipPitchDamping (RL's air pitch damping) instead of airPitchDamping, so the
    // dodge winds down as in RL and lands on the wheels.
    [SerializedField] private float flipPitchLockExtraTime = 0.3f;
    [SerializedField] private float flipPitchDamping = 2.88f;
    // Vertical speed is damped by flipZDamping per 1/120 s from flipZDampStart to flipZDampEnd into the dodge, and
    // after that while falling until the dodge ends: a dodge kills the jump's rise and hangs before it falls.
    [SerializedField] private float flipZDamping = 0.35f;
    [SerializedField] private float flipZDampStart = 0.15f;
    [SerializedField] private float flipZDampEnd = 0.21f;
    // Jumping while resting on the roof or a side rolls the car back onto its wheels.
    [SerializedField] private float rightingImpulse = 3.5f;
    [SerializedField] private float rightingSpinRate = 9.0f;
    [SerializedField] private float rightingDuration = 0.8f;
    // Lying still off the wheels this long rights the car without any input.
    [SerializedField] private float autoRightDelay = 1.0f;
    // Standing on its nose or tail (forward this close to vertical), the car tips over after this long.
    private const float OnEndForwardY = 0.8f;
    private const float OnEndRightDelay = 0.25f;
    // A second jump is a dodge when |yaw| + |pitch| + |roll| on the stick reaches this; otherwise a double jump.
    // A dodge whose yaw and roll cancel out (with no pitch) has no direction: a stall, which spends the dodge
    // without spinning or pushing the car.
    [SerializedField] private float flipDeadZone = 0.5f;
    // RL's air control: torque (130, 95, 400) and damping (30, 20, 50) for pitch, yaw and roll, times its torque
    // scale (0.0959), in rad/s² and 1/s. Pitch and yaw damp only when released, so the car keeps turning while held
    // and drifts to a stop afterwards; roll always damps.
    [SerializedField] private float airPitchAcceleration = 12.46f;
    [SerializedField] private float airYawAcceleration = 9.11f;
    [SerializedField] private float airRollAcceleration = 38.34f;
    [SerializedField] private float airPitchDamping = 2.88f;
    [SerializedField] private float airYawDamping = 1.92f;
    [SerializedField] private float airRollDamping = 4.79f;
    public bool FlipAvailable => _airJumpAvailable && _flipTimeRemaining > 0.0f;
    public float FlipTimeRemaining => FlipAvailable ? _flipTimeRemaining : 0.0f;
    /// <summary>The dodge is still driving its spin (the first <c>flipTorqueTime</c> after it).</summary>
    public bool IsFlipping => _flipElapsed >= 0.0f && _flipElapsed < MathF.Max(flipTorqueTime, 0.0f);
    private bool HasFlipped => _flipElapsed >= 0.0f;
    public bool IsPowersliding => Grounded && _powerslide;
    public int ResetWheelContacts { get; private set; }
    // Distances are relative to chassis height, so resized sample cars keep
    // their wheel clearance. Springs provide support, the body handles impacts.
    [SerializedField] private float suspensionRestLength = 0.85f;
    [SerializedField] private float suspensionTravel = 0.55f;
    [SerializedField] private float suspensionStiffness = 180.0f;
    [SerializedField] private float suspensionDamping = 18.0f;
    [SerializedField] private float surfaceAlignment = 60.0f;
    [SerializedField] private float surfaceDamping = 8.0f;
    [SerializedField] private float wallAdhesion = 12.0f;
    public bool Grounded { get; private set; }
    public Vector3 SurfaceNormal { get; private set; } = Vector3.UnitY;
    [SerializedField] private float controlLeverArm  = 1.35000002f;
    // A jump (and a double jump) is RL's 291.7 uu/s impulse.
    [SerializedField] private float jumpImpulse  = 4.57f;
    // Holding jump after a surface jump keeps pushing for a short time, so a tap is a hop and a held press reaches
    // noticeably higher (RL's 1458 uu/s² for up to 0.2 s). Every jump pushes for at least jumpMinHoldTime, at
    // jumpPreMinScale of the force until then, as in RL.
    [SerializedField] private float jumpHoldAcceleration = 22.8f;
    [SerializedField] private float jumpHoldDuration = 0.2f;
    [SerializedField] private float jumpMinHoldTime = 0.025f;
    [SerializedField] private float jumpPreMinScale = 0.62f;
    [SerializedField] private float jumpBufferDuration = 0.16f;
    // Throttle still nudges the car along its nose while airborne (RL's 66.7 uu/s²).
    [SerializedField] private float airThrottleAcceleration = 1.04f;
    // Supersonic is entered at supersonicSpeed and kept until the car slows
    // below supersonicSpeed - supersonicHysteresis (RL's 2200 and 2100 uu/s).
    [SerializedField] private float supersonicSpeed = 34.4f;
    [SerializedField] private float supersonicHysteresis = 1.56f;
    // A supersonic nose hit closing faster than this demolishes an opponent.
    [SerializedField] private float demolitionClosingSpeed = 15.0f;
    // A nose-first hit closing faster than bumpMinimumSpeed (short of a demolition) bumps the other car: it gets
    // bumpStrength of the closing speed as extra speed, away from the hitter and lifted by bumpLift.
    [SerializedField] private float bumpMinimumSpeed = 6.0f;
    [SerializedField] private float bumpStrength = 0.45f;
    [SerializedField] private float bumpLift = 0.4f;
    [SerializedField] private float respawnDelay = 3.0f;
    [SerializedField] private float respawnHeight  = -4.0f;

    public int PlayerNumber => Math.Max(playerNumber, 1);
    public Vector3 Position => GameObject.WorldPosition;
    public Team Team { get; private set; } = Team.Blue;
    public bool IsSupersonic { get; private set; }
    public bool IsDemolished { get; private set; }
    public float RespawnTimeRemaining => IsDemolished ? _respawnTimer : 0.0f;
    /// <summary>Front-wheel steering angle in radians (positive steers right).</summary>
    public float SteerAngle => _steerAngle;
    public float Throttle => _throttle;
    /// <summary>Current linear velocity (the server's, on a replica).</summary>
    public Vector3 Velocity => IsReplica ? _replicaStatus.Velocity : _body?.Velocity ?? Vector3.Zero;
    /// <summary>Velocity at the end of the last fixed step, before contact resolution changed it.</summary>
    public Vector3 PreContactVelocity => _lastVelocity;
    /// <summary>Where a demolished car returns. The match moves it to the team's half.</summary>
    public Vector3 RespawnPosition { get; set; }
    public Vector3 RespawnRotation { get; set; }

    /// <summary>Raised on the victim; the argument is the car that demolished it.</summary>
    public event Action<ArcadeCarController>? Demolished;
    public event Action? Respawned;

    /// <summary>Where this car's driving input comes from. Unassigned cars sit idle.</summary>
    public ICarInputSource InputSource
    {
        get => _inputSource;
        set
        {
            _inputSource = value ?? NeutralCarInput.Instance;
            // Adopt the new source's press count on the next read instead of treating it as a press.
            _resyncJumpPresses = true;
        }
    }

    /// <summary>True on a network client: the server simulates this car and this copy only mirrors it.</summary>
    public bool IsReplica { get; private set; }

    /// <summary>
    /// True while a goal replay poses this car (<see cref="BeginPuppet"/>): it stops simulating, does not collide,
    /// and presentation shows the recorded state instead of its own.
    /// </summary>
    public bool IsPuppet { get; private set; }

    /// <summary>
    /// What presentation (wheels, flames, wreck) shows for this car now: the recorded state while a replay poses it,
    /// the server's on a replica, its own otherwise.
    /// </summary>
    public CarStatus PresentedStatus => IsPuppet ? _puppetStatus
        : IsReplica ? _replicaStatus with { Flags = IsDemolished ? _replicaStatus.Flags | CarStatusFlags.Demolished : _replicaStatus.Flags & ~CarStatusFlags.Demolished }
        : CaptureStatus();

    /// <summary>
    /// The car's presentation jumped to a different source (a replay began or ended): presentation should take the
    /// new state as it is, not animate the change (a wreck appearing is not a fresh demolition).
    /// </summary>
    public event Action? PresentationReset;

    /// <summary>
    /// Whether this car's supersonic hits demolish others here. Only where the match is decided: a client
    /// predicting its own car leaves demolitions to the server.
    /// </summary>
    public bool CanDemolish { get; set; } = true;

    public Vector3 AngularVelocity => _body?.AngularVelocity ?? Vector3.Zero;

    /// <summary>
    /// Raised at the start of every simulated fixed step (not replayed ones) with the input that step uses, before
    /// any of its logic runs, so rollback prediction can record the car's state and input for replay.
    /// </summary>
    public event Action<CarStepInput>? FixedStepStarting;

    private RigidbodyComponent? _body;
    private Vector3 _spawnPosition;
    private Vector3 _spawnRotation;
    private float _throttle;
    private float _steering;
    // Shaped and rate-limited steering actually applied to the tyres.
    private float _groundSteer;
    private float _pitch;
    private float _roll;
    private bool _freeAirRoll;
    private bool _powerslide;
    // How far the powerslide has taken hold, 0 to 1 (see handbrakeRiseRate).
    private float _handbrake;
    private float _steerAngle;
    // The stick (yaw, pitch, roll) when jump was pressed: a dodge's direction, or a double jump.
    private Vector3 _queuedDodgeStick;
    private bool _airJumpAvailable = true;
    // Counts down only after a surface jump has ended (see flipWindow).
    private float _flipTimeRemaining = 1.25f;
    // Time since the dodge, kept counting after its spin ends for the pitch lock; -1 when the car has not dodged.
    private float _flipElapsed = -1.0f;
    private bool _hasJumped;
    // Dodge spin as (right, forward) weights in the car's own axes.
    private Vector2 _flipSpin;
    private float _rightingTimer;
    private float _restingTimer;
    // Collider box size in chassis-scale units; replaced by the authored size in OnCreate.
    private Vector3 _colliderSize = new(0.92f, 0.75f, 0.88f);
    private bool _boosting;
    private bool _jumpHeld;
    private bool _jumpQueued;
    private bool _jumpAvailable;
    private float _jumpBufferTimer;
    private float _groundedGraceTimer;
    private float _jumpDetachTimer;
    private float _jumpHoldTimer;
    private Vector3 _jumpHoldNormal = Vector3.UnitY;
    private float _respawnTimer;
    private bool _frozen;
    private Vector3 _lastVelocity;
    private readonly RaycastHit[] _wheelHits = new RaycastHit[WheelCount];
    private readonly Vector3[] _wheelMounts = new Vector3[WheelCount];
    private readonly bool[] _wheelTouching = new bool[WheelCount];
    private int _wheelCount;
    private Vector3 _previousSurfaceNormal = Vector3.UnitY;
    private bool _hadSurface;
    private Vector3 _surfaceAngularVelocity;
    private ICarInputSource _inputSource = NeutralCarInput.Instance;
    private bool _resyncJumpPresses = true;
    private byte _lastJumpPresses;
    private CarStatus _replicaStatus;
    private bool _jumpPressedSinceStep;
    private bool _replaying;
    private CarStatus _puppetStatus;
    private bool _puppetKinematic;
    private bool _puppetCollider;

    public override void OnCreate()
    {
        BoostAmount = MathF.Max(boostCapacity, 1.0f);
        _flipTimeRemaining = MathF.Max(flipWindow, 0.0f);
        Team = GameObject.HasTag(Team.Orange.Tag()) ? Team.Orange : Team.Blue;
        _spawnPosition = GameObject.WorldPosition;
        _spawnRotation = GameObject.WorldRotation;
        RespawnPosition = _spawnPosition;
        RespawnRotation = _spawnRotation;
        _body = GameObject.GetComponent<RigidbodyComponent>();
        if (_body is null)
        {
            Debug.LogError($"{GameObject.Name} needs a RigidbodyComponent.");
            return;
        }

        // Mass, drag and friction are authored on the components and used as
        // they are (RL's 180 kg car against a 30 kg ball). The handling assumes
        // zero angular drag (air control damps rotation itself) and low chassis
        // friction (grip comes from the tyre model, and the belly must slide
        // over mesh seams).
        if (_body.AngularDrag > 0.0f || _body.Friction > 0.2f)
            Debug.LogWarning($"{GameObject.Name}: the car handling expects Angular Drag 0 and Friction at most 0.2 " +
                             $"(found {_body.AngularDrag} and {_body.Friction}).");
        // The collider box comes from the hitbox type. Its size (in chassis-scale
        // units) also sets the inertia used to turn alignment into torque.
        if (GameObject.GetComponent<ColliderComponent>() is { Shape: ColliderShape.Box } collider)
        {
            (collider.Center, collider.Size) = CarHitboxes.Collider(hitbox, GameObject.Scale);
            _colliderSize = Vector3.Max(Vector3.Abs(collider.Size), new Vector3(0.01f));
            // The wheels cast from the chassis origin. A box that does not reach below it lets a hard landing settle
            // the origin under the floor, where the wheels find no ground and hang through it.
            var bottom = collider.Center.Y - 0.5f * _colliderSize.Y;
            var top = collider.Center.Y + 0.5f * _colliderSize.Y;
            if (bottom >= 0.0f || top <= 0.0f)
                Debug.LogWarning($"{GameObject.Name}: the chassis collider (centre {collider.Center}, size {collider.Size}) " +
                                 "must enclose the entity origin, where the wheel rays start.");
        }
        _body.UseGravity = true;
        _body.IsKinematic = IsReplica;
        _body.FreezeRotation = false;
    }

    public override void OnUpdate(float deltaTime)
    {
        if (IsReplica || IsPuppet) return;
        // Read every frame, even while wrecked, so presses made during the
        // respawn wait are spent rather than jumping the moment it returns.
        var input = _inputSource.Read();
        if (_resyncJumpPresses)
        {
            _lastJumpPresses = input.JumpPresses;
            _resyncJumpPresses = false;
        }
        var jumpPressed = input.JumpPresses != _lastJumpPresses;
        _lastJumpPresses = input.JumpPresses;

        if (IsDemolished)
        {
            _respawnTimer -= deltaTime;
            if (_respawnTimer <= 0.0f) Respawn();
            return;
        }

        input = input.Sanitized();
        _throttle = input.Throttle;
        _steering = input.Steer;
        _pitch = input.Pitch;
        _roll = input.Roll;
        _freeAirRoll = input.Has(CarButtons.FreeAirRoll);
        _powerslide = input.Has(CarButtons.Powerslide);
        _boosting = input.Has(CarButtons.Boost);
        if (jumpPressed)
        {
            // Stick X is yaw, or roll with free air roll held; the roll buttons add roll.
            _queuedDodgeStick = new Vector3(_freeAirRoll ? 0.0f : _steering, _pitch,
                                            Math.Clamp(_roll + (_freeAirRoll ? _steering : 0.0f), -1.0f, 1.0f));
            _jumpQueued = true;
            _jumpBufferTimer = MathF.Max(jumpBufferDuration, 0.0f);
            _jumpPressedSinceStep = true;
        }
        _jumpHeld = input.Has(CarButtons.Jump);

        if (GameObject.WorldPosition.Y < respawnHeight)
        {
            ResetCar();
        }
    }

    public override void OnFixedUpdate(float fixedDeltaTime)
    {
        if (IsReplica || IsPuppet) return;
        if (!_replaying)
        {
            FixedStepStarting?.Invoke(new CarStepInput(_throttle, _steering, _pitch, _roll, _freeAirRoll, _powerslide, _boosting,
                                                       _jumpHeld, _jumpPressedSinceStep, _queuedDodgeStick));
            _jumpPressedSinceStep = false;
        }
        IsBoosting = false;
        if (fixedDeltaTime <= 0.0f) return;
        if (_body is null || _body.IsKinematic)
        {
            Grounded = false;
            _hadSurface = false;
            _jumpQueued = false;
            _jumpBufferTimer = 0.0f;
            return;
        }

        if (_jumpQueued)
        {
            _jumpBufferTimer = MathF.Max(0.0f, _jumpBufferTimer - fixedDeltaTime);
            if (_jumpBufferTimer <= 0.0f) _jumpQueued = false;
        }

        // The engine ignores continuous forces on a body Bullet has put to sleep (a car parked for a couple of
        // seconds), and only an impulse wakes it. Any driving input wakes the car before its forces are applied.
        if (MathF.Abs(_throttle) > 0.01f || MathF.Abs(_steering) > 0.01f || MathF.Abs(_pitch) > 0.01f ||
            MathF.Abs(_roll) > 0.01f || _boosting || _powerslide)
            _body.AddImpulse(Vector3.Zero);
        KeepInsideArena();
        _body.AddForce(-Vector3.UnitY * (Gravity.Extra * _body.Mass));
        var velocity = _body.Velocity;
        var forward = SafeDirection(GameObject.Forward, -Vector3.UnitZ);
        var right = SafeDirection(GameObject.Right, Vector3.UnitX);
        var up = SafeDirection(Vector3.Cross(right, forward), Vector3.UnitY);
        _jumpDetachTimer = MathF.Max(0.0f, _jumpDetachTimer - fixedDeltaTime);
        QueryWheels(up, right, forward, fixedDeltaTime);
        var grounded = Grounded;

        // Recharge only from three close wheel contacts, never a belly hit or
        // long suspension probe. Ball contacts count without becoming tyre grip.
        if (ResetWheelContacts >= 3)
        {
            _jumpAvailable = true;
            _airJumpAvailable = true;
            _flipTimeRemaining = MathF.Max(flipWindow, 0.0f);
            _flipElapsed = -1.0f;
            _hasJumped = false;
            _rightingTimer = 0.0f;
        }
        else if (_hasJumped && _jumpHoldTimer <= 0.0f)
        {
            // The window runs from the end of a surface jump; leaving a surface any other way keeps the dodge.
            _flipTimeRemaining = MathF.Max(0.0f, _flipTimeRemaining - fixedDeltaTime);
        }
        _restingTimer = !grounded && _rightingTimer <= 0.0f && IsRestingOffWheels(up, forward, velocity)
            ? _restingTimer + fixedDeltaTime : 0.0f;
        // A car cannot balance on its nose or tail (a dodge can land it there): it tips over almost at once.
        var onEnd = MathF.Abs(forward.Y) > OnEndForwardY;
        if (grounded) _groundedGraceTimer = 0.12f;
        else
        {
            _groundedGraceTimer = MathF.Max(0.0f, _groundedGraceTimer - fixedDeltaTime);
            if (_groundedGraceTimer <= 0.0f) _jumpAvailable = false;
        }

        if (_jumpQueued && _jumpAvailable && (grounded || _groundedGraceTimer > 0.0f))
        {
            // Jump away from the contacted surface, including walls. The
            // detachment timer prevents springs from recapturing that jump.
            _body.AddImpulse(Vector3.Zero);
            var jumpNormal = grounded ? SurfaceNormal : up;
            _body.AddImpulse(jumpNormal * jumpImpulse * _body.Mass);
            // AddImpulse is applied to the native body immediately, while the
            // managed velocity property is synchronized after this callback.
            // Keep our local velocity in step with the known impulse so the
            // speed cap below cannot restore the pre-jump velocity.
            velocity += jumpNormal * jumpImpulse;
            _jumpHoldTimer = MathF.Max(jumpHoldDuration, 0.0f);
            _jumpHoldNormal = jumpNormal;
            _flipTimeRemaining = MathF.Max(flipWindow, 0.0f);
            _hasJumped = true;
            _jumpQueued = false;
            _jumpAvailable = false;
            _jumpBufferTimer = 0.0f;
            _groundedGraceTimer = 0.0f;
            grounded = false;
            Grounded = false;
            _hadSurface = false;
            _jumpDetachTimer = 0.20f;
        }
        else if (!grounded && _rightingTimer <= 0.0f &&
                 (onEnd ? _restingTimer >= OnEndRightDelay : _jumpQueued || _restingTimer >= autoRightDelay) &&
                 IsRestingOffWheels(up, forward, velocity))
        {
            // Stuck on the roof or a side: jump (or wait a moment) to hop and
            // roll back onto the wheels.
            var hop = Vector3.UnitY * rightingImpulse;
            _body.AddImpulse(hop * _body.Mass);
            velocity += hop;
            _rightingTimer = MathF.Max(rightingDuration, 0.05f);
            _restingTimer = 0.0f;
            _jumpQueued = false;
            _jumpBufferTimer = 0.0f;
        }
        else if (_jumpQueued && !grounded && FlipAvailable && !IsFlipping)
        {
            var stick = _queuedDodgeStick;
            var impulse = up * jumpImpulse;
            if (MathF.Abs(stick.X) + MathF.Abs(stick.Y) + MathF.Abs(stick.Z) >= flipDeadZone)
            {
                // Dodges push along the heading flattened onto the ground, so a
                // nose-up car still dodges forwards rather than into the sky.
                var direction = CarHandling.DodgeDirection(stick.X, stick.Y, stick.Z);
                var flatForward = SafeDirection(Flatten(forward), Flatten(-up));
                var flatRight = Vector3.Cross(flatForward, Vector3.UnitY);
                var push = CarHandling.DodgeImpulse(direction, Vector3.Dot(velocity, forward), maximumBoostSpeed,
                    new DodgeTuning(dodgeImpulse, dodgeSideMaxSpeedScale, dodgeBackwardMaxSpeedScale,
                                    dodgeBackwardScale, dodgeBackwardSpeedThreshold));
                impulse = flatForward * push.Y + flatRight * push.X;
                _flipSpin = CarHandling.DodgeSpin(direction);
                _flipElapsed = 0.0f;
            }
            _body.AddImpulse(impulse * _body.Mass);
            velocity += impulse;
            _jumpHoldTimer = 0.0f;
            _airJumpAvailable = false;
            _jumpAvailable = false;
            _jumpQueued = false;
            _jumpBufferTimer = 0.0f;
            _groundedGraceTimer = 0.0f;
            _jumpDetachTimer = 0.20f;
        }

        if (_jumpHoldTimer > 0.0f)
        {
            // Releasing jump ends the extra push after its minimum time; it cannot be resumed.
            var jumpTime = MathF.Max(jumpHoldDuration, 0.0f) - _jumpHoldTimer;
            var beforeMinimum = jumpTime < jumpMinHoldTime;
            var pushing = _jumpHeld || beforeMinimum;
            if (pushing && !IsFlipping)
                _body.AddForce(_jumpHoldNormal * (jumpHoldAcceleration * (beforeMinimum ? jumpPreMinScale : 1.0f) * _body.Mass));
            _jumpHoldTimer = pushing ? MathF.Max(0.0f, _jumpHoldTimer - fixedDeltaTime) : 0.0f;
        }
        _handbrake = CarHandling.Handbrake(_handbrake, _powerslide, handbrakeRiseRate, handbrakeFallRate, fixedDeltaTime);

        UpdateFlipTime(ref velocity, fixedDeltaTime);
        if (IsFlipping) grounded = Grounded = false;
        _groundSteer = CarHandling.SlewSteering(_groundSteer, CarHandling.ShapeInput(_steering, steeringExpo),
                                                steerRiseRate, steerReturnRate, fixedDeltaTime);
        var steerLimit = maximumSteerAngle * MathF.PI / 180.0f *
            (1.0f - 0.55f * Math.Clamp(velocity.Length() / MathF.Max(maximumBoostSpeed, 1.0f), 0.0f, 1.0f));
        _steerAngle += (_groundSteer * steerLimit - _steerAngle) * (1.0f - MathF.Exp(-steeringResponse * fixedDeltaTime));

        if (grounded)
        {
            ApplySuspension(forward, velocity);
            var normal = SurfaceNormal;
            ApplyTyres(forward, right, velocity);
            ApplySteering(normal, forward, velocity, fixedDeltaTime);
            var yaw = Vector3.Dot(_body.AngularVelocity, normal);
            var tiltVelocity = _body.AngularVelocity - normal * yaw;
            var alignmentAcceleration = Vector3.Cross(up, normal) * surfaceAlignment +
                (_surfaceAngularVelocity - tiltVelocity) * surfaceDamping;
            // Surface alignment supplies pitch/roll only; yaw is set by ApplySteering.
            ApplyAngularAcceleration(alignmentAcceleration, right, up, forward);
        }
        else if (_rightingTimer > 0.0f && !IsFlipping)
        {
            UpdateRighting(up, forward, fixedDeltaTime);
        }
        else
        {
            UpdateAirRotation(right, up, forward, fixedDeltaTime);
            if (MathF.Abs(_throttle) > 0.01f && Vector3.Dot(velocity, forward) * _throttle < maximumSpeed)
                _body.AddForce(forward * (_throttle * airThrottleAcceleration * _body.Mass));
        }

        // Boost is a real force along the complete chassis forward vector. It
        // therefore follows pitch in the air and can accelerate the car upward.
        var boostForwardSpeed = Vector3.Dot(velocity, forward);
        if (_boosting && BoostAmount > 0.0f && fixedDeltaTime > 0.0f)
        {
            var requested = MathF.Max(boostConsumption, 0.01f) * fixedDeltaTime;
            var consumed = MathF.Min(BoostAmount, requested);
            BoostAmount = MathF.Max(0.0f, BoostAmount - consumed);
            IsBoosting = true;
            if (boostForwardSpeed < maximumBoostSpeed)
                _body.AddForce(forward * (grounded ? boostAcceleration : airBoostAcceleration) * _body.Mass * (consumed / requested));
        }

        // Forces and collisions still determine both momentum vectors. Only
        // their magnitudes are capped, preserving combined pitch/yaw/roll.
        _lastVelocity = ClampMagnitude(velocity, MathF.Max(maximumBoostSpeed, 0.0f));
        _body.Velocity = _lastVelocity;
        _body.AngularVelocity = ClampMagnitude(_body.AngularVelocity, MathF.Max(maximumAngularSpeed, 0.0f));

        var speed = _lastVelocity.Length();
        IsSupersonic = speed >= supersonicSpeed || (IsSupersonic && speed >= supersonicSpeed - supersonicHysteresis);
    }

    public override void OnCollisionEnter(GameObject other)
    {
        if (IsReplica || IsPuppet || IsDemolished || !other.HasTag("car")) return;
        var otherCar = other.GetComponent<ArcadeCarController>();
        if (otherCar is null || otherCar.IsDemolished) return;
        if (!Demolishes(otherCar)) TakeBump(otherCar);
        else if (CanDemolish) otherCar.Demolish(this);
        else DemolitionPredicted?.Invoke(otherCar);
    }

    /// <summary>
    /// With <see cref="CanDemolish"/> off (a network client's own car), raised with the car this one would have
    /// demolished, so prediction can let it through as the server will.
    /// </summary>
    public event Action<ArcadeCarController>? DemolitionPredicted;

    // Contacts report after the solver; both checks use the velocities the cars carried into the step, so a
    // full-speed hit is judged at full speed. On a network client the other car is a replica carrying the server's.
    private bool HitsNoseFirst(ArcadeCarController target, out Vector3 toTarget, out float closingSpeed)
    {
        toTarget = SafeDirection(target.Position - Position, GameObject.Forward);
        closingSpeed = Vector3.Dot(_lastVelocity - target._lastVelocity, toTarget);
        return Vector3.Dot(toTarget, SafeDirection(GameObject.Forward, toTarget)) >= 0.3f;
    }

    private bool Demolishes(ArcadeCarController victim) =>
        IsSupersonic && victim.Team != Team && HitsNoseFirst(victim, out _, out var closing) &&
        closing >= demolitionClosingSpeed;

    /// <summary>
    /// The bumped car knocks itself away from <paramref name="hitter"/>, on top of the rigid-body push, so a
    /// network client predicts the bumps its own car takes and the server decides those of the others.
    /// </summary>
    private void TakeBump(ArcadeCarController hitter)
    {
        if (_body is null || _body.IsKinematic || hitter.Demolishes(this)) return;
        if (!hitter.HitsNoseFirst(this, out var away, out var closing) || closing < bumpMinimumSpeed) return;
        var hitterUp = SafeDirection(Vector3.Cross(hitter.GameObject.Right, hitter.GameObject.Forward), Vector3.UnitY);
        var direction = SafeDirection(away + hitterUp * MathF.Max(bumpLift, 0.0f), away);
        _body.AddImpulse(direction * (closing * MathF.Max(bumpStrength, 0.0f) * _body.Mass));
    }

    /// <summary>
    /// Removes the car from play for <c>respawnDelay</c> seconds, then returns
    /// it at <see cref="RespawnPosition"/> with a full tank.
    /// </summary>
    public void Demolish(ArcadeCarController attacker)
    {
        if (IsDemolished || _body is null) return;
        IsDemolished = true;
        IsSupersonic = false;
        IsBoosting = false;
        _respawnTimer = MathF.Max(respawnDelay, 0.0f);
        _body.Velocity = Vector3.Zero;
        _body.AngularVelocity = Vector3.Zero;
        _body.IsKinematic = true;
        // Park the wreck above the stadium roof, clear of every collider.
        GameObject.WorldPosition = new Vector3(0.0f, 120.0f + PlayerNumber * 8.0f, 0.0f);
        Demolished?.Invoke(attacker);
    }

    private void Respawn()
    {
        ResetCar(RespawnPosition, RespawnRotation);
        if (_body is not null) _body.IsKinematic = _frozen;
        Respawned?.Invoke();
    }

    /// <summary>
    /// Suspension length at a wheel in chassis-height units: the contact
    /// distance when touching, or full extension when the wheel hangs free.
    /// </summary>
    public float GetWheelExtension(int wheel)
    {
        if (IsReplica) return _replicaStatus.GetWheelExtension(wheel);
        var full = suspensionRestLength + suspensionTravel;
        if (wheel < 0 || wheel >= WheelCount || !_wheelTouching[wheel]) return full;
        var height = MathF.Max(MathF.Abs(GameObject.Scale.Y), 0.2f);
        return Math.Clamp(_wheelHits[wheel].Distance / height, 0.0f, full);
    }

    public bool IsWheelTouching(int wheel) =>
        IsReplica ? _replicaStatus.IsWheelTouching(wheel) : wheel >= 0 && wheel < WheelCount && _wheelTouching[wheel];

    public void ResetCar()
    {
        ResetCar(_spawnPosition, _spawnRotation);
    }

    public void ResetCar(Vector3 worldPosition, Vector3 worldRotation)
    {
        BoostAmount = MathF.Max(boostCapacity, 1.0f);
        IsBoosting = false;
        IsSupersonic = false;
        IsDemolished = false;
        _respawnTimer = 0.0f;
        _lastVelocity = Vector3.Zero;
        _jumpHoldTimer = 0.0f;
        _rightingTimer = 0.0f;
        _restingTimer = 0.0f;
        _boosting = false;
        GameObject.WorldPosition = worldPosition;
        GameObject.WorldRotation = worldRotation;
        _jumpQueued = false;
        _jumpHeld = false;
        _jumpAvailable = false;
        _airJumpAvailable = true;
        _flipTimeRemaining = MathF.Max(flipWindow, 0.0f);
        _flipElapsed = -1.0f;
        _hasJumped = false;
        _steerAngle = 0.0f;
        _groundSteer = 0.0f;
        _handbrake = 0.0f;
        ResetWheelContacts = 0;
        _jumpBufferTimer = 0.0f;
        _groundedGraceTimer = 0.0f;
        _jumpDetachTimer = 0.0f;
        Grounded = false;
        _hadSurface = false;
        if (_body is not null)
        {
            _body.Velocity = Vector3.Zero;
            _body.AngularVelocity = Vector3.Zero;
        }
    }

    public void SetFrozen(bool frozen)
    {
        if (IsReplica) return;
        _frozen = frozen;
        IsBoosting = false;
        if (_body is null) return;
        _body.Velocity = Vector3.Zero;
        _body.AngularVelocity = Vector3.Zero;
        // A wreck stays parked until it respawns, even when play resumes; a puppet stays still for its replay.
        _body.IsKinematic = frozen || IsDemolished || IsPuppet;
    }

    /// <summary>The state presentation reads, for sending to network replicas.</summary>
    public CarStatus CaptureStatus()
    {
        var flags = CarStatusFlags.None;
        if (IsBoosting) flags |= CarStatusFlags.Boosting;
        if (IsSupersonic) flags |= CarStatusFlags.Supersonic;
        if (IsDemolished) flags |= CarStatusFlags.Demolished;
        if (Grounded) flags |= CarStatusFlags.Grounded;
        if (IsPowersliding) flags |= CarStatusFlags.Powersliding;
        if (IsFlipping) flags |= CarStatusFlags.Flipping;
        if (FlipAvailable) flags |= CarStatusFlags.FlipAvailable;
        if (IsFrozen) flags |= CarStatusFlags.Frozen;
        for (var wheel = 0; wheel < WheelCount; wheel++)
            if (IsWheelTouching(wheel)) flags |= CarStatus.WheelFlag(wheel);
        return new CarStatus(BoostAmount, flags, _steerAngle, FlipTimeRemaining, RespawnTimeRemaining, Velocity,
                             new Vector4(GetWheelExtension(0), GetWheelExtension(1), GetWheelExtension(2), GetWheelExtension(3)));
    }

    /// <summary>
    /// Stops simulating: the body turns kinematic and the car only mirrors
    /// <see cref="ApplyStatus"/> and the transform it is given. One-way; a new
    /// scene load starts a fresh car.
    /// </summary>
    public void EnterReplicaMode()
    {
        IsReplica = true;
        _inputSource = NeutralCarInput.Instance;
        if (_body is null) return;
        _body.Velocity = Vector3.Zero;
        _body.AngularVelocity = Vector3.Zero;
        _body.IsKinematic = true;
    }

    /// <summary>
    /// Keeps a replica's body dynamic, without gravity, instead of kinematic. A predicting client poses the other
    /// cars and sets their velocity before every physics step; as dynamic bodies they meet its own car with their
    /// real mass (a kinematic car is an immovable wall in a bump), and what a step does to them is replaced by the
    /// next pose.
    /// </summary>
    public void UseDynamicReplicaBody()
    {
        if (!IsReplica || _body is null) return;
        _body.UseGravity = false;
        _body.IsKinematic = false;
    }

    /// <summary>
    /// Leaves replica mode and simulates again from the given state (a predicting client taking its car back after
    /// a kickoff freeze or a respawn). The transform should already be at the server's pose.
    /// </summary>
    public void ResumeSimulation(in CarStatus status, Vector3 velocity, Vector3 angularVelocity)
    {
        if (!IsReplica) return;
        IsReplica = false;
        BoostAmount = status.Boost;
        IsSupersonic = status.Has(CarStatusFlags.Supersonic);
        IsDemolished = false;
        IsBoosting = false;
        _airJumpAvailable = status.Has(CarStatusFlags.FlipAvailable) || status.Has(CarStatusFlags.Grounded);
        _flipTimeRemaining = MathF.Max(status.FlipTimeRemaining, 0.0f);
        _flipElapsed = -1.0f;
        _hasJumped = !status.Has(CarStatusFlags.Grounded);
        _jumpQueued = false;
        _jumpHeld = false;
        _jumpHoldTimer = 0.0f;
        _rightingTimer = 0.0f;
        _restingTimer = 0.0f;
        _frozen = false;
        _hadSurface = false;
        _handbrake = status.Has(CarStatusFlags.Powersliding) ? 1.0f : 0.0f;
        _resyncJumpPresses = true;
        _lastVelocity = velocity;
        if (_body is null) return;
        _body.UseGravity = true;
        _body.IsKinematic = false;
        _body.Velocity = velocity;
        _body.AngularVelocity = angularVelocity;
    }

    /// <summary>The car's simulation state now (before or between fixed steps), for rewinding to later.</summary>
    public CarSimulationState CaptureSimulation() => new()
    {
        Boost = BoostAmount, Supersonic = IsSupersonic, SteerAngle = _steerAngle, GroundSteer = _groundSteer, Handbrake = _handbrake,
        QueuedDodgeStick = _queuedDodgeStick, AirJumpAvailable = _airJumpAvailable, HasJumped = _hasJumped,
        FlipTimeRemaining = _flipTimeRemaining, FlipElapsed = _flipElapsed, FlipSpin = _flipSpin,
        RightingTimer = _rightingTimer, RestingTimer = _restingTimer,
        JumpQueued = _jumpQueued, JumpAvailable = _jumpAvailable, JumpBufferTimer = _jumpBufferTimer,
        GroundedGraceTimer = _groundedGraceTimer, JumpDetachTimer = _jumpDetachTimer, JumpHoldTimer = _jumpHoldTimer,
        JumpHoldNormal = _jumpHoldNormal, LastVelocity = _lastVelocity, PreviousSurfaceNormal = _previousSurfaceNormal,
        HadSurface = _hadSurface, SurfaceAngularVelocity = _surfaceAngularVelocity, Grounded = Grounded,
        SurfaceNormal = SurfaceNormal,
    };

    /// <summary>
    /// Rewinds a simulating car: its simulation state, tank (<paramref name="boost"/>) and rigid body. The body
    /// moves at the next physics step (or <see cref="Physics.Resimulate"/>), which is when replay continues.
    /// </summary>
    public void RestoreSimulation(in CarSimulationState state, float boost, Vector3 position, Quaternion rotation,
                                  Vector3 velocity, Vector3 angularVelocity)
    {
        if (IsReplica || _body is null) return;
        BoostAmount = Math.Clamp(boost, 0.0f, MathF.Max(boostCapacity, 1.0f));
        IsSupersonic = state.Supersonic;
        _steerAngle = state.SteerAngle;
        _groundSteer = state.GroundSteer;
        _handbrake = state.Handbrake;
        _queuedDodgeStick = state.QueuedDodgeStick;
        _hasJumped = state.HasJumped;
        _airJumpAvailable = state.AirJumpAvailable;
        _flipTimeRemaining = state.FlipTimeRemaining;
        _flipElapsed = state.FlipElapsed;
        _flipSpin = state.FlipSpin;
        _rightingTimer = state.RightingTimer;
        _restingTimer = state.RestingTimer;
        _jumpQueued = state.JumpQueued;
        _jumpAvailable = state.JumpAvailable;
        _jumpBufferTimer = state.JumpBufferTimer;
        _groundedGraceTimer = state.GroundedGraceTimer;
        _jumpDetachTimer = state.JumpDetachTimer;
        _jumpHoldTimer = state.JumpHoldTimer;
        _jumpHoldNormal = state.JumpHoldNormal;
        _lastVelocity = velocity;
        _previousSurfaceNormal = state.PreviousSurfaceNormal;
        _hadSurface = state.HadSurface;
        _surfaceAngularVelocity = state.SurfaceAngularVelocity;
        Grounded = state.Grounded;
        SurfaceNormal = state.SurfaceNormal;
        GameObject.WorldPosition = position;
        GameObject.WorldRotationQuaternion = rotation;
        _body.Velocity = velocity;
        _body.AngularVelocity = angularVelocity;
    }

    /// <summary>
    /// Replays one fixed step with recorded input. Call inside <see cref="Physics.Resimulate"/> after
    /// <see cref="RestoreSimulation"/>; it does not raise <see cref="FixedStepStarting"/>.
    /// </summary>
    public void ReplayFixedStep(in CarStepInput input, float fixedDeltaTime)
    {
        if (IsReplica) return;
        _throttle = input.Throttle;
        _steering = input.Steering;
        _pitch = input.Pitch;
        _roll = input.Roll;
        _freeAirRoll = input.FreeAirRoll;
        _powerslide = input.Powerslide;
        _boosting = input.Boosting;
        _jumpHeld = input.JumpHeld;
        if (input.JumpPressed)
        {
            _queuedDodgeStick = input.DodgeStick;
            _jumpQueued = true;
            _jumpBufferTimer = MathF.Max(jumpBufferDuration, 0.0f);
        }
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
    /// Hands the car to a goal replay: it stops simulating and colliding (its body goes kinematic, its collider
    /// off) and is posed from outside, presenting <see cref="ShowPuppetStatus"/>. <see cref="EndPuppet"/> hands it
    /// back as it was.
    /// </summary>
    public void BeginPuppet()
    {
        if (IsPuppet) return;
        _puppetStatus = PresentedStatus;
        IsPuppet = true;
        IsBoosting = false;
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
        PresentationReset?.Invoke();
    }

    /// <summary>The recorded state presentation shows while this car is a puppet.</summary>
    public void ShowPuppetStatus(in CarStatus status)
    {
        if (IsPuppet) _puppetStatus = status;
    }

    /// <summary>
    /// Returns the car from a goal replay. A simulating car takes the body mode its own state calls for (it is
    /// normally frozen for the kickoff by now); a replica gets back the body it had. Jump presses made during the
    /// replay are not carried into play.
    /// </summary>
    public void EndPuppet()
    {
        if (!IsPuppet) return;
        IsPuppet = false;
        if (_body is not null)
        {
            _body.Velocity = Vector3.Zero;
            _body.AngularVelocity = Vector3.Zero;
            _body.IsKinematic = IsReplica ? _puppetKinematic : _frozen || IsDemolished;
        }
        if (GameObject.GetComponent<ColliderComponent>() is { } collider) collider.Enabled = _puppetCollider;
        _resyncJumpPresses = true;
        PresentationReset?.Invoke();
    }

    /// <summary>Mirrors the simulating car's state on a replica. Ignored on a simulating car.</summary>
    public void ApplyStatus(in CarStatus status)
    {
        if (!IsReplica) return;
        var wasDemolished = IsDemolished;
        _replicaStatus = status;
        BoostAmount = status.Boost;
        IsBoosting = status.Has(CarStatusFlags.Boosting);
        IsSupersonic = status.Has(CarStatusFlags.Supersonic);
        IsDemolished = status.Has(CarStatusFlags.Demolished);
        Grounded = status.Has(CarStatusFlags.Grounded);
        _powerslide = status.Has(CarStatusFlags.Powersliding);
        _flipElapsed = status.Has(CarStatusFlags.Flipping) ? 0.0f : -1.0f;
        _airJumpAvailable = status.Has(CarStatusFlags.FlipAvailable);
        _flipTimeRemaining = _airJumpAvailable ? status.FlipTimeRemaining : 0.0f;
        _respawnTimer = status.RespawnTimeRemaining;
        _steerAngle = status.SteerAngle;
        // A predicted ball reads this for its hit assist when the replica touches it.
        _lastVelocity = status.Velocity;
        if (wasDemolished && !IsDemolished) Respawned?.Invoke();
    }

    /// <summary>
    /// On a replica, plays the server's demolition of this car: raises
    /// <see cref="Demolished"/> so presentation reacts as it does on the server.
    /// </summary>
    public void PlayReplicatedDemolition(ArcadeCarController attacker)
    {
        if (!IsReplica) return;
        IsDemolished = true;
        IsSupersonic = false;
        IsBoosting = false;
        Demolished?.Invoke(attacker);
    }

    private void QueryWheels(Vector3 up, Vector3 right, Vector3 forward, float dt)
    {
        var scale = Vector3.Abs(GameObject.Scale);
        var chassisHeight = MathF.Max(scale.Y, 0.2f);
        var rayLength = chassisHeight * (suspensionRestLength + suspensionTravel);
        var normalSum = Vector3.Zero;
        _wheelCount = 0;
        ResetWheelContacts = 0;
        for (var wheel = 0; wheel < 4; wheel++)
        {
            var mount = GameObject.WorldPosition + right * (scale.X * 0.42f * ((wheel & 1) == 0 ? -1 : 1)) +
                        forward * (scale.Z * 0.36f * (wheel < 2 ? 1 : -1));
            _wheelMounts[wheel] = mount;
            _wheelTouching[wheel] = false;
            if (!Physics.Raycast(mount, -up, rayLength, GameObject, out var hit) ||
                Vector3.Dot(hit.Normal, up) < 0.25f) continue;
            var otherBody = hit.Entity.GetComponent<RigidbodyComponent>();
            var isBall = hit.Entity.HasTag("ball");
            // Never ride on another car, even one that is kinematic (frozen at kickoff, or a client's replica).
            if (!isBall && hit.Entity.HasTag("car")) continue;
            if (_jumpDetachTimer > 0.0f && !isBall) continue;
            if (otherBody is not null && !otherBody.IsKinematic && !isBall) continue;
            var relativeVelocity = _body!.GetVelocityAtPoint(mount) - (otherBody?.GetVelocityAtPoint(hit.Point) ?? Vector3.Zero);
            // Airborne wheels hang at full extension; their rubber can touch
            // the ball before the springs compress to their loaded ride height.
            var resetReach = chassisHeight * (suspensionRestLength + (isBall ? suspensionTravel : 0.08f));
            if (hit.Distance <= resetReach &&
                Vector3.Dot(relativeVelocity, hit.Normal) <= 1.0f)
                ResetWheelContacts++;
            // The ball can restore the flip, but cannot provide traction or
            // adhesion that pins it under the car.
            if (isBall) continue;
            _wheelHits[wheel] = hit;
            _wheelTouching[wheel] = true;
            normalSum += hit.Normal;
            _wheelCount++;
        }
        if (_wheelCount > 0) SurfaceNormal = SafeDirection(normalSum, up);
        // Once the bank turns into the roof, release suspension and alignment.
        // The car keeps its momentum and falls under gravity instead of hanging.
        Grounded = _wheelCount >= 2 && SurfaceNormal.Y > -0.8f;
        _surfaceAngularVelocity = Grounded && _hadSurface
            ? ClampMagnitude(Vector3.Cross(_previousSurfaceNormal, SurfaceNormal) / dt, 12.0f)
            : Vector3.Zero;
        _previousSurfaceNormal = SurfaceNormal;
        _hadSurface = Grounded;
    }

    private void ApplySuspension(Vector3 forward, Vector3 velocity)
    {
        if (_body is null) return;
        var height = MathF.Max(MathF.Abs(GameObject.Scale.Y), 0.2f);
        var rest = height * suspensionRestLength;
        // Curved tracks need centripetal support proportional to speed squared.
        // Estimate normal curvature from contacts in the direction of travel,
        // so fast bank entry doesn't bottom out the chassis springs.
        var tangentVelocity = velocity - SurfaceNormal * Vector3.Dot(velocity, SurfaceNormal);
        var speed = tangentVelocity.Length();
        var direction = SafeDirection(tangentVelocity, forward);
        var curvature = 0.0f;
        for (var a = 0; a < 4; a++)
        for (var b = a + 1; b < 4; b++)
        {
            if (!_wheelTouching[a] || !_wheelTouching[b]) continue;
            var separation = _wheelHits[b].Point - _wheelHits[a].Point;
            var along = Vector3.Dot(separation, direction);
            if (MathF.Abs(along) < 0.1f || MathF.Abs(along) < separation.Length() * 0.7f) continue;
            curvature = MathF.Max(curvature, -Vector3.Dot(_wheelHits[b].Normal - _wheelHits[a].Normal, direction) / along);
        }
        var curveSupport = MathF.Min(speed * speed * curvature, 180.0f);
        var adhesion = wallAdhesion * (1.0f - MathF.Abs(SurfaceNormal.Y));
        _body.AddForce(-SurfaceNormal * adhesion * _body.Mass);
        for (var wheel = 0; wheel < 4; wheel++)
        {
            if (!_wheelTouching[wheel]) continue;
            var hit = _wheelHits[wheel];
            var pointVelocity = _body.GetVelocityAtPoint(_wheelMounts[wheel]);
            var compression = rest - hit.Distance;
            var spring = compression * suspensionStiffness - Vector3.Dot(pointVelocity, hit.Normal) * suspensionDamping;
            // Gravity/adhesion preload maintains ride height on floor and walls. A spring can push, but never pull the car to a track.
            var preload = MathF.Max(0.0f, Gravity.Stadium * SurfaceNormal.Y + adhesion);
            var force = Math.Clamp(spring + preload + curveSupport, 0.0f, 250.0f) * _body.Mass / _wheelCount;
            _body.AddForceAtPosition(hit.Normal * force, _wheelMounts[wheel]);
        }
    }

    private void ApplyTyres(Vector3 forward, Vector3 right, Vector3 velocity)
    {
        if (_body is null || _wheelCount == 0) return;
        // Boosting is full throttle, as in RL.
        var throttle = _boosting && BoostAmount > 0.0f ? 1.0f : _throttle;
        for (var wheel = 0; wheel < 4; wheel++)
        {
            if (!_wheelTouching[wheel]) continue;
            var normal = _wheelHits[wheel].Normal;
            var tyreForward = SafeDirection(forward - normal * Vector3.Dot(forward, normal), forward);
            // Grip acts along the chassis axes, not the steered wheels, and on the
            // centre of mass using its velocity: it only removes side-slip and
            // never adds or resists yaw. Turning is entirely ApplySteering's.
            var tyreRight = SafeDirection(Vector3.Cross(tyreForward, normal), right);
            var sideSpeed = Vector3.Dot(velocity, tyreRight);
            var forwardSpeed = Vector3.Dot(velocity, tyreForward);
            var slideGrip = wheel < 2 ? powerslideFrontGrip : powerslideRearGrip;
            var grip = lateralGrip * (1.0f + (slideGrip - 1.0f) * _handbrake) *
                       CarHandling.LateralFriction(sideSpeed, forwardSpeed);
            var force = -tyreRight * Math.Clamp(sideSpeed * grip, -maximumGripAcceleration, maximumGripAcceleration);
            force += tyreForward * CarHandling.DriveAcceleration(throttle, forwardSpeed, maximumSpeed, acceleration,
                brakeAcceleration, coastDeceleration * (1.0f - 0.85f * _handbrake));
            _body.AddForce(force * (_body.Mass / 4.0f));
        }
    }

    /// <summary>
    /// Drives yaw about the surface normal towards the rate the steering
    /// curvature implies. Authority scales with the number of front tyres in
    /// contact, so a car on its rear wheels alone cannot turn.
    /// </summary>
    private void ApplySteering(Vector3 normal, Vector3 forward, Vector3 velocity, float deltaTime)
    {
        if (_body is null) return;
        var frontContacts = (_wheelTouching[0] ? 1 : 0) + (_wheelTouching[1] ? 1 : 0);
        if (frontContacts == 0) return;
        var forwardSpeed = Vector3.Dot(velocity, SafeDirection(forward - normal * Vector3.Dot(forward, normal), forward));
        var curvature = CarHandling.Curvature(MathF.Abs(forwardSpeed) / MathF.Max(maximumBoostSpeed, 1.0f),
                                              lowSpeedCurvature, highSpeedCurvature);
        var slideTurn = CarHandling.PowerslideTurnScale(MathF.Abs(forwardSpeed) / MathF.Max(maximumBoostSpeed, 1.0f)) *
                        powerslideTurnBoost;
        curvature *= 1.0f + (slideTurn - 1.0f) * _handbrake;
        var target = CarHandling.TargetYawRate(_groundSteer, forwardSpeed, curvature);
        var angular = _body.AngularVelocity;
        var yaw = Vector3.Dot(angular, normal);
        var response = (1.0f - MathF.Exp(-MathF.Max(steeringResponse, 0.0f) * deltaTime)) * frontContacts * 0.5f;
        _body.AngularVelocity = angular + normal * ((target - yaw) * response);
    }

    /// <summary>
    /// Advances the time since the dodge. While its spin runs, vertical speed is damped from flipZDampStart to
    /// flipZDampEnd whatever its direction, then only while falling: the jump's rise dies and the dodge hangs.
    /// </summary>
    private void UpdateFlipTime(ref Vector3 velocity, float deltaTime)
    {
        if (!HasFlipped) return;
        _flipElapsed += deltaTime;
        if (_flipElapsed > flipTorqueTime || _flipElapsed < flipZDampStart) return;
        if (velocity.Y < 0.0f || _flipElapsed < flipZDampEnd)
            velocity.Y *= MathF.Pow(1.0f - Math.Clamp(flipZDamping, 0.0f, 1.0f), deltaTime * 120.0f);
    }

    /// <summary>
    /// Airborne rotation. A dodge drives its spin for flipTorqueTime and takes air control away, except that
    /// pitch held against a forward or backward dodge cancels that share of its pitch spin and gives air control
    /// back (a flip cancel), and a stall (a dodge without direction) leaves air control on. Pitch input is locked
    /// through the dodge and flipPitchLockExtraTime after it. Otherwise stick Y pitches the nose and stick X yaws,
    /// or rolls while free air roll is held; the air-roll buttons add roll in either mode.
    /// </summary>
    private void UpdateAirRotation(Vector3 right, Vector3 up, Vector3 forward, float deltaTime)
    {
        if (_body is null) return;
        var airControl = true;
        if (IsFlipping && _flipSpin != Vector2.Zero)
        {
            airControl = false;
            var pitchSpin = _flipSpin.X;
            if (pitchSpin != 0.0f && _pitch != 0.0f && MathF.Sign(_pitch) == -MathF.Sign(pitchSpin))
            {
                pitchSpin *= 1.0f - MathF.Min(MathF.Abs(_pitch), 1.0f);
                airControl = true;
            }
            _body.AngularVelocity += (right * (pitchSpin * flipPitchTorque) + forward * (_flipSpin.Y * flipRollTorque)) * deltaTime;
        }
        if (!airControl) return;

        var pitchLocked = HasFlipped && _flipElapsed < flipTorqueTime + flipPitchLockExtraTime;
        // The stick curve gives fine aim adjustments; the roll buttons stay full strength.
        var stickX = CarHandling.ShapeInput(_steering, airInputExpo);
        var aerialPitch = pitchLocked ? 0.0f : CarHandling.ShapeInput(_pitch, airInputExpo);
        var aerialYaw = _freeAirRoll ? 0.0f : stickX;
        var aerialRoll = Math.Clamp(_roll + (_freeAirRoll ? stickX : 0.0f), -1.0f, 1.0f);
        var tuning = new AirControlTuning(new Vector3(airPitchAcceleration, airYawAcceleration, airRollAcceleration),
                                          new Vector3(HasFlipped ? flipPitchDamping : airPitchDamping, airYawDamping,
                                                      airRollDamping));
        // Local axes: +pitch about right (nose up), +yaw about -up (nose right), +roll about forward (roll right).
        var angular = _body.AngularVelocity;
        var local = new Vector3(Vector3.Dot(angular, right), Vector3.Dot(angular, -up), Vector3.Dot(angular, forward));
        local = CarHandling.AirControl(local, new Vector3(aerialPitch, aerialYaw, aerialRoll), tuning, deltaTime);
        _body.AngularVelocity = right * local.X - up * local.Y + forward * local.Z;
    }

    /// <summary>
    /// On the roof, a side, its nose or tail, or tipped well over, slow, and lying on the floor: the floor is
    /// within a side's half-width below the chassis (half its length when standing on end) and the car is not
    /// rising or falling. A car rocking or sliding on its roof still counts; a tilted car in mid-jump does not,
    /// so its dodge is never taken away.
    /// </summary>
    private bool IsRestingOffWheels(Vector3 up, Vector3 forward, Vector3 velocity)
    {
        if (up.Y >= 0.7f || velocity.LengthSquared() >= 100.0f || MathF.Abs(velocity.Y) >= 2.0f) return false;
        var reach = MathF.Abs(forward.Y) > OnEndForwardY
            ? 0.5f * MathF.Abs(GameObject.Scale.Z) * _colliderSize.Z + 0.15f
            : 0.75f;
        return Physics.Raycast(GameObject.WorldPosition, -Vector3.UnitY, reach, GameObject, out _);
    }

    /// <summary>Rolls the car's up vector back towards the sky, easing off as it arrives.</summary>
    private void UpdateRighting(Vector3 up, Vector3 forward, float deltaTime)
    {
        if (_body is null) return;
        _rightingTimer = MathF.Max(0.0f, _rightingTimer - deltaTime);
        var angle = MathF.Acos(Math.Clamp(up.Y, -1.0f, 1.0f));
        if (angle < 0.15f)
        {
            _rightingTimer = 0.0f;
            return;
        }
        // Fully upside down, any horizontal axis works; roll about the nose.
        var axis = SafeDirection(Vector3.Cross(up, Vector3.UnitY), forward);
        _body.AngularVelocity = axis * MathF.Min(rightingSpinRate, angle * 10.0f);
    }

    private static Vector3 Flatten(Vector3 value) => new(value.X, 0.0f, value.Z);

    /// <summary>
    /// Safety net for the thin stadium mesh: a chassis that slips through it
    /// (crawling over the roof edge, say) is put back inside, at ride height
    /// from the surface, without its outward velocity.
    /// </summary>
    private void KeepInsideArena()
    {
        if (_body is null || !ArenaLayout.TryContain(GameObject.WorldPosition, 0.4f, out var inside, out var inward)) return;
        GameObject.WorldPosition = inside;
        var velocity = _body.Velocity;
        var outward = Vector3.Dot(velocity, inward);
        if (outward < 0.0f) _body.Velocity = velocity - inward * outward;
    }

    private void ApplyAngularAcceleration(Vector3 angularAcceleration, Vector3 right, Vector3 up, Vector3 forward)
    {
        if (_body is null) return;
        var size = Vector3.Abs(GameObject.Scale) * _colliderSize;
        var mass = _body.Mass;
        var lever = MathF.Max(controlLeverArm, 0.1f);
        // Box inertia converts desired angular acceleration into physical torque.
        var pitch = Vector3.Dot(angularAcceleration, right) * mass * (size.Y * size.Y + size.Z * size.Z) / 12.0f;
        var yaw = Vector3.Dot(angularAcceleration, up) * mass * (size.X * size.X + size.Z * size.Z) / 12.0f;
        var roll = Vector3.Dot(angularAcceleration, forward) * mass * (size.X * size.X + size.Y * size.Y) / 12.0f;
        ApplyForceCouple(right * MathF.Sign(pitch), forward, MathF.Abs(pitch) / (2.0f * lever));
        ApplyForceCouple(up * MathF.Sign(yaw), forward, MathF.Abs(yaw) / (2.0f * lever));
        ApplyForceCouple(forward * MathF.Sign(roll), right, MathF.Abs(roll) / (2.0f * lever));
    }

    private void ApplyForceCouple(Vector3 torqueAxis, Vector3 leverDirection, float forceMagnitude)
    {
        if (_body is null || torqueAxis.LengthSquared() < 0.0001f || leverDirection.LengthSquared() < 0.0001f)
        {
            return;
        }

        var axis = Vector3.Normalize(torqueAxis);
        var lever = Vector3.Normalize(leverDirection) * MathF.Max(controlLeverArm, 0.1f);
        var forceDirection = Vector3.Cross(axis, Vector3.Normalize(leverDirection));
        if (forceDirection.LengthSquared() < 0.0001f) return;
        var force = Vector3.Normalize(forceDirection) * MathF.Max(forceMagnitude, 0.0f) * MathF.Min(torqueAxis.Length(), 1.0f);
        var center = GameObject.WorldPosition;
        _body.AddForceAtPosition(force, center + lever);
        _body.AddForceAtPosition(-force, center - lever);
    }

    private static Vector3 SafeDirection(Vector3 value, Vector3 fallback)
    {
        return value.LengthSquared() > 0.0001f ? Vector3.Normalize(value) : fallback;
    }

    private static Vector2 SafeDirection(Vector2 value, Vector2 fallback)
    {
        return value.LengthSquared() > 0.0001f ? Vector2.Normalize(value) : fallback;
    }

    private static Vector3 ClampMagnitude(Vector3 value, float maximumLength)
    {
        var lengthSquared = value.LengthSquared();
        if (lengthSquared <= maximumLength * maximumLength) return value;
        return Vector3.Normalize(value) * maximumLength;
    }
}
