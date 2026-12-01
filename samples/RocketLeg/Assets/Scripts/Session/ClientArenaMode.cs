using System;
using System.Collections.Generic;
using RocketLeg.Scripts.Net;
using RocketLeg.Scripts.Replay;

namespace RocketLeg.Scripts.Session;

/// <summary>
/// This machine mirrors a host's match; the host runs the rules and its snapshots are authoritative. The player's
/// input goes to the host, which drives the authoritative car.
/// <para>
/// With <see cref="ArenaContext.ClientPrediction"/> (the default), the world is shown in the present:
/// <see cref="RollbackPrediction"/> simulates this player's car and the ball locally and rolls them back to the
/// host's state when they diverge, and the other cars are extrapolated. Match state and events apply as soon as
/// the snapshot that reflects them is reconciled.
/// </para>
/// <para>
/// Without it, every car, the ball and the pads are replicas played back from interpolated snapshots a little in the
/// past, and events are held until playback reaches the moment they happened. The own car then answers one round
/// trip plus the playback delay after the input.
/// </para>
/// <para>
/// Goal replays are recorded from the host's snapshots. While the match is in <see cref="MatchPhase.Replay"/> the
/// world is left to the replay: snapshots still update the match, but nothing poses the cars or ball.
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
    private readonly SnapshotReplayFeed _replayFeed = new();
    private ICarInputSource _localInput = NeutralCarInput.Instance;
    private RollbackPrediction? _prediction;
    private WorldSnapshot? _latest;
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
    public IReadOnlyList<int> LocalPlayerNumbers { get; } = new[] { 1 };
    public IReplayFeed ReplayFeed => _replayFeed;

    public SessionStatus Status => _client.State switch
    {
        ClientState.Connecting => new SessionStatus($"CONNECTING TO {_client.Address}"),
        ClientState.Joining => new SessionStatus($"JOINING {_client.Address}"),
        ClientState.Joined when _latest is null => new SessionStatus($"ONLINE  ·  {_client.Address}", "WAITING FOR THE HOST"),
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

    public void RequestReplaySkip() => _client.SendReplaySkip();

    public void Update(float deltaTime)
    {
        _client.Update(deltaTime);
        if (_ended) return;
        if (_prediction is not null)
        {
            // A replay owns the world: keep sending input, but leave the cars and ball where it poses them.
            _prediction.Update(deltaTime, poseWorld: _latest?.Match.Phase != MatchPhase.Replay);
            if (_latest is not { } latest) return;
            _context.World.ApplyPads(latest);
            _match.Apply(latest.Match, latest.Stats);
            ReleaseDueEvents(latest.Time);
            return;
        }

        // Read every frame (even before joining) so the input source keeps its press edges.
        var input = _localInput.Read();
        if (_client.State == ClientState.Joined) _client.SendInput(input);
        if (!_timeline.Advance(deltaTime, out var from, out var to, out var amount)) return;
        var discrete = amount < 0.5f ? from : to;
        if (discrete.Match.Phase != MatchPhase.Replay) _context.World.ApplyInterpolated(from, to, amount);
        _match.Apply(discrete.Match, discrete.Stats);
        ReleaseDueEvents(_timeline.PlaybackTime);
    }

    public void LateUpdate(float deltaTime)
    {
    }

    /// <summary>The rollback prediction, while one runs (diagnostics).</summary>
    public RollbackPrediction? Prediction => _prediction;

    public void Dispose()
    {
        _client.Joined -= OnJoined;
        _client.Failed -= OnFailed;
        _client.RosterChanged -= OnRosterChanged;
        _client.SnapshotReceived -= OnSnapshot;
        _client.MatchEventReceived -= OnMatchEvent;
        _prediction?.Dispose();
        _client.Dispose();
    }

    private void OnJoined()
    {
        if (_context.ClientPrediction && _prediction is null && _context.World.CarAt(_client.Slot) is not null)
            _prediction = new RollbackPrediction(_context.World, _client.Slot, _client, _localInput);
        _client.SendReady();
    }

    private void OnSnapshot(WorldSnapshot snapshot)
    {
        _latest = snapshot;
        _replayFeed.Push(snapshot);
        if (_prediction is not null) _prediction.OnSnapshot(snapshot);
        else _timeline.Add(snapshot);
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

    /// <summary>Plays the events stamped at or before <paramref name="serverTime"/>, whose snapshot is now shown.</summary>
    private void ReleaseDueEvents(double serverTime)
    {
        while (_pendingEvents.Count > 0 && _pendingEvents[0].Time <= serverTime)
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
                case MatchEventKind.Shot when actor is not null:
                    _match.RaiseBallPlay(new BallPlayEvent(BallPlayKind.Shot, actor));
                    break;
                case MatchEventKind.Save when actor is not null:
                    _match.RaiseBallPlay(new BallPlayEvent(BallPlayKind.Save, actor));
                    break;
            }
        }
    }
}
