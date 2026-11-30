using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Session;

namespace RocketLeg.Scripts.Net;

/// <summary>
/// Client-side prediction for this player's car. The car simulates locally with real physics and the player's
/// input, so it answers at once instead of a round trip later; the server stays authoritative and its state
/// steers the local car back whenever they disagree.
/// <para>
/// Each input carries a sequence number, and each snapshot says which input the server last received for this car
/// and how long it has been applying it. The client's own state at that same moment is its send time plus that
/// age, which cancels the network latency without synchronised clocks. <see cref="PredictionCorrector"/> compares
/// the two: small errors blend out over about a tenth of a second, large ones (a contact the server resolved
/// differently, such as a ball hit) snap.
/// </para>
/// <para>
/// The engine cannot rewind and re-step a single body, so instead of replaying inputs the error is carried forward
/// as an offset; for the small differences prediction deals with, the result is close to a replay. While the
/// server holds the car (kickoff freeze, demolished, match over) it follows the server's newest state instead, and
/// prediction resumes from that state when the car is released.
/// </para>
/// </summary>
public sealed class LocalCarPredictor
{
    private readonly ArcadeCarController _car;
    private readonly MatchClient _client;
    private readonly FrameInput _input;
    private readonly PredictionCorrector _corrector = new();

    public LocalCarPredictor(ArcadeCarController car, int slot, MatchClient client, ICarInputSource localInput)
    {
        _car = car;
        Slot = slot;
        _client = client;
        _input = new FrameInput(localInput, client);
        // Demolitions are the server's call; a local guess would hide a car the server left alone.
        _car.CanDemolish = false;
    }

    public int Slot { get; }

    /// <summary>True while the car simulates locally; false while it follows the server (frozen, demolished).</summary>
    public bool IsPredicting { get; private set; }

    /// <summary>Size of the latest measured position error in metres, for diagnostics.</summary>
    public float LastError { get; private set; }

    /// <summary>
    /// Early in the frame: reads and sends this frame's input (even while the server holds the car, so presses
    /// made during the kickoff count reach it) and blends out part of the pending correction.
    /// </summary>
    public void Update(float deltaTime)
    {
        _input.Read();
        if (IsPredicting) Apply(_corrector.Step(deltaTime));
    }

    /// <summary>Late in the frame: records where the car is now, for comparing with later snapshots.</summary>
    public void LateUpdate()
    {
        if (IsPredicting) _corrector.Record(_client.Now, CurrentState());
    }

    /// <summary>Takes each snapshot as it arrives (the newest state, not the delayed playback).</summary>
    public void OnSnapshot(WorldSnapshot snapshot)
    {
        if (Slot >= snapshot.Cars.Length) return;
        var frame = snapshot.Cars[Slot];
        if (frame.Status.Has(CarStatusFlags.Frozen) || frame.Status.Has(CarStatusFlags.Demolished))
        {
            if (IsPredicting) StopPredicting();
            ArenaWorld.Pose(_car.GameObject, frame.Body);
            _car.ApplyStatus(frame.Status);
            return;
        }
        if (!IsPredicting)
        {
            StartPredicting(frame);
            return;
        }
        if (!_client.TryGetInputSendTime(frame.InputSequence, out var sentAt)) return;
        var server = new PredictedState(frame.Body.Position, frame.Body.Rotation, frame.Body.Velocity,
                                        frame.Body.AngularVelocity, frame.Status.Boost);
        if (!_corrector.Reconcile(sentAt + frame.InputAge, server, out var immediate, out var error)) return;
        LastError = error;
        Apply(immediate);
    }

    private void StartPredicting(in CarFrame frame)
    {
        ArenaWorld.Pose(_car.GameObject, frame.Body);
        _car.ResumeSimulation(frame.Status, frame.Body.Velocity, frame.Body.AngularVelocity);
        _car.InputSource = _input;
        _corrector.Clear();
        IsPredicting = true;
    }

    private void StopPredicting()
    {
        _car.EnterReplicaMode();
        _corrector.Clear();
        IsPredicting = false;
    }

    private void Apply(in StateCorrection correction)
    {
        if (correction.IsNegligible) return;
        _car.Nudge(correction.Position, correction.Rotation, correction.Velocity, correction.AngularVelocity);
        if (correction.Boost != 0.0f) _car.CorrectBoost(correction.Boost);
        _corrector.Shift(correction);
    }

    private PredictedState CurrentState() =>
        new(_car.Position, _car.GameObject.WorldRotationQuaternion, _car.Velocity, _car.AngularVelocity, _car.BoostAmount);

    /// <summary>
    /// Reads the player's input once per frame, whoever asks first (the car or the predictor), and sends exactly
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
}
