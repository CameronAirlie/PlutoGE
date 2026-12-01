using System;
using System.Linq;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Net;
using RocketLeg.Scripts.Session;

namespace RocketLeg.Scripts.Replay;

/// <summary>
/// Goal replays on this machine. It records the arena as it is shown while the ball is in play and just after a goal
/// (<see cref="ReplayRecording"/>). When the match enters <see cref="MatchPhase.Replay"/> it plays the run-up to the
/// latest goal back on the same entities: cars and ball posed from the recording, each car's <see cref="CarVisuals"/>
/// drawing its recorded state, the chase camera on the scorer in ball cam, and the goal burst again as the ball goes in.
/// <para>
/// It is presentation only and never touches match state. The rules freeze play for the replay, so posing the
/// bodies does not fight the simulation, and the kickoff that follows places everything again. Each machine replays
/// what it showed, so local play, a host and a client work alike; a dedicated server has no use for one.
/// </para>
/// </summary>
public sealed class GoalReplay : IDisposable
{
    // The clip ends this long after the goal: the burst, and the cars carrying on without the ball.
    private const float AfterGoalSeconds = 1.25f;
    // Kept to cover the longest replay with room to spare.
    private const float RecordedSeconds = 15.0f;
    // A clip shorter than the replay (an early goal) plays slower to fill it, but no slower than this.
    private const float MinimumRate = 0.4f;

    private readonly ArenaWorld _world;
    private readonly IMatchState _match;
    private readonly RocketChaseCamera? _camera;
    private readonly GoalExplosion? _explosion;
    private readonly CarVisuals?[] _visuals;
    private readonly ReplayRecording _recording;
    private readonly CarFrame[] _frame;
    // Seconds on this replay's own clock, advanced by every late update.
    private double _now;
    private GoalEvent? _goal;
    private double _goalTime;
    private bool _playing;
    // The moment of the recording being shown, on the same clock as the recording.
    private double _playbackTime;
    private double _clipEnd;
    private float _rate = 1.0f;
    private bool _burstShown;

    public GoalReplay(ArenaWorld world, IMatchState match, RocketChaseCamera? camera, GoalExplosion? explosion)
    {
        _world = world;
        _match = match;
        _camera = camera;
        _explosion = explosion;
        _visuals = world.Cars.Select(car => car.GameObject.GetComponent<CarVisuals>()).ToArray();
        _recording = new ReplayRecording(world.Cars.Count, RecordedSeconds);
        _frame = new CarFrame[world.Cars.Count];
        _match.PhaseChanged += OnPhaseChanged;
        _match.GoalScored += OnGoalScored;
    }

    /// <summary>True while a replay is posing the arena.</summary>
    public bool IsPlaying => _playing;

    /// <summary>
    /// Early in the frame, after the session has applied this frame's network state: poses the arena at the replay's
    /// current moment, so everything that runs later (visuals, camera) sees the replay.
    /// </summary>
    public void Update(float deltaTime)
    {
        if (!_playing) return;
        _playbackTime = Math.Min(_playbackTime + MathF.Max(deltaTime, 0.0f) * _rate, _clipEnd);
        if (!_burstShown && _playbackTime >= _goalTime && _goal is { } goal)
        {
            _burstShown = true;
            _explosion?.Play(goal.Position, goal.Team);
        }
        Pose(_playbackTime);
    }

    /// <summary>Late in the frame, once physics and the session have placed everything: records what is shown.</summary>
    public void LateUpdate(float deltaTime)
    {
        _now += MathF.Max(deltaTime, 0.0f);
        if (_playing || _match.Snapshot.Phase is not (MatchPhase.Playing or MatchPhase.GoalScored)) return;
        for (var slot = 0; slot < _frame.Length; slot++)
        {
            var car = _world.Cars[slot];
            _frame[slot] = new CarFrame(ArenaWorld.BodyOf(car.GameObject, car.Velocity), car.CaptureStatus());
        }
        var ball = _world.Ball is { } live ? ArenaWorld.BodyOf(live.GameObject, live.Velocity) : default;
        _recording.Record(_now, ball, _frame);
    }

    public void Dispose()
    {
        _match.PhaseChanged -= OnPhaseChanged;
        _match.GoalScored -= OnGoalScored;
        Stop();
    }

    private void OnGoalScored(GoalEvent goal)
    {
        _goal = goal;
        _goalTime = _now;
    }

    private void OnPhaseChanged(MatchPhase phase)
    {
        if (phase == MatchPhase.Replay) Start();
        else Stop();
        // Each kickoff starts a new recording: a replay never reaches back across one.
        if (phase == MatchPhase.Countdown)
        {
            _recording.Clear();
            _goal = null;
        }
    }

    private void Start()
    {
        if (_playing || _goal is not { } goal || _recording.IsEmpty) return;
        // The clip fills the replay phase and ends shortly after the goal. After an early goal it starts at the
        // kickoff and plays slower.
        var length = MathF.Max(_match.Snapshot.PhaseSecondsLeft, 0.5f);
        var end = Math.Min(_goalTime + AfterGoalSeconds, _recording.EndTime);
        var start = Math.Max(end - length, _recording.StartTime);
        _rate = (float)Math.Clamp((end - start) / length, MinimumRate, 1.0);
        _playbackTime = start;
        _clipEnd = end;
        _burstShown = false;
        _playing = true;
        Pose(start);
        // After posing, so the camera cuts straight to the replay's first frame.
        var focus = goal.Scorer ?? _match.Car(goal.Team);
        if (focus is not null) _camera?.DirectView(focus.GameObject);
    }

    private void Stop()
    {
        if (!_playing) return;
        _playing = false;
        foreach (var visuals in _visuals) visuals?.ShowLive();
        _camera?.EndDirectedView();
    }

    private void Pose(double time)
    {
        if (!_recording.Sample(time, out var ball, _frame)) return;
        for (var slot = 0; slot < _frame.Length; slot++)
        {
            ArenaWorld.Pose(_world.Cars[slot].GameObject, _frame[slot].Body);
            _visuals[slot]?.ShowRecorded(_frame[slot].Status);
        }
        if (_world.Ball is { } liveBall) ArenaWorld.Pose(liveBall.GameObject, ball);
    }
}
