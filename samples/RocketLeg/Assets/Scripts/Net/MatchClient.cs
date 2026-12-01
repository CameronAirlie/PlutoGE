using System;
using System.Diagnostics;
using System.IO;
using System.Net.Sockets;
using System.Threading;
using System.Threading.Tasks;
using PlutoGE.ScriptCore.Networking;
using Debug = PlutoGE.ScriptCore.Debug;

namespace RocketLeg.Scripts.Net;

public enum ClientState
{
    Idle,
    /// <summary>Opening the TCP connection.</summary>
    Connecting,
    /// <summary>Connected; waiting for the server to seat us.</summary>
    Joining,
    /// <summary>Seated (<see cref="MatchClient.Slot"/> is valid). The arena can load and call <see cref="MatchClient.SendReady"/>.</summary>
    Joined,
    /// <summary>The connection failed or ended; <see cref="MatchClient.FailureReason"/> says why.</summary>
    Failed,
}

/// <summary>
/// A player's connection to a <see cref="MatchServer"/>: connect, get seated, then send input and receive
/// snapshots, events and the roster. It knows nothing about the scene, so the menu can own it while connecting and
/// hand it to the arena once seated. Call <see cref="Update"/> every frame on the game thread; its events fire there.
/// </summary>
public sealed class MatchClient : IDisposable
{
    private const float ConnectTimeoutSeconds = 6.0f;
    private const float JoinTimeoutSeconds = 15.0f;
    private const float PingInterval = 0.5f;
    // Input goes out when it changes, and at least this often so the server's stale-input timeout never fires.
    private const float InputHeartbeat = 0.1f;
    private const float MinimumInputInterval = 1.0f / 120.0f;

    private readonly NetworkClient _transport = new() { MaxPayloadSize = NetProtocol.MaxPayloadBytes };
    private readonly PacketWriter _writer = new(64);
    private readonly Stopwatch _clock = Stopwatch.StartNew();
    private CancellationTokenSource? _connectCancellation;
    private Task? _connectTask;
    private float _stateTime;
    private float _sincePing;
    private float _sinceInput;
    private CarInput _lastInput;
    private uint _lastSnapshotTick;
    // When each recent input was sent, by sequence, so prediction can find the moment a snapshot describes.
    private readonly (uint Sequence, double SentAt)[] _sentInputs = new (uint, double)[512];
    private uint _inputSequence;
    private bool _sentInput;
    private string _playerName = string.Empty;
    private bool _disposed;

    public MatchClient()
    {
        _transport.MessageReceived += OnMessage;
        _transport.Disconnected += () => Fail(FailureReason ?? "The connection to the host was lost.");
        _transport.Error += exception => Debug.LogWarning($"[RocketLeg] Network error: {exception.Message}");
    }

    public ClientState State { get; private set; } = ClientState.Idle;
    public string? FailureReason { get; private set; }
    public string Address { get; private set; } = string.Empty;
    public ushort Port { get; private set; }
    /// <summary>Our roster slot once <see cref="ClientState.Joined"/>; -1 before.</summary>
    public int Slot { get; private set; } = -1;
    public int SlotCount { get; private set; }
    public int SnapshotRate { get; private set; }
    public RosterEntry[] Roster { get; private set; } = Array.Empty<RosterEntry>();
    /// <summary>Smoothed round trip in milliseconds; null until the first reply.</summary>
    public float? RoundTripMilliseconds { get; private set; }

    public event Action? Joined;
    public event Action<string>? Failed;
    public event Action<WorldSnapshot>? SnapshotReceived;
    public event Action<NetMatchEvent>? MatchEventReceived;
    public event Action? RosterChanged;

    public void Connect(string address, ushort port, string playerName)
    {
        if (State != ClientState.Idle) throw new InvalidOperationException("A MatchClient connects once; create a new one to retry.");
        Address = address.Trim();
        Port = port;
        _playerName = NetProtocol.SanitizeName(playerName);
        _connectCancellation = new CancellationTokenSource(TimeSpan.FromSeconds(ConnectTimeoutSeconds));
        _connectTask = _transport.ConnectAsync(Address, port, _connectCancellation.Token);
        SetState(ClientState.Connecting);
    }

    public void Update(float deltaTime)
    {
        if (_disposed) return;
        _stateTime += deltaTime;
        if (State == ClientState.Connecting) CheckConnect();
        try
        {
            _transport.Poll();
        }
        catch (IOException exception)
        {
            Fail(exception.Message);
        }

        if (State == ClientState.Joining && _stateTime > JoinTimeoutSeconds) Fail("The host did not answer.");
        if (State is ClientState.Joining or ClientState.Joined)
        {
            _sincePing += deltaTime;
            if (_sincePing >= PingInterval)
            {
                _sincePing = 0.0f;
                new PingMessage(_clock.Elapsed.TotalSeconds, RoundTripMilliseconds ?? -1.0f).Write(_writer.Reset());
                _transport.Send(NetChannel.Ping, _writer.Written);
            }
        }
        _sinceInput += deltaTime;
    }

    /// <summary>Tells the server the arena is loaded: snapshots start flowing.</summary>
    public void SendReady()
    {
        if (State == ClientState.Joined) _transport.Send(NetChannel.Ready, ReadOnlySpan<byte>.Empty);
    }

    /// <summary>Votes to skip the goal replay being shown.</summary>
    public void SendReplaySkip()
    {
        if (State == ClientState.Joined) _transport.Send(NetChannel.ReplaySkip, ReadOnlySpan<byte>.Empty);
    }

    /// <summary>This client's clock in seconds: the time base of <see cref="TryGetInputSendTime"/>.</summary>
    public double Now => _clock.Elapsed.TotalSeconds;

    /// <summary>When the input with this sequence number was sent, if it is recent enough to remember.</summary>
    public bool TryGetInputSendTime(uint sequence, out double sentAt)
    {
        var entry = _sentInputs[sequence % (uint)_sentInputs.Length];
        sentAt = entry.SentAt;
        return sequence != 0 && entry.Sequence == sequence;
    }

    /// <summary>Sends this frame's driving input when it changed (or as a periodic heartbeat).</summary>
    public void SendInput(in CarInput input)
    {
        if (State != ClientState.Joined || _sinceInput < MinimumInputInterval) return;
        if (_sentInput && input == _lastInput && _sinceInput < InputHeartbeat) return;
        var sequence = _inputSequence + 1;
        new InputMessage(input, _lastSnapshotTick, sequence).Write(_writer.Reset());
        if (!_transport.Send(NetChannel.Input, _writer.Written)) return;
        _inputSequence = sequence;
        _sentInputs[sequence % (uint)_sentInputs.Length] = (sequence, Now);
        _lastInput = input;
        _sentInput = true;
        _sinceInput = 0.0f;
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        _connectCancellation?.Cancel();
        _transport.Dispose();
        _connectCancellation?.Dispose();
    }

    private void CheckConnect()
    {
        if (_connectTask is not { IsCompleted: true } task) return;
        _connectTask = null;
        if (task.IsCompletedSuccessfully)
        {
            new HelloMessage(NetProtocol.Version, _playerName).Write(_writer.Reset());
            _transport.Send(NetChannel.Hello, _writer.Written);
            SetState(ClientState.Joining);
            return;
        }
        var error = task.Exception?.GetBaseException();
        Fail(error switch
        {
            null => $"Could not reach {Address}:{Port} (timed out).",
            SocketException { SocketErrorCode: SocketError.ConnectionRefused } =>
                $"No match is hosted at {Address}:{Port}.",
            SocketException { SocketErrorCode: SocketError.HostNotFound or SocketError.NoData } =>
                $"Unknown address \"{Address}\".",
            _ => $"Could not reach {Address}:{Port}: {error.Message}",
        });
    }

    private void OnMessage(NetworkMessage message)
    {
        if (State == ClientState.Failed) return;
        try
        {
            switch (message.Channel)
            {
                case NetChannel.Welcome when State == ClientState.Joining:
                    var welcome = WelcomeMessage.Read(message.Payload.Span);
                    Slot = welcome.Slot;
                    SlotCount = welcome.SlotCount;
                    SnapshotRate = welcome.SnapshotRate;
                    SetState(ClientState.Joined);
                    Joined?.Invoke();
                    break;
                case NetChannel.Reject:
                    Fail(RejectMessage.Read(message.Payload.Span).Reason);
                    break;
                case NetChannel.Roster:
                    Roster = RosterMessage.Read(message.Payload.Span).Entries;
                    RosterChanged?.Invoke();
                    break;
                // Parse before raising: a null-conditional invoke would skip validation when nobody listens.
                case NetChannel.Snapshot when State == ClientState.Joined:
                    var snapshot = WorldSnapshot.Read(message.Payload.Span);
                    _lastSnapshotTick = Math.Max(_lastSnapshotTick, snapshot.Tick);
                    SnapshotReceived?.Invoke(snapshot);
                    break;
                case NetChannel.MatchEvent when State == ClientState.Joined:
                    var matchEvent = NetMatchEvent.Read(message.Payload.Span);
                    MatchEventReceived?.Invoke(matchEvent);
                    break;
                case NetChannel.Pong:
                    var rtt = (float)((_clock.Elapsed.TotalSeconds - PingMessage.Read(message.Payload.Span).SentAt) * 1000.0);
                    if (rtt >= 0.0f) RoundTripMilliseconds = RoundTripMilliseconds is { } last ? last + (rtt - last) * 0.3f : rtt;
                    break;
            }
        }
        catch (InvalidDataException exception)
        {
            Fail($"The host sent bad data ({exception.Message}).");
        }
    }

    private void Fail(string reason)
    {
        if (State == ClientState.Failed) return;
        FailureReason = reason;
        SetState(ClientState.Failed);
        Debug.LogWarning($"[RocketLeg] Disconnected: {reason}");
        _ = _transport.DisconnectAsync();
        Failed?.Invoke(reason);
    }

    private void SetState(ClientState state)
    {
        State = state;
        _stateTime = 0.0f;
    }
}
