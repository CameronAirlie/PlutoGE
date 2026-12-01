using System;
using System.Collections.Generic;
using System.Linq;

namespace RocketLeg.Scripts.Session;

public enum SlotOccupant : byte
{
    /// <summary>Nobody drives this car; it sits idle.</summary>
    Open,
    /// <summary>A player on this machine.</summary>
    Local,
    /// <summary>A player on another machine.</summary>
    Remote,
}

/// <summary>Display names for cars, as the HUD should show them.</summary>
public interface IPlayerNames
{
    string NameOf(ArcadeCarController car);
}

/// <summary>One seat in the match: a car and who (if anyone) drives it.</summary>
public sealed class PlayerSlot
{
    internal PlayerSlot(int index, ArcadeCarController car)
    {
        Index = index;
        Car = car;
    }

    public int Index { get; }
    public ArcadeCarController Car { get; }
    public Team Team => Car.Team;
    public SlotOccupant Occupant { get; internal set; }
    public string Name { get; internal set; } = string.Empty;
    /// <summary>The network peer driving this slot on the server; 0 otherwise.</summary>
    public int PeerId { get; internal set; }
    public bool IsOpen => Occupant == SlotOccupant.Open;
}

/// <summary>
/// Who drives which car. Slots follow <see cref="ArenaWorld.Cars"/> order. The session that owns the match fills
/// them (local players, joining clients); a network client mirrors the server's roster.
/// </summary>
public sealed class PlayerRoster : IPlayerNames
{
    private readonly PlayerSlot[] _slots;

    public PlayerRoster(IReadOnlyList<ArcadeCarController> cars)
    {
        _slots = cars.Select((car, index) => new PlayerSlot(index, car)).ToArray();
    }

    public IReadOnlyList<PlayerSlot> Slots => _slots;

    /// <summary>The slot this machine's player 1 drives, if any.</summary>
    public PlayerSlot? LocalSlot => _slots.FirstOrDefault(slot => slot.Occupant == SlotOccupant.Local);

    public int OccupiedCount => _slots.Count(slot => !slot.IsOpen);

    public bool HasOpenSlot => _slots.Any(slot => slot.IsOpen);

    public event Action? Changed;

    public PlayerSlot? FirstOpenSlot() => _slots.FirstOrDefault(slot => slot.IsOpen);

    public PlayerSlot? SlotOfPeer(int peerId) =>
        peerId == 0 ? null : _slots.FirstOrDefault(slot => slot.Occupant == SlotOccupant.Remote && slot.PeerId == peerId);

    public PlayerSlot? SlotOf(ArcadeCarController car) => _slots.FirstOrDefault(slot => slot.Car.EntityId == car.EntityId);

    /// <summary>A player on this machine drives <paramref name="car"/>.</summary>
    public bool IsLocal(ArcadeCarController car) => SlotOf(car)?.Occupant == SlotOccupant.Local;

    public void Assign(PlayerSlot slot, SlotOccupant occupant, string name, int peerId = 0)
    {
        slot.Occupant = occupant;
        slot.Name = name;
        slot.PeerId = occupant == SlotOccupant.Remote ? peerId : 0;
        Changed?.Invoke();
    }

    public void Release(PlayerSlot slot)
    {
        slot.Occupant = SlotOccupant.Open;
        slot.Name = string.Empty;
        slot.PeerId = 0;
        slot.Car.InputSource = NeutralCarInput.Instance;
        Changed?.Invoke();
    }

    public string NameOf(ArcadeCarController car)
    {
        var slot = SlotOf(car);
        return slot is { IsOpen: false } && slot.Name.Length > 0 ? slot.Name : $"{car.Team.DisplayName()} P{car.PlayerNumber}";
    }
}
