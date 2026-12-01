using System;

namespace RocketLeg.Scripts;

/// <summary>
/// The read-only view of a match that presentation (HUD, effects, menus) depends on. The server's
/// <see cref="RocketLegMatch"/> implements it by running the rules; a network client's
/// <see cref="ReplicatedMatch"/> implements it from the server's snapshots, so presenters never need to know which.
/// </summary>
public interface IMatchState
{
    /// <summary>False until there is real match state to show (a client waiting for its first snapshot).</summary>
    bool HasStarted { get; }

    MatchSnapshot Snapshot { get; }

    ArcadeCarController? Car(Team team);

    PlayerStats Stats(ArcadeCarController car);

    event Action<MatchPhase>? PhaseChanged;
    event Action<GoalEvent>? GoalScored;
    event Action<DemolitionEvent>? Demolition;
    event Action<BallPlayEvent>? BallPlay;
}
