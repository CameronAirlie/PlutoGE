using System;
using System.Collections.Generic;
using RocketLeg.Scripts.Net;

namespace RocketLeg.Scripts.Session;

/// <summary>
/// This machine mirrors a host's match. The ball, the pads and the other cars become replicas posed from
/// interpolated snapshots. This player's own car is predicted (<see cref="LocalCarPredictor"/>): it simulates
/// locally at once and the server's state corrects it. The player's input also goes to the host, which drives the
/// authoritative car. Match events are held until playback reaches the moment they happened, so a goal banner
/// appears as the ball crosses on screen.
/// <para>
/// With <see cref="ArenaContext.ClientPrediction"/> off, the own car is a replica too and answers one round trip
/// plus the playback delay after the input.
/// </para>
/// </summary>
public sealed class ClientArenaMode : IArenaMode
{
    private const int MaxPendingEvents = 64;

    private readonly ArenaContext _context;
    private readonly SessionRequest _request;
    private readonly MatchClient _client;
    private readonly ReplicatedMatch _match;
    private readonly SnapshotTimeline _timeline;
    private readonly List<NetMatchEvent> _pendingEvents = new();
    private ICarInputSource _localInput = NeutralCarInput.Instance;
    private LocalCarPredictor? _predictor;
    private bool _ended;

    /// <param name="seatedClient">A client the menu already connected and seated, or null to connect from here.</param>
    public ClientArenaMode(ArenaContext context, SessionRequest request, MatchClient? seatedClient)
    {
        _context = context;
        _request = request;
        _client = seatedClient ?? new MatchClient();
        _match = new ReplicatedMatch(context.World.Cars);
        _timeline = new SnapshotTimeline(context.InterpolationDelay);
    }

    public SessionMode Mode => SessionMode.Client;
    public IMatchState Match => _match;
    public PlayerRoster Roster => _context.Roster;
    public bool CanRestartMatch => false;

    public SessionStatus Status => _client.State switch
    {
        ClientState.Connecting => new SessionStatus($"CONNECTING TO {_client.Address}"),
        ClientState.Joining => new SessionStatus($"JOINING {_client.Address}"),
        ClientState.Joined when !_timeline.HasSnapshots => new SessionStatus($"ONLINE  ·  {_client.Address}", "WAITING FOR THE HOST"),
        ClientState.Joined => new SessionStatus($"ONLINE  ·  {_client.Address}",
                                                Roster.HasOpenSlot ? "WAITING FOR AN OPPONENT" : null,
                                                _client.RoundTripMilliseconds),
        _ => new SessionStatus("OFFLINE", _client.FailureReason),
    };

    public event Action<string>? Ended;
    public event Action<string, Team>? Notice;

    public void Start()
    {
        _context.World.EnterReplicaMode();
        // The host runs the rules; a local copy would fight the snapshots.
        _context.Rules.Enabled = false;
        _localInput = new ActionMapCarInput(_context.Actions, 1);

        _client.Joined += OnJoined;
        _client.Failed += OnFailed;
        _client.RosterChanged += OnRosterChanged;
        _client.SnapshotReceived += OnSnapshot;
        _client.MatchEventReceived += OnMatchEvent;

        switch (_client.State)
        {
            case ClientState.Idle:
                _client.Connect(_request.Address, _request.Port, _request.PlayerName);
                break;
            case ClientState.Joined:
                OnJoined();
                if (_client.Roster.Length > 0) OnRosterChanged();
                break;
            case ClientState.Failed:
                OnFailed(_client.FailureReason ?? "Not connected.");
                break;
        }
    }

    public void RestartMatch()
    {
    }

    public void Update(float deltaTime)
    {
        _client.Update(deltaTime);
        if (_ended) return;
        if (_predictor is not null)
        {
            _predictor.Update(deltaTime);
        }
        else
        {
            // Read every frame (even before joining) so the input source keeps its press edges.
            var input = _localInput.Read();
            if (_client.State == ClientState.Joined) _client.SendInput(input);
        }

        if (!_timeline.Advance(deltaTime, out var from, out var to, out var amount)) return;
        _context.World.ApplyInterpolated(from, to, amount, _predictor?.Slot ?? -1);
        var discrete = amount < 0.5f ? from : to;
        _match.Apply(discrete.Match, discrete.Stats);
        ReleaseDueEvents();
    }

    public void LateUpdate(float deltaTime) => _predictor?.LateUpdate();

    /// <summary>The own car's prediction, while one runs (diagnostics, HUD).</summary>
    public LocalCarPredictor? Prediction => _predictor;

    public void Dispose()
    {
        _client.Joined -= OnJoined;
        _client.Failed -= OnFailed;
        _client.RosterChanged -= OnRosterChanged;
        _client.SnapshotReceived -= OnSnapshot;
        _client.MatchEventReceived -= OnMatchEvent;
        _client.Dispose();
    }

    private void OnJoined()
    {
        if (_context.ClientPrediction && _predictor is null && _context.World.CarAt(_client.Slot) is { } car)
        {
            _predictor = new LocalCarPredictor(car, _client.Slot, _client, _localInput);
            _context.World.DisableReplicaCollisions(_client.Slot);
        }
        _client.SendReady();
    }

    private void OnSnapshot(WorldSnapshot snapshot)
    {
        _timeline.Add(snapshot);
        _predictor?.OnSnapshot(snapshot);
    }

    private void OnFailed(string reason)
    {
        if (_ended) return;
        _ended = true;
        Ended?.Invoke(reason);
    }

    private void OnRosterChanged()
    {
        var entries = _client.Roster;
        for (var index = 0; index < Roster.Slots.Count; index++)
        {
            var slot = Roster.Slots[index];
            var entry = index < entries.Length ? entries[index] : default;
            var wasOccupied = !slot.IsOpen;
            var previousName = slot.Name;
            if (!entry.Occupied)
            {
                if (wasOccupied) Roster.Release(slot);
                if (wasOccupied && index != _client.Slot) Notice?.Invoke($"{previousName}  LEFT", slot.Team);
                continue;
            }
            var occupant = index == _client.Slot ? SlotOccupant.Local : SlotOccupant.Remote;
            if (wasOccupied && slot.Occupant == occupant && slot.Name == entry.Name) continue;
            Roster.Assign(slot, occupant, entry.Name);
            if (!wasOccupied && occupant == SlotOccupant.Remote) Notice?.Invoke($"{entry.Name}  JOINED", slot.Team);
        }
    }

    private void OnMatchEvent(NetMatchEvent matchEvent)
    {
        if (_pendingEvents.Count >= MaxPendingEvents) _pendingEvents.RemoveAt(0);
        _pendingEvents.Add(matchEvent);
    }

    private void ReleaseDueEvents()
    {
        while (_pendingEvents.Count > 0 && _pendingEvents[0].Time <= _timeline.PlaybackTime)
        {
            var matchEvent = _pendingEvents[0];
            _pendingEvents.RemoveAt(0);
            var actor = _context.World.CarAt(matchEvent.ActorSlot);
            switch (matchEvent.Kind)
            {
                case MatchEventKind.Goal:
                    _match.RaiseGoal(new GoalEvent(matchEvent.Team, actor, matchEvent.BallSpeed, matchEvent.OwnGoal,
                                                   matchEvent.Overtime, matchEvent.Position));
                    break;
                case MatchEventKind.Demolition when actor is not null && _context.World.CarAt(matchEvent.TargetSlot) is { } victim:
                    victim.PlayReplicatedDemolition(actor);
                    _match.RaiseDemolition(new DemolitionEvent(actor, victim));
                    break;
            }
        }
    }
}
