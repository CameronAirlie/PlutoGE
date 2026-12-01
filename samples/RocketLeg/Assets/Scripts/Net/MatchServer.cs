using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using PlutoGE.ScriptCore;
using PlutoGE.ScriptCore.Networking;
using RocketLeg.Scripts.Session;

namespace RocketLeg.Scripts.Net;

/// <summary>
/// The authoritative side of an online match. It accepts clients, seats them in open roster slots, drives their
/// cars from the input they send, and streams <see cref="WorldSnapshot"/>s and match events back. The match itself
/// keeps running in <see cref="RocketLegMatch"/>; this class only moves state across the wire.
/// <para>
/// Call <see cref="Update"/> early in the frame (receive) and <see cref="Publish"/> late (send), both on the game thread.
/// </para>
/// </summary>
public sealed class MatchServer : IDisposable
{
    // Only guards against idle sockets: a client's first frames can stall for seconds while shaders compile.
    private const float HelloTimeoutSeconds = 15.0f;
    private const float RejectGraceSeconds = 1.0f;
    // A few connections beyond the seats, so latecomers hear "match is full" instead of a silent close.
    private const int ExtraConnections = 4;
    // Flow control: a client that has not acknowledged a snapshot for this long (loading, a long hitch) gets no more
    // until it catches up, so its receive queue cannot overflow and drop the connection.
    private const float MaxUnacknowledgedSeconds = 2.0f;

    private sealed class Peer
    {
        public required int Id { get; init; }
        public PlayerSlot? Slot { get; set; }
        public RemoteCarInput? Input { get; set; }
        public bool Ready { get; set; }
        public uint AckedTick { get; set; }
        public uint InputSequence { get; set; }
        public float? RoundTripMs { get; set; }
        public double InputReceivedAt { get; set; }
        public float Age { get; set; }
        public float? CloseIn { get; set; }
    }

    private readonly NetworkServer _transport;
    private readonly ArenaWorld _world;
    private readonly PlayerRoster _roster;
    private readonly IMatchState _match;
    private readonly Dictionary<int, Peer> _peers = new();
    private readonly PacketWriter _writer = new(512);
    private readonly ushort _snapshotRate;
    private double _time;
    private float _sinceSnapshot;
    private uint _tick;
    private bool _rosterDirty;
    private bool _disposed;

    public MatchServer(ArenaWorld world, PlayerRoster roster, IMatchState match, int snapshotRate)
    {
        _world = world;
        _roster = roster;
        _match = match;
        _snapshotRate = (ushort)Math.Clamp(snapshotRate, 10, 120);
        _transport = new NetworkServer
        {
            MaxClients = roster.Slots.Count + ExtraConnections,
            MaxPayloadSize = NetProtocol.MaxPayloadBytes,
        };
        _transport.ClientConnected += OnConnected;
        _transport.ClientDisconnected += OnDisconnected;
        _transport.MessageReceived += OnMessage;
        _transport.Error += exception => Debug.LogWarning($"[RocketLeg] Network error: {exception.Message}");
        _roster.Changed += MarkRosterDirty;
        _match.GoalScored += OnGoal;
        _match.Demolition += OnDemolition;
        _match.BallPlay += OnBallPlay;
    }

    public ushort Port { get; private set; }
    public bool IsRunning => _transport.IsRunning;
    /// <summary>Clients seated and playing.</summary>
    public int RemotePlayerCount => _peers.Values.Count(peer => peer.Slot is not null && peer.Ready);

    /// <summary>The ping each playing client last reported, by roster slot.</summary>
    public IEnumerable<(PlayerSlot Slot, float RoundTripMs)> PlayerPings() =>
        _peers.Values.Where(peer => peer is { Ready: true, Slot: not null, RoundTripMs: not null })
            .Select(peer => (peer.Slot!, peer.RoundTripMs!.Value));

    /// <summary>A client finished loading the arena and is driving its car.</summary>
    public event Action<PlayerSlot>? PlayerJoined;
    /// <summary>A seated client left (or dropped); its slot is open again.</summary>
    public event Action<PlayerSlot, string>? PlayerLeft;
    /// <summary>A playing client voted to skip the goal replay.</summary>
    public event Action<PlayerSlot>? ReplaySkipRequested;

    /// <summary>Starts listening. Throws (for example <see cref="System.Net.Sockets.SocketException"/>) if the port is taken.</summary>
    public void Start(ushort port, string bindAddress = "0.0.0.0")
    {
        _transport.Start(port, bindAddress: bindAddress);
        Port = port;
        Debug.Log($"[RocketLeg] Hosting on port {port} ({_roster.Slots.Count} seats, {_snapshotRate} snapshots/s).");
    }

    /// <summary>Receives messages, expires stale input and closes peers that never introduced themselves.</summary>
    public void Update(float deltaTime)
    {
        if (_disposed) return;
        _time += deltaTime;
        _transport.Poll();

        foreach (var peer in _peers.Values.ToArray())
        {
            peer.Age += deltaTime;
            peer.Input?.Update(deltaTime);
            if (peer.CloseIn is { } closeIn)
            {
                peer.CloseIn = closeIn - deltaTime;
                if (peer.CloseIn <= 0.0f) _transport.Disconnect(peer.Id);
            }
            else if (peer.Slot is null && peer.Age > HelloTimeoutSeconds)
            {
                Reject(peer, "Timed out joining: the host heard nothing from your game.");
            }
        }
    }

    /// <summary>Sends the roster when it changed and a snapshot when one is due.</summary>
    public void Publish(float deltaTime)
    {
        if (_disposed) return;
        if (_rosterDirty)
        {
            _rosterDirty = false;
            BuildRoster();
            SendToReady(NetChannel.Roster);
        }

        _sinceSnapshot += deltaTime;
        var interval = 1.0f / _snapshotRate;
        if (_sinceSnapshot < interval) return;
        // Never burst to catch up after a hitch: the next snapshot supersedes the missed ones.
        _sinceSnapshot = MathF.Min(_sinceSnapshot - interval, interval);
        var behindLimit = (uint)MathF.Ceiling(MaxUnacknowledgedSeconds * _snapshotRate);
        if (!_peers.Values.Any(peer => peer.Ready && _tick - peer.AckedTick <= behindLimit)) return;
        var snapshot = _world.Capture(_match, ++_tick, _time);
        // Echo each driver's last input and how long it has been applied, for client-side prediction.
        foreach (var peer in _peers.Values)
            if (peer.Slot is { } slot && slot.Index < snapshot.Cars.Length && peer.InputSequence != 0)
                snapshot.Cars[slot.Index] = snapshot.Cars[slot.Index] with
                {
                    InputSequence = peer.InputSequence,
                    InputAge = (float)(_time - peer.InputReceivedAt),
                };
        snapshot.Write(_writer.Reset());
        SendToReady(NetChannel.Snapshot, peer => _tick - peer.AckedTick <= behindLimit + 1);
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        _roster.Changed -= MarkRosterDirty;
        _match.GoalScored -= OnGoal;
        _match.Demolition -= OnDemolition;
        _match.BallPlay -= OnBallPlay;
        foreach (var peer in _peers.Values)
            if (peer.Slot is { } slot) _roster.Release(slot);
        _peers.Clear();
        _transport.Dispose();
    }

    private void OnConnected(int peerId) => _peers[peerId] = new Peer { Id = peerId };

    private void OnDisconnected(int peerId)
    {
        if (!_peers.Remove(peerId, out var peer) || peer.Slot is not { } slot) return;
        var name = slot.Name;
        _roster.Release(slot);
        Debug.Log($"[RocketLeg] {name} left (slot {slot.Index}).");
        if (peer.Ready) PlayerLeft?.Invoke(slot, name);
    }

    private void OnMessage(NetworkMessage message)
    {
        if (!_peers.TryGetValue(message.PeerId, out var peer) || peer.CloseIn is not null) return;
        try
        {
            switch (message.Channel)
            {
                case NetChannel.Hello when peer.Slot is null:
                    OnHello(peer, HelloMessage.Read(message.Payload.Span));
                    break;
                case NetChannel.Ready when peer.Slot is not null && !peer.Ready:
                    OnReady(peer);
                    break;
                case NetChannel.Input when peer.Slot is not null:
                    var input = InputMessage.Read(message.Payload.Span);
                    peer.Input?.Receive(input.Input);
                    if (input.AckTick <= _tick) peer.AckedTick = Math.Max(peer.AckedTick, input.AckTick);
                    if (input.Sequence > peer.InputSequence)
                    {
                        peer.InputSequence = input.Sequence;
                        peer.InputReceivedAt = _time;
                    }
                    break;
                case NetChannel.ReplaySkip when peer is { Ready: true, Slot: { } votingSlot }:
                    if (!message.Payload.IsEmpty) throw new InvalidDataException("Unexpected replay skip payload.");
                    ReplaySkipRequested?.Invoke(votingSlot);
                    break;
                case NetChannel.Ping:
                    var ping = PingMessage.Read(message.Payload.Span);
                    if (ping.ReportedRoundTripMs >= 0.0f) peer.RoundTripMs = MathF.Min(ping.ReportedRoundTripMs, 60_000.0f);
                    ping.Write(_writer.Reset());
                    _transport.Send(peer.Id, NetChannel.Pong, _writer.Written);
                    break;
                default:
                    throw new InvalidDataException($"Unexpected message on channel {message.Channel}.");
            }
        }
        catch (InvalidDataException exception)
        {
            Debug.LogWarning($"[RocketLeg] Dropping peer {peer.Id}: {exception.Message}");
            Reject(peer, "Protocol error.");
        }
    }

    private void OnHello(Peer peer, HelloMessage hello)
    {
        if (hello.Version != NetProtocol.Version)
        {
            Reject(peer, $"Version mismatch: the host runs protocol {NetProtocol.Version}, you run {hello.Version}.");
            return;
        }
        if (_roster.FirstOpenSlot() is not { } slot)
        {
            Reject(peer, "The match is full.");
            return;
        }

        var name = NetProtocol.SanitizeName(hello.Name, $"PLAYER {slot.Index + 1}");
        peer.Slot = slot;
        peer.Input = new RemoteCarInput();
        slot.Car.InputSource = peer.Input;
        _roster.Assign(slot, SlotOccupant.Remote, name, peer.Id);
        new WelcomeMessage((byte)slot.Index, (byte)_roster.Slots.Count, _snapshotRate).Write(_writer.Reset());
        _transport.Send(peer.Id, NetChannel.Welcome, _writer.Written);
        Debug.Log($"[RocketLeg] {name} joined as {slot.Team.DisplayName()} (slot {slot.Index}).");
    }

    private void OnReady(Peer peer)
    {
        peer.Ready = true;
        peer.AckedTick = _tick;
        BuildRoster();
        _transport.Send(peer.Id, NetChannel.Roster, _writer.Written);
        // The first snapshot goes out on the next Publish; until then the client shows the arena as loaded.
        _sinceSnapshot = 1.0f;
        Debug.Log($"[RocketLeg] {peer.Slot!.Name} loaded the arena and is playing.");
        PlayerJoined?.Invoke(peer.Slot!);
    }

    private void Reject(Peer peer, string reason)
    {
        new RejectMessage(reason).Write(_writer.Reset());
        _transport.Send(peer.Id, NetChannel.Reject, _writer.Written);
        // Give the reason time to reach the client before the socket closes.
        peer.CloseIn = RejectGraceSeconds;
        if (peer.Slot is { } slot)
        {
            peer.Slot = null;
            _roster.Release(slot);
        }
    }

    private void OnGoal(GoalEvent goal) => SendEvent(new NetMatchEvent(
        MatchEventKind.Goal, _time, goal.Team, SlotByte(goal.Scorer), NetProtocol.NoSlot, goal.BallSpeed, goal.OwnGoal,
        goal.Overtime, goal.Position));

    private void OnDemolition(DemolitionEvent demolition) => SendEvent(new NetMatchEvent(
        MatchEventKind.Demolition, _time, demolition.Attacker.Team, SlotByte(demolition.Attacker), SlotByte(demolition.Victim),
        0.0f, false, false, demolition.Victim.Position));

    private void OnBallPlay(BallPlayEvent play) => SendEvent(new NetMatchEvent(
        play.Kind == BallPlayKind.Save ? MatchEventKind.Save : MatchEventKind.Shot, _time, play.Player.Team,
        SlotByte(play.Player), NetProtocol.NoSlot, 0.0f, false, false, play.Player.Position));

    private void SendEvent(in NetMatchEvent matchEvent)
    {
        matchEvent.Write(_writer.Reset());
        SendToReady(NetChannel.MatchEvent);
    }

    private byte SlotByte(ArcadeCarController? car) => _world.SlotOf(car) is var slot and >= 0 ? (byte)slot : NetProtocol.NoSlot;

    private void BuildRoster() =>
        new RosterMessage(_roster.Slots.Select(slot => new RosterEntry(!slot.IsOpen, slot.Name)).ToArray()).Write(_writer.Reset());

    private void MarkRosterDirty() => _rosterDirty = true;

    /// <summary>Sends the writer's message to every playing client. A full outbound queue means a dead client.</summary>
    private void SendToReady(ushort channel, Func<Peer, bool>? include = null)
    {
        foreach (var peer in _peers.Values.ToArray())
        {
            if (!peer.Ready || peer.CloseIn is not null || include?.Invoke(peer) == false) continue;
            if (!_transport.Send(peer.Id, channel, _writer.Written))
            {
                Debug.LogWarning($"[RocketLeg] Peer {peer.Id} stopped receiving; disconnecting.");
                _transport.Disconnect(peer.Id);
            }
        }
    }
}
