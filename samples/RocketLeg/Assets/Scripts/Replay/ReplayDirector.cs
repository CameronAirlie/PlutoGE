using System;
using System.Linq;
using System.Numerics;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Session;

namespace RocketLeg.Scripts.Replay;

/// <summary>What the HUD needs to know about the goal replay on this machine.</summary>
public interface IReplayView
{
    /// <summary>A replay is on screen.</summary>
    bool IsShowing { get; }
    /// <summary>It is in slow motion (around the goal).</summary>
    bool IsSlowMotion { get; }
    /// <summary>This machine's players have voted to skip it.</summary>
    bool HasVotedToSkip { get; }
}

/// <summary>
/// Goal replays on this machine. While the ball is in play it records what the session's <see cref="IReplayFeed"/>
/// captures. When the match enters <see cref="MatchPhase.Replay"/> it finds the goal in the recording, plans the
/// replay to fit the time the match holds (<see cref="ReplayTimeline"/>), puts the cars and ball on stage
/// (<see cref="ReplayStage"/>) and films it (<see cref="ReplayCamera"/>): ball cam behind the scorer for the
/// build-up (behind the ball when nobody on the scoring team touched it), then a goal-side angle for the
/// slow-motion finish, replaying the goal explosion. A press of jump asks
/// the session to skip it. When the match moves on (time up, or everyone skipped) the world is handed back.
/// <para>
/// It runs the same way in every session: only the feed and the skip request differ, and those come from the
/// <see cref="IArenaMode"/>.
/// </para>
/// </summary>
public sealed class ReplayDirector : IReplayView, IDisposable
{
    // Enough for the longest replay's build-up plus the celebration recorded after the goal.
    private const double RecordSeconds = 14.0;

    private readonly IMatchState _match;
    private readonly ArenaWorld _world;
    private readonly IReplayFeed _feed;
    private readonly ReplayStage _stage;
    private readonly ReplayCamera? _camera;
    private readonly ReplaySkipInput _skipInput;
    private readonly Action _requestSkip;
    private readonly Action<Vector3, Team>? _goalEffect;
    private readonly ReplayBuffer _buffer = new(RecordSeconds);
    private GoalEvent? _lastGoal;
    private ReplayTimeline? _timeline;
    private IReplayShot? _buildUpShot;
    private IReplayShot? _finishShot;
    private Vector3 _goalPosition;
    private Team _scoringTeam;
    private double _playback;
    private bool _attempted;
    private bool _effectPlayed;

    public ReplayDirector(IMatchState match, ArenaWorld world, IReplayFeed feed, ReplayCamera? camera,
                          ReplaySkipInput skipInput, Action requestSkip, Action<Vector3, Team>? goalEffect)
    {
        _match = match;
        _world = world;
        _feed = feed;
        _stage = new ReplayStage(world);
        _camera = camera;
        _skipInput = skipInput;
        _requestSkip = requestSkip;
        _goalEffect = goalEffect;
        _match.GoalScored += OnGoalScored;
    }

    /// <summary>How the replay is paced around the goal.</summary>
    public ReplayPacing Pacing { get; set; } = ReplayPacing.Default;

    public bool IsShowing => _timeline is not null;
    public bool IsSlowMotion => _timeline is { } timeline && timeline.Rate(_playback) < 1.0f;
    public bool HasVotedToSkip { get; private set; }

    /// <summary>Once a frame, after the session has applied this frame's match state.</summary>
    public void Update(float deltaTime)
    {
        var inReplay = _match.HasStarted && _match.Snapshot.Phase == MatchPhase.Replay;
        if (!inReplay)
        {
            if (IsShowing) Stop();
            _attempted = false;
            HasVotedToSkip = false;
            _feed.Collect(_buffer, deltaTime);
            return;
        }

        if (!_attempted)
        {
            _attempted = true;
            TryStart(_match.Snapshot.Replay.SecondsRemaining);
        }
        if (IsShowing) Advance(deltaTime);
        if (!HasVotedToSkip && _skipInput.WasPressed())
        {
            HasVotedToSkip = true;
            _requestSkip();
        }
    }

    public void Dispose()
    {
        _match.GoalScored -= OnGoalScored;
        if (IsShowing) Stop();
    }

    private void OnGoalScored(GoalEvent goal) => _lastGoal = goal;

    /// <summary>Plans the replay of the newest goal recorded; without one (joined after it) there is nothing to show.</summary>
    private void TryStart(float duration)
    {
        if (duration <= 0.0f || !_buffer.TryFindGoal(out var goalTime) || _buffer.Sample(goalTime) is not { } goalFrame) return;
        _timeline = ReplayTimeline.Plan(goalTime, _buffer.StartTime, _buffer.EndTime, duration, Pacing);
        _goalPosition = goalFrame.Ball.Position;
        // The ball crossed the line at +X (blue scored) or -X (orange scored).
        _scoringTeam = _goalPosition.X >= 0.0f ? Team.Blue : Team.Orange;
        _finishShot = new GoalShot(_scoringTeam, _goalPosition.Z >= 0.0f ? 1.0f : -1.0f);
        _buildUpShot = ScorerSlot() is var slot and >= 0 ? new ChaseShot(slot) : new BallShot(_scoringTeam);
        _playback = 0.0;
        _effectPlayed = false;
        _stage.Begin();
        _camera?.Begin();
        Debug.Log($"[RocketLeg] Goal replay: {_timeline.Duration:0.0} s, {goalTime - _timeline.StartTime:0.0} s of build-up.");
        Advance(0.0f);
    }

    private void Advance(float deltaTime)
    {
        var timeline = _timeline!;
        _playback += deltaTime;
        var recorded = timeline.RecordedTime(_playback);
        if (_buffer.Sample(recorded) is not { } frame) return;
        _stage.Show(frame);
        if (!_effectPlayed && recorded >= timeline.GoalTime)
        {
            _effectPlayed = true;
            _goalEffect?.Invoke(_goalPosition, _scoringTeam);
        }
        var finishing = recorded >= timeline.GoalTime - Pacing.SlowLead;
        _camera?.Show(frame, finishing ? _finishShot! : _buildUpShot!, _finishShot!, deltaTime);
    }

    private void Stop()
    {
        _timeline = null;
        _stage.End();
        _camera?.End();
        // The next goal is recorded from scratch; this one is never shown twice.
        _buffer.Clear();
    }

    /// <summary>The scorer's car, if the goal event that came with this replay named one.</summary>
    private int ScorerSlot() => _lastGoal is { Scorer: { } scorer } goal && !goal.OwnGoal ? _world.SlotOf(scorer) : -1;
}

/// <summary>The press that votes to skip a replay: jump, from any of this machine's players.</summary>
public sealed class ReplaySkipInput
{
    private readonly InputActionMap? _actions;
    private readonly string[] _jumpActions;

    /// <param name="playerNumbers">The local players' control sets (<c>P1</c>, <c>P2</c>...) to listen to.</param>
    public ReplaySkipInput(InputActionMap? actions, params int[] playerNumbers)
    {
        _actions = actions;
        _jumpActions = playerNumbers.Distinct().Select(number => $"P{Math.Max(number, 1)}Jump").ToArray();
    }

    public bool WasPressed()
    {
        if (_actions is null || PlayerInputGate.IsBlocked) return false;
        foreach (var action in _jumpActions)
            if (_actions.WasPressed(action)) return true;
        return false;
    }
}
