using System;

namespace RocketLeg.Scripts.Session;

/// <summary>Everyone on one machine: each car is driven by its player number's keyboard and gamepad bindings.</summary>
public sealed class LocalArenaMode : IArenaMode
{
    private readonly ArenaContext _context;

    public LocalArenaMode(ArenaContext context) => _context = context;

    public SessionMode Mode => SessionMode.Local;
    public IMatchState Match => _context.Rules;
    public PlayerRoster Roster => _context.Roster;
    public SessionStatus Status => new("LOCAL MATCH");
    public bool CanRestartMatch => true;
    public bool CanSkipReplay => true;

    public event Action<string>? Ended { add { } remove { } }
    public event Action<string, Team>? Notice { add { } remove { } }

    public void Start()
    {
        foreach (var slot in Roster.Slots)
        {
            Roster.Assign(slot, SlotOccupant.Local, $"{slot.Team.DisplayName()} P{slot.Car.PlayerNumber}");
            slot.Car.InputSource = new ActionMapCarInput(_context.Actions, slot.Car.PlayerNumber);
        }
    }

    public void RestartMatch() => _context.Rules.Restart();

    public void SkipReplay() => _context.Rules.SkipReplay();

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
