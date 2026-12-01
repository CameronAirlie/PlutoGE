using System;
using System.Collections.Generic;
using System.Linq;
using RocketLeg.Scripts.Replay;

namespace RocketLeg.Scripts.Session;

/// <summary>Everyone on one machine: each car is driven by its player number's keyboard and gamepad bindings.</summary>
public sealed class LocalArenaMode : IArenaMode
{
    private readonly ArenaContext _context;

    public LocalArenaMode(ArenaContext context)
    {
        _context = context;
        ReplayFeed = new LiveWorldFeed(context.World);
    }

    public SessionMode Mode => SessionMode.Local;
    public IMatchState Match => _context.Rules;
    public PlayerRoster Roster => _context.Roster;
    public SessionStatus Status => new("LOCAL MATCH");
    public bool CanRestartMatch => true;
    public IReadOnlyList<int> LocalPlayerNumbers => Roster.Slots.Select(slot => slot.Car.PlayerNumber).ToArray();
    public IReplayFeed ReplayFeed { get; }

    public event Action<string>? Ended { add { } remove { } }
    public event Action<string, Team>? Notice { add { } remove { } }

    public void Start()
    {
        foreach (var slot in Roster.Slots)
        {
            Roster.Assign(slot, SlotOccupant.Local, $"{slot.Team.DisplayName()} P{slot.Car.PlayerNumber}");
            slot.Car.InputSource = new ActionMapCarInput(_context.Actions, slot.Car.PlayerNumber);
        }
        // Everyone shares the screen: one press from any of them skips a replay.
        _context.Rules.ReplayVotersNeeded = 1;
    }

    public void RestartMatch() => _context.Rules.Restart();

    public void RequestReplaySkip() => _context.Rules.VoteSkipReplay(0);

    public void Update(float deltaTime)
    {
    }

    public void LateUpdate(float deltaTime)
    {
    }

    public void Dispose()
    {
    }
}
