using System;
using System.Collections.Generic;

namespace RocketLeg.Scripts;

/// <summary>
/// A network client's view of the server's match. It runs no rules: the session feeds it the server's snapshots
/// and events in playback order, and it raises the same events as <see cref="RocketLegMatch"/>.
/// </summary>
public sealed class ReplicatedMatch : IMatchState
{
    private readonly ArcadeCarController?[] _cars;
    private readonly Dictionary<uint, PlayerStats> _stats = new();
    private bool _hasSnapshot;

    /// <param name="cars">The scene's cars in slot order, the order the server's stats arrive in.</param>
    public ReplicatedMatch(IReadOnlyList<ArcadeCarController?> cars)
    {
        _cars = new ArcadeCarController?[cars.Count];
        for (var slot = 0; slot < cars.Count; slot++) _cars[slot] = cars[slot];
    }

    public bool HasStarted => _hasSnapshot;

    public MatchSnapshot Snapshot { get; private set; }

    public event Action<MatchPhase>? PhaseChanged;
    public event Action<GoalEvent>? GoalScored;
    public event Action<DemolitionEvent>? Demolition;
    public event Action<BallPlayEvent>? BallPlay;

    public ArcadeCarController? Car(Team team)
    {
        foreach (var car in _cars)
            if (car is not null && car.Team == team) return car;
        return null;
    }

    public PlayerStats Stats(ArcadeCarController car)
    {
        if (!_stats.TryGetValue(car.EntityId, out var stats)) _stats[car.EntityId] = stats = new PlayerStats();
        return stats;
    }

    /// <summary>Takes the server's state; stats first, so a <see cref="MatchPhase.MatchOver"/> card shows them.</summary>
    public void Apply(in MatchSnapshot snapshot, IReadOnlyList<PlayerStatsData> stats)
    {
        for (var slot = 0; slot < Math.Min(stats.Count, _cars.Length); slot++)
        {
            if (_cars[slot] is not { } car) continue;
            var target = Stats(car);
            target.Goals = stats[slot].Goals;
            target.Demolitions = stats[slot].Demolitions;
            target.Touches = stats[slot].Touches;
            target.Shots = stats[slot].Shots;
            target.Saves = stats[slot].Saves;
        }

        var phaseChanged = !_hasSnapshot || snapshot.Phase != Snapshot.Phase;
        Snapshot = snapshot;
        _hasSnapshot = true;
        if (phaseChanged) PhaseChanged?.Invoke(snapshot.Phase);
    }

    public void RaiseGoal(in GoalEvent goal) => GoalScored?.Invoke(goal);

    public void RaiseDemolition(in DemolitionEvent demolition) => Demolition?.Invoke(demolition);

    public void RaiseBallPlay(in BallPlayEvent play) => BallPlay?.Invoke(play);
}

/// <summary>One player's tallies as they cross the network.</summary>
public readonly record struct PlayerStatsData(int Goals, int Demolitions, int Touches, int Shots = 0, int Saves = 0)
{
    public static PlayerStatsData From(PlayerStats stats) =>
        new(stats.Goals, stats.Demolitions, stats.Touches, stats.Shots, stats.Saves);
}
