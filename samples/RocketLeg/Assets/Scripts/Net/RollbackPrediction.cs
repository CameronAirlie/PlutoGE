using System;
using System.Numerics;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Session;

namespace RocketLeg.Scripts.Net;

/// <summary>
/// Rollback prediction for a network client. This player's car and the ball are simulated locally with real
/// physics, in the present, so driving and ball touches answer at once; the server stays authoritative.
/// <list type="bullet">
/// <item>Every fixed step records the car's input and the state of the car and ball (<see cref="RollbackHistory"/>).</item>
/// <item>Each snapshot is placed on this client's timeline (<see cref="ServerClock"/>, from the input echo) and
/// compared with the recorded step at that moment. When the car or ball has diverged (a different contact, a boost
/// pickup, the other player's hit), both rewind to the server's state and the recorded steps are replayed to the
/// present with <see cref="Physics.Resimulate"/>, re-running contacts and hit assists.</item>
/// <item>The other cars are extrapolated from their newest snapshot to the present, solid and moving, so the predicted
/// ball meets them where they are now. They are posed (with their velocity) before every physics step, recorded or
/// replayed, and keep dynamic bodies without gravity: their hits on the ball are predicted, and a bump pushes this
/// player's car as the server's equal-mass bump would, the next pose discarding what the step did to them.</item>
/// <item>Visual corrections are smoothed: each car's and the ball's <c>Visual Root</c> carries the jump and eases it
/// away.</item>
/// </list>
/// While the server holds the car (kickoff, demolished, match over) or the ball (kickoff, after a goal), they follow
/// the server's newest state, and prediction resumes from it when released.
/// </summary>
public sealed class RollbackPrediction : IDisposable
{
    private const float CarPositionTolerance = 0.08f;
    private const float CarVelocityTolerance = 0.8f;
    private const float CarAngleTolerance = 0.05f;
    private const float BallPositionTolerance = 0.12f;
    private const float BallVelocityTolerance = 1.0f;
    private const float BoostTolerance = 1.0f;
    private const float MaxExtrapolation = 0.3f;
    private const int MaxReplaySteps = 60;
    // How long a car this player's car demolished stays a ghost waiting for the server to confirm it.
    private const double DemolitionConfirmSeconds = 0.5;

    private readonly ArenaWorld _world;
    private readonly ArcadeCarController _car;
    private readonly RocketBall? _ball;
    private readonly RigidbodyComponent? _ballBody;
    private readonly RigidbodyComponent?[] _carBodies;
    private readonly VisualSmoother[] _smoothers;
    private readonly VisualSmoother? _ballSmoother;
    private readonly ColliderComponent?[] _carColliders;
    // Per car: the step after which it is a ghost, demolished by this player's car in prediction.
    private readonly double?[] _ghostAfter;
    private double _stepTime;
    private readonly MatchClient _client;
    private readonly FrameInput _input;
    private readonly RollbackHistory _history = new();
    private readonly ServerClock _clock = new();
    private WorldSnapshot? _latest;
    private WorldSnapshot? _previous;
    private bool _pending;
    private bool _carLive;
    private bool _ballLive;

    public RollbackPrediction(ArenaWorld world, int slot, MatchClient client, ICarInputSource localInput)
    {
        _world = world;
        Slot = slot;
        _car = world.Cars[slot];
        _ball = world.Ball;
        _ballBody = _ball?.GameObject.GetComponent<RigidbodyComponent>();
        _ballSmoother = _ball is null ? null : new VisualSmoother(_ball.GameObject);
        _client = client;
        _input = new FrameInput(localInput, client);
        _carBodies = new RigidbodyComponent?[world.Cars.Count];
        _carColliders = new ColliderComponent?[world.Cars.Count];
        _ghostAfter = new double?[world.Cars.Count];
        _smoothers = new VisualSmoother[world.Cars.Count];
        for (var index = 0; index < world.Cars.Count; index++)
        {
            _carBodies[index] = world.Cars[index].GameObject.GetComponent<RigidbodyComponent>();
            _carColliders[index] = world.Cars[index].GameObject.GetComponent<ColliderComponent>();
            _smoothers[index] = new VisualSmoother(world.Cars[index].GameObject);
            if (index != slot) world.Cars[index].UseDynamicReplicaBody();
        }
        // Demolitions are the server's call; a local guess would hide a car the server left alone.
        _car.CanDemolish = false;
        _car.FixedStepStarting += OnCarStep;
        _car.DemolitionPredicted += OnDemolitionPredicted;
        if (_ball is not null) _ball.FixedStepStarting += OnBallStep;
    }

    public int Slot { get; }
    public bool IsPredictingCar => _carLive;
    public bool IsPredictingBall => _ballLive;
    /// <summary>Rollbacks so far and the steps the latest one replayed, for diagnostics.</summary>
    public int RollbackCount { get; private set; }
    public int LastReplaySteps { get; private set; }

    /// <summary>Takes each snapshot as it arrives; it is reconciled in the next <see cref="Update"/>.</summary>
    public void OnSnapshot(WorldSnapshot snapshot)
    {
        if (Slot >= snapshot.Cars.Length) return;
        _previous = _latest;
        _latest = snapshot;
        _pending = true;
    }

    /// <summary>
    /// Early in the frame: sends this frame's input, reconciles the newest snapshot (rolling back if needed),
    /// poses the other cars for the present and eases visual corrections. Without <paramref name="poseWorld"/>
    /// (a goal replay is posing the world) it only sends input; the newest snapshot is reconciled afterwards.
    /// </summary>
    public void Update(float deltaTime, bool poseWorld = true)
    {
        _input.Read();
        if (!poseWorld) return;
        if (_pending && _latest is { } latest)
        {
            _pending = false;
            SettleGhosts(latest);
            SmoothRemoteJumps(latest);
            Reconcile(latest);
        }
        PoseRemoteCars(_client.Now);
        foreach (var smoother in _smoothers) smoother.Update(deltaTime);
        _ballSmoother?.Update(deltaTime);
    }

    public void Dispose()
    {
        _car.FixedStepStarting -= OnCarStep;
        _car.DemolitionPredicted -= OnDemolitionPredicted;
        if (_ball is not null) _ball.FixedStepStarting -= OnBallStep;
    }

    // ---- Recording ---------------------------------------------------------------------------------------------

    private void OnCarStep(CarStepInput input)
    {
        if (_carLive) Record(input);
    }

    // With the car held (demolished, say), the ball's own step drives the recording.
    private void OnBallStep()
    {
        if (!_carLive && _ballLive) Record(default);
    }

    // Runs as the step starts, before physics: the other cars are posed for this step's moment, as a replay poses
    // them, rather than once per frame (which left them standing for a step and then jumping two steps' distance).
    private void Record(in CarStepInput input)
    {
        var time = _history.NextStepTime(_client.Now);
        _stepTime = time;
        PoseRemoteCars(time);
        _history.Add(new RollbackStep(time, input,
                                      _carLive ? _car.CaptureSimulation() : default, CarBody(),
                                      _ballLive ? _ball!.CaptureSimulation() : default, BallBody()));
    }

    // ---- Reconciliation ----------------------------------------------------------------------------------------

    private void Reconcile(WorldSnapshot snapshot)
    {
        var frame = snapshot.Cars[Slot];
        if (_client.TryGetInputSendTime(frame.InputSequence, out var sentAt))
            _clock.AddSample(sentAt + frame.InputAge, snapshot.Time);

        var carHeld = IsHeld(frame.Status);
        var ballHeld = snapshot.BallFrozen || _ball is null;
        if (carHeld)
        {
            if (_carLive) StopCar();
            ArenaWorld.Pose(_car.GameObject, frame.Body);
            _car.ApplyStatus(frame.Status);
        }
        if (ballHeld && _ball is not null)
        {
            if (_ballLive) StopBall();
            ArenaWorld.Pose(_ball.GameObject, snapshot.Ball);
            _ball.ApplyReplicatedVelocity(snapshot.Ball.Velocity);
        }
        if (!_clock.HasEstimate) return;

        // Taking over from the server: start from its state moved forward to the present. There are no recorded
        // steps to replay yet; the first rollback once some exist settles any difference.
        var aligned = _clock.ToClient(snapshot.Time);
        var ahead = (float)Math.Clamp(_client.Now - aligned, 0.0, MaxExtrapolation);
        var startCar = !carHeld && !_carLive;
        var startBall = !ballHeld && !_ballLive;
        if (startCar) StartCar(BodyExtrapolation.Advance(frame.Body, ahead), frame.Status);
        if (startBall) StartBall(BodyExtrapolation.Advance(snapshot.Ball, ahead));
        if (startCar || startBall || (!_carLive && !_ballLive)) return;

        var index = _history.IndexNearest(aligned);
        if (index < 0) return;
        var step = _history[index];
        // The snapshot and the step can be up to half a step apart; move the server's state onto the step's time.
        var shift = (float)(step.Time - aligned);
        var carServer = BodyExtrapolation.Advance(frame.Body, shift);
        var ballServer = BodyExtrapolation.Advance(snapshot.Ball, shift);
        var diverged =
            (_carLive && (BodyExtrapolation.Diverged(carServer, step.CarBody, CarPositionTolerance, CarVelocityTolerance, CarAngleTolerance) ||
                          MathF.Abs(frame.Status.Boost - step.Car.BoostAmount) > BoostTolerance)) ||
            (_ballLive && BodyExtrapolation.Diverged(ballServer, step.BallBody, BallPositionTolerance, BallVelocityTolerance, MathF.PI));
        if (diverged) Rollback(index, carServer, frame.Status.Boost, ballServer);
    }

    private void Rollback(int index, in BodyFrame carStart, float boost, in BodyFrame ballStart)
    {
        var shownCar = _car.Position;
        var shownBall = _ball?.Position ?? Vector3.Zero;
        var step = _history[index];
        if (_carLive)
        {
            _car.RestoreSimulation(step.Car, boost, carStart.Position, carStart.Rotation, carStart.Velocity, carStart.AngularVelocity);
            Physics.ForgetContacts(_car.GameObject);
        }
        if (_ballLive)
        {
            _ball!.RestoreSimulation(step.Ball, ballStart.Position, ballStart.Rotation, ballStart.Velocity, ballStart.AngularVelocity);
            Physics.ForgetContacts(_ball.GameObject);
        }

        var replayed = 0;
        for (var replay = index; replay < _history.Count; replay++)
        {
            if (replayed >= MaxReplaySteps)
            {
                // Too far behind to catch up in one frame; drop what cannot be replayed.
                _history.Clear();
                break;
            }
            var recorded = _history[replay];
            _history.Replace(replay, recorded with
            {
                Car = _carLive ? _car.CaptureSimulation() : recorded.Car,
                CarBody = CarBody(),
                Ball = _ballLive ? _ball!.CaptureSimulation() : recorded.Ball,
                BallBody = BallBody(),
            });
            _stepTime = recorded.Time;
            PoseRemoteCars(recorded.Time);
            var input = recorded.CarInput;
            var stepped = Physics.Resimulate(() =>
            {
                if (_carLive) _car.ReplayFixedStep(input, RollbackHistory.FixedStep);
                if (_ballLive) _ball!.ReplayFixedStep(RollbackHistory.FixedStep);
            });
            if (!stepped)
            {
                _history.Clear();
                break;
            }
            replayed++;
        }
        RollbackCount++;
        LastReplaySteps = replayed;
        if (_carLive) _smoothers[Slot].Add(shownCar - _car.Position);
        if (_ballLive) _ballSmoother!.Add(shownBall - _ball!.Position);
    }

    // ---- Hand-over between following and predicting -------------------------------------------------------------

    private void StartCar(in BodyFrame body, in CarStatus status)
    {
        ArenaWorld.Pose(_car.GameObject, body);
        _car.ResumeSimulation(status, body.Velocity, body.AngularVelocity);
        _car.InputSource = _input;
        _carLive = true;
        _history.Clear();
    }

    private void StopCar()
    {
        _car.EnterReplicaMode();
        _carLive = false;
        _history.Clear();
    }

    private void StartBall(in BodyFrame body)
    {
        ArenaWorld.Pose(_ball!.GameObject, body);
        _ball.ResumeSimulation(body.Velocity, body.AngularVelocity);
        _ballLive = true;
        _history.Clear();
    }

    private void StopBall()
    {
        _ball!.EnterReplicaMode();
        _ballLive = false;
        _history.Clear();
    }

    // ---- The other cars ------------------------------------------------------------------------------------------

    /// <summary>Poses every other car at <paramref name="clientTime"/>, extrapolated from the newest snapshot.</summary>
    private void PoseRemoteCars(double clientTime)
    {
        if (_latest is not { } latest || !_clock.HasEstimate) return;
        var latestTime = _clock.ToClient(latest.Time);
        for (var slot = 0; slot < Math.Min(_world.Cars.Count, latest.Cars.Length); slot++)
        {
            if (slot == Slot) continue;
            var frame = latest.Cars[slot];
            var body = RemotePose(frame, clientTime - latestTime);
            var car = _world.Cars[slot];
            // A ghost lets this player's car through from the step after the predicted demolition; a replay of
            // earlier steps still meets it solid.
            if (_carColliders[slot] is { } collider)
            {
                var solid = _ghostAfter[slot] is not { } after || clientTime <= after + 1e-4;
                if (collider.Enabled != solid) collider.Enabled = solid;
            }
            ArenaWorld.Pose(car.GameObject, body);
            car.ApplyStatus(frame.Status);
            // The step starts from the server's motion: the predicted ball and this player's car feel it.
            if (_carBodies[slot] is { } rigidbody)
            {
                rigidbody.Velocity = body.Velocity;
                rigidbody.AngularVelocity = body.AngularVelocity;
            }
        }
    }

    /// <summary>
    /// This player's car demolished <paramref name="victim"/> in prediction (on contact, after that step's solver,
    /// as on the server): it turns into a ghost rather than blocking the car until the server's demolition arrives.
    /// </summary>
    private void OnDemolitionPredicted(ArcadeCarController victim)
    {
        var slot = _world.SlotOf(victim);
        if (slot >= 0 && slot != Slot) _ghostAfter[slot] = _stepTime;
    }

    /// <summary>A ghost turns solid again once the server shows the car demolished, or after a wait if it never does.</summary>
    private void SettleGhosts(WorldSnapshot latest)
    {
        for (var slot = 0; slot < Math.Min(_ghostAfter.Length, latest.Cars.Length); slot++)
        {
            if (_ghostAfter[slot] is not { } after) continue;
            if (latest.Cars[slot].Status.Has(CarStatusFlags.Demolished) || _client.Now - after > DemolitionConfirmSeconds)
                _ghostAfter[slot] = null;
        }
    }

    /// <summary>The server holds the car (kickoff, wreck, goal replay): it is posed where it is told, not predicted.</summary>
    private static bool IsHeld(in CarStatus status) =>
        status.Has(CarStatusFlags.Frozen) || status.Has(CarStatusFlags.Demolished);

    private static BodyFrame RemotePose(in CarFrame frame, double secondsSinceSnapshot) =>
        IsHeld(frame.Status)
            ? frame.Body
            : BodyExtrapolation.Advance(frame.Body, (float)Math.Clamp(secondsSinceSnapshot, 0.0, MaxExtrapolation));

    /// <summary>A new snapshot moves where the other cars are drawn; carry that jump in their visuals and ease it out.</summary>
    private void SmoothRemoteJumps(WorldSnapshot latest)
    {
        if (_previous is not { } previous || !_clock.HasEstimate) return;
        var now = _client.Now;
        for (var slot = 0; slot < Math.Min(_world.Cars.Count, Math.Min(previous.Cars.Length, latest.Cars.Length)); slot++)
        {
            // A held car snaps to where the server puts it; easing its jumps would only draw it off its pose.
            if (slot == Slot || IsHeld(latest.Cars[slot].Status)) continue;
            var before = RemotePose(previous.Cars[slot], now - _clock.ToClient(previous.Time));
            var after = RemotePose(latest.Cars[slot], now - _clock.ToClient(latest.Time));
            _smoothers[slot].Add(before.Position - after.Position);
        }
    }

    private BodyFrame CarBody() =>
        new(_car.Position, _car.GameObject.WorldRotationQuaternion, _car.Velocity, _car.AngularVelocity);

    private BodyFrame BallBody() => _ball is null
        ? default
        : new BodyFrame(_ball.Position, _ball.GameObject.WorldRotationQuaternion, _ball.Velocity,
                        _ballBody?.AngularVelocity ?? Vector3.Zero);

    /// <summary>
    /// Reads the player's input once per frame, whoever asks first (the car or the prediction), and sends exactly
    /// that input to the server, so both sides simulate the same values.
    /// </summary>
    private sealed class FrameInput : ICarInputSource
    {
        private readonly ICarInputSource _inner;
        private readonly MatchClient _client;
        private ulong _frame = ulong.MaxValue;
        private CarInput _value;

        public FrameInput(ICarInputSource inner, MatchClient client)
        {
            _inner = inner;
            _client = client;
        }

        public CarInput Read()
        {
            var frame = Time.FrameCount;
            if (frame == _frame) return _value;
            _frame = frame;
            _value = _inner.Read();
            _client.SendInput(_value);
            return _value;
        }
    }

    /// <summary>
    /// Shows a car's or the ball's correction gradually: its <c>Visual Root</c> child starts where the body was drawn
    /// and eases onto the corrected body. Jumps over a few metres (respawns, kickoffs) are shown at once.
    /// </summary>
    private sealed class VisualSmoother
    {
        private const float Rate = 12.0f;
        private const float MaxOffset = 3.0f;

        private readonly GameObject _car;
        private readonly GameObject? _visual;
        private readonly Vector3 _rest;
        private Vector3 _offset;
        private bool _displaced;

        public VisualSmoother(GameObject car)
        {
            _car = car;
            _visual = car.FindChild("Visual Root");
            _rest = _visual?.Position ?? Vector3.Zero;
        }

        public void Add(Vector3 worldOffset)
        {
            _offset += worldOffset;
            if (_offset.LengthSquared() > MaxOffset * MaxOffset) _offset = Vector3.Zero;
        }

        public void Update(float deltaTime)
        {
            if (_visual is null || (_offset == Vector3.Zero && !_displaced)) return;
            _offset *= MathF.Exp(-Rate * MathF.Max(deltaTime, 0.0f));
            if (_offset.LengthSquared() < 1e-6f) _offset = Vector3.Zero;
            _displaced = _offset != Vector3.Zero;
            // The visual root sits under the scaled body: turn the world offset into its local space.
            var scale = _car.Scale;
            var local = Vector3.Transform(_offset, Quaternion.Inverse(_car.WorldRotationQuaternion));
            local = new Vector3(local.X / NonZero(scale.X), local.Y / NonZero(scale.Y), local.Z / NonZero(scale.Z));
            _visual.Position = _rest + local;
        }

        private static float NonZero(float value) => MathF.Abs(value) > 1e-4f ? value : 1.0f;
    }
}
