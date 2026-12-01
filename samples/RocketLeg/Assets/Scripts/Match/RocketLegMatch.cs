using System;
using System.Collections.Generic;
using System.Numerics;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts;

/// <summary>
/// Owns the rules of a timed match: kickoff countdowns, the clock (which waits
/// for the first touch after each kickoff), goals, golden-goal overtime,
/// demolition respawns and per-car stats, including shots on goal and saves
/// (<see cref="GoalPrediction"/>). After each goal's celebration it holds
/// play for a goal replay (<see cref="MatchPhase.Replay"/>), which every
/// player can vote to skip. It has no UI or input; presenters
/// read it through <see cref="IMatchState"/>, and the session decides who may
/// <see cref="Restart"/> it. It only runs where the match is simulated (local
/// play and the server); network clients disable it.
/// </summary>
public sealed class RocketLegMatch : ScriptBehaviour, IMatchState
{
    [SerializedField] private GameObject? ball;
    [SerializedField] private GameObject? blueCar;
    [SerializedField] private GameObject? orangeCar;
    [SerializedField] private float matchSeconds = 300.0f;
    [SerializedField] private float countdownSeconds = 3.0f;
    [SerializedField] private float celebrationSeconds = 3.0f;
    // How long play is held for a goal replay after the celebration; 0 turns replays off.
    [SerializedField] private float goalReplaySeconds = 7.0f;

    private static readonly Vector3 BallParking = new(0.0f, 200.0f, 0.0f);
    // A touch is judged as a shot once the hit has played out: its hit assist lands on the step after the contact.
    private const float ShotCheckDelay = 0.1f;

    private readonly Dictionary<uint, PlayerStats> _stats = new();
    private readonly Random _random = new();
    private RocketBall? _ball;
    private ArcadeCarController? _blue;
    private ArcadeCarController? _orange;
    private MatchPhase _phase = MatchPhase.Countdown;
    private int _blueScore;
    private int _orangeScore;
    private float _clock;
    private bool _overtime;
    private bool _clockRunning;
    private float _phaseTimer;
    private int _respawnSlot;
    private bool _resetPending;
    private Team? _winner;
    private ArcadeCarController? _lastToucher;
    private ArcadeCarController? _pendingShooter;
    private float _shotCheckTimer;
    private bool _lastTouchWasShot;
    private readonly ReplaySkipVote _skipVote = new();

    public bool HasStarted => _ball is not null && !_resetPending;

    public MatchSnapshot Snapshot => new(_phase, _blueScore, _orangeScore, _clock, _overtime, _clockRunning,
                                         _phase == MatchPhase.Countdown ? MathF.Max(_phaseTimer, 0.0f) : 0.0f, _winner,
                                         _phase == MatchPhase.Replay
                                             ? new ReplayStatus(MathF.Max(_phaseTimer, 0.0f), _skipVote.Votes, _skipVote.VotersNeeded)
                                             : default);

    /// <summary>Goal replays are held for this long after each celebration; 0 turns them off.</summary>
    public float GoalReplaySeconds
    {
        get => MathF.Max(goalReplaySeconds, 0.0f);
        set => goalReplaySeconds = MathF.Max(value, 0.0f);
    }

    /// <summary>
    /// The players whose votes skip a replay (the session counts them: everyone playing, on every machine);
    /// 0 lets replays only run out.
    /// </summary>
    public int ReplayVotersNeeded
    {
        get => _skipVote.VotersNeeded;
        set => _skipVote.VotersNeeded = Math.Max(value, 0);
    }

    public event Action<MatchPhase>? PhaseChanged;
    public event Action<GoalEvent>? GoalScored;
    public event Action<DemolitionEvent>? Demolition;
    public event Action<BallPlayEvent>? BallPlay;

    public ArcadeCarController? Car(Team team) => team == Team.Blue ? _blue : _orange;

    public PlayerStats Stats(ArcadeCarController car)
    {
        if (!_stats.TryGetValue(car.EntityId, out var stats)) _stats[car.EntityId] = stats = new PlayerStats();
        return stats;
    }

    /// <summary>Starts a fresh match (scores, stats and clock reset) with a kickoff on the next update.</summary>
    public void Restart() => _resetPending = true;

    /// <summary>
    /// <paramref name="voter"/> (a roster slot) votes to skip the goal replay being shown; it ends once every player
    /// has. Ignored outside <see cref="MatchPhase.Replay"/>.
    /// </summary>
    public void VoteSkipReplay(int voter)
    {
        if (_phase != MatchPhase.Replay || !_skipVote.Vote(voter)) return;
        if (_skipVote.Passed) AfterReplay();
    }

    public override void OnCreate()
    {
        ball ??= GameObject.Find("Ball");
        blueCar ??= GameObject.Find("Blue Car");
        orangeCar ??= GameObject.Find("Orange Car");
        _ball = ball?.GetComponent<RocketBall>();
        _blue = blueCar?.GetComponent<ArcadeCarController>();
        _orange = orangeCar?.GetComponent<ArcadeCarController>();
        if (_ball is null || _blue is null || _orange is null)
        {
            Debug.LogError("RocketLegMatch could not find the Ball, Blue Car and Orange Car scripts.");
            return;
        }

        _ball.Touched += OnBallTouched;
        _blue.Demolished += attacker => OnDemolished(attacker, _blue);
        _orange.Demolished += attacker => OnDemolished(attacker, _orange);
        // Other scripts' OnCreate may not have run yet (cars need their
        // rigidbodies to freeze), so the first kickoff waits for OnUpdate.
        _resetPending = true;
    }

    public override void OnDestroy()
    {
        if (_ball is not null) _ball.Touched -= OnBallTouched;
    }

    public override void OnUpdate(float deltaTime)
    {
        if (_ball is null) return;
        if (_resetPending)
        {
            ResetMatch();
            return;
        }

        switch (_phase)
        {
            case MatchPhase.Countdown:
                _phaseTimer -= deltaTime;
                if (_phaseTimer <= 0.0f)
                {
                    SetFrozen(false);
                    SetPhase(MatchPhase.Playing);
                }
                break;
            case MatchPhase.Playing:
                UpdateClock(deltaTime);
                if (_phase == MatchPhase.Playing) DetectGoal();
                if (_phase == MatchPhase.Playing) JudgeShot(deltaTime);
                break;
            case MatchPhase.GoalScored:
                _phaseTimer -= deltaTime;
                if (_phaseTimer > 0.0f) break;
                if (GoalReplaySeconds > 0.0f) StartReplay();
                else AfterGoal();
                break;
            case MatchPhase.Replay:
                _phaseTimer -= deltaTime;
                if (_phaseTimer <= 0.0f) AfterReplay();
                break;
        }
    }

    private void UpdateClock(float deltaTime)
    {
        // Contact events need real penetration, so a gentle first push can go
        // unreported; a moving ball means the kickoff was touched either way.
        if (!_clockRunning && _ball!.Velocity.LengthSquared() > 1.0f) _clockRunning = true;
        if (!_clockRunning) return;
        if (_overtime)
        {
            _clock += deltaTime;
            return;
        }

        _clock = MathF.Max(0.0f, _clock - deltaTime);
        // At 0:00 play continues until the ball next touches the floor.
        if (_clock > 0.0f || _ball!.Position.Y > _ball.Radius + 0.25f) return;
        if (_blueScore == _orangeScore) StartOvertime();
        else EndMatch();
    }

    private void DetectGoal()
    {
        var position = _ball!.Position;
        var radius = _ball.Radius;
        // Goal mouths are the planes x = +/-GoalLine; the whole ball must cross.
        if (MathF.Abs(position.Z) > ArenaLayout.GoalHalfWidth || position.Y > ArenaLayout.GoalHeight) return;
        if (position.X > ArenaLayout.GoalLine + radius) ScoreGoal(Team.Blue);
        else if (position.X < -ArenaLayout.GoalLine - radius) ScoreGoal(Team.Orange);
    }

    private void ScoreGoal(Team team)
    {
        if (team == Team.Blue) _blueScore++;
        else _orangeScore++;

        var scorer = _ball!.LastTouch;
        var ownGoal = scorer is not null && scorer.Team != team;
        if (scorer is not null && !ownGoal)
        {
            Stats(scorer).Goals++;
            // Every goal was a shot, including one that went in before the shot was judged.
            if (!_lastTouchWasShot) Stats(scorer).Shots++;
        }
        _pendingShooter = null;
        var position = _ball.Position;
        var speed = _ball.Velocity.Length();

        // The ball leaves play; cars keep driving through the celebration.
        _ball.SetFrozen(true);
        _ball.ResetBall(BallParking);
        _clockRunning = false;
        _phaseTimer = MathF.Max(celebrationSeconds, 0.0f);
        SetPhase(MatchPhase.GoalScored);
        GoalScored?.Invoke(new GoalEvent(team, scorer, speed, ownGoal, _overtime, position));
    }

    /// <summary>Holds play while the goal is replayed: everything stands still until the kickoff.</summary>
    private void StartReplay()
    {
        SetFrozen(true);
        _skipVote.Clear();
        _phaseTimer = GoalReplaySeconds;
        SetPhase(MatchPhase.Replay);
    }

    private void AfterReplay()
    {
        _skipVote.Clear();
        AfterGoal();
    }

    private void AfterGoal()
    {
        if (_overtime || (_clock <= 0.0f && _blueScore != _orangeScore)) EndMatch();
        else if (_clock <= 0.0f) StartOvertime();
        else StartKickoff();
    }

    private void StartOvertime()
    {
        _overtime = true;
        _clock = 0.0f;
        StartKickoff();
    }

    private void StartKickoff()
    {
        SetFrozen(true);
        _ball!.ResetBall(new Vector3(0.0f, _ball.Radius + 0.05f, 0.0f));
        var slot = _random.Next(KickoffLayout.KickoffCount);
        PlaceForKickoff(_blue!, slot);
        PlaceForKickoff(_orange!, slot);
        foreach (var pad in GameObject.FindByTag("boost-pad")) pad.GetComponent<BoostPad>()?.ResetPad();
        _clockRunning = false;
        _lastToucher = null;
        _pendingShooter = null;
        _lastTouchWasShot = false;
        _phaseTimer = MathF.Max(countdownSeconds, 0.0f);
        SetPhase(MatchPhase.Countdown);
    }

    private void PlaceForKickoff(ArcadeCarController car, int slot)
    {
        var (position, rotation) = KickoffLayout.Kickoff(car.Team, slot);
        car.ResetCar(position, rotation);
        (car.RespawnPosition, car.RespawnRotation) = KickoffLayout.Respawn(car.Team, _respawnSlot);
    }

    private void ResetMatch()
    {
        _blueScore = 0;
        _orangeScore = 0;
        _overtime = false;
        _winner = null;
        _resetPending = false;
        _clock = MathF.Max(matchSeconds, 1.0f);
        foreach (var stats in _stats.Values) stats.Reset();
        StartKickoff();
    }

    private void EndMatch()
    {
        _winner = _blueScore > _orangeScore ? Team.Blue : _orangeScore > _blueScore ? Team.Orange : null;
        _clockRunning = false;
        SetFrozen(true);
        SetPhase(MatchPhase.MatchOver);
    }

    private void OnBallTouched(ArcadeCarController car, float closingSpeed)
    {
        if (_phase != MatchPhase.Playing) return;
        Stats(car).Touches++;
        _clockRunning = true;

        // A save: the ball the opponent (or nobody) last played was going into this car's own goal.
        var ball = _ball!;
        if (_lastToucher != car && GoalPrediction.IsOnTarget(ball.Position, ball.PreContactVelocity, ball.Radius, car.Team))
        {
            Stats(car).Saves++;
            BallPlay?.Invoke(new BallPlayEvent(BallPlayKind.Save, car));
        }
        _lastToucher = car;
        _lastTouchWasShot = false;
        _pendingShooter = car;
        _shotCheckTimer = ShotCheckDelay;
    }

    /// <summary>A shot: shortly after a touch, the ball is on target for the opponent's goal.</summary>
    private void JudgeShot(float deltaTime)
    {
        if (_pendingShooter is not { } shooter) return;
        _shotCheckTimer -= deltaTime;
        if (_shotCheckTimer > 0.0f) return;
        _pendingShooter = null;
        var ball = _ball!;
        if (ball.LastTouch != shooter || !GoalPrediction.IsOnTarget(ball.Position, ball.Velocity, ball.Radius, shooter.Team.Opponent()))
            return;
        _lastTouchWasShot = true;
        Stats(shooter).Shots++;
        BallPlay?.Invoke(new BallPlayEvent(BallPlayKind.Shot, shooter));
    }

    private void OnDemolished(ArcadeCarController attacker, ArcadeCarController victim)
    {
        (victim.RespawnPosition, victim.RespawnRotation) = KickoffLayout.Respawn(victim.Team, ++_respawnSlot);
        if (_phase == MatchPhase.Playing || _phase == MatchPhase.GoalScored) Stats(attacker).Demolitions++;
        Demolition?.Invoke(new DemolitionEvent(attacker, victim));
    }

    private void SetFrozen(bool frozen)
    {
        _ball?.SetFrozen(frozen);
        _blue?.SetFrozen(frozen);
        _orange?.SetFrozen(frozen);
    }

    private void SetPhase(MatchPhase phase)
    {
        _phase = phase;
        PhaseChanged?.Invoke(phase);
    }
}
