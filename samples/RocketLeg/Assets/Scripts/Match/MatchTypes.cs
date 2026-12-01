namespace RocketLeg.Scripts;

public enum MatchPhase
{
    /// <summary>Cars and ball are frozen at kickoff positions while the count runs.</summary>
    Countdown,
    /// <summary>Live play. The clock waits for the first touch after each kickoff.</summary>
    Playing,
    /// <summary>A goal went in: the ball is gone, cars may keep driving, the clock is stopped.</summary>
    GoalScored,
    MatchOver,
    /// <summary>
    /// After a goal's celebration: play is held (cars and ball frozen) while each machine shows a replay of the
    /// goal. It ends when its time runs out or every player has voted to skip (<see cref="MatchSnapshot.Replay"/>).
    /// </summary>
    Replay,
}

/// <summary>The goal replay's progress while the match is in <see cref="MatchPhase.Replay"/>; default otherwise.</summary>
/// <param name="SecondsRemaining">Time left before the kickoff, if nobody skips.</param>
/// <param name="SkipVotes">Players who have voted to skip.</param>
/// <param name="VotersNeeded">Votes that skip it (every player); 0 when it cannot be skipped.</param>
public readonly record struct ReplayStatus(float SecondsRemaining, int SkipVotes, int VotersNeeded);

/// <summary>A scored goal. <see cref="Scorer"/> is null when nobody touched the ball since kickoff; <see cref="Position"/> is where the ball crossed.</summary>
public readonly record struct GoalEvent(Team Team, ArcadeCarController? Scorer, float BallSpeed, bool OwnGoal, bool Overtime,
                                       System.Numerics.Vector3 Position);

public readonly record struct DemolitionEvent(ArcadeCarController Attacker, ArcadeCarController Victim);

public enum BallPlayKind
{
    /// <summary>A touch that sent the ball on target for the opponent's goal.</summary>
    Shot,
    /// <summary>A touch on a ball that was going into the toucher's own goal.</summary>
    Save,
}

/// <summary>A shot on goal or a save by <see cref="Player"/>.</summary>
public readonly record struct BallPlayEvent(BallPlayKind Kind, ArcadeCarController Player);

/// <summary>Per-car tallies shown on the end-of-match card.</summary>
public sealed class PlayerStats
{
    // Match points, as in the arena games this plays like: the end card ranks players by them.
    public const int GoalPoints = 100;
    public const int SavePoints = 50;
    public const int DemolitionPoints = 25;
    public const int ShotPoints = 20;
    public const int TouchPoints = 2;

    public int Goals { get; set; }
    public int Demolitions { get; set; }
    public int Touches { get; set; }
    public int Shots { get; set; }
    public int Saves { get; set; }

    public int Score => Goals * GoalPoints + Saves * SavePoints + Demolitions * DemolitionPoints + Shots * ShotPoints +
                        Touches * TouchPoints;

    public void Reset() => Goals = Demolitions = Touches = Shots = Saves = 0;
}

/// <summary>Read-only match state a presenter polls each frame.</summary>
/// <param name="ClockSeconds">Regulation time remaining, or time played in overtime.</param>
/// <param name="CountdownSeconds">Seconds left on the kickoff count while in <see cref="MatchPhase.Countdown"/>.</param>
/// <param name="Replay">The goal replay while in <see cref="MatchPhase.Replay"/>.</param>
public readonly record struct MatchSnapshot(
    MatchPhase Phase,
    int BlueScore,
    int OrangeScore,
    float ClockSeconds,
    bool Overtime,
    bool ClockRunning,
    float CountdownSeconds,
    Team? Winner,
    ReplayStatus Replay = default)
{
    public int Score(Team team) => team == Team.Blue ? BlueScore : OrangeScore;
}
