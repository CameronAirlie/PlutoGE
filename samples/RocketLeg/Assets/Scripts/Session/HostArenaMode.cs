using System;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Net;

namespace RocketLeg.Scripts.Session;

/// <summary>
/// This machine simulates the match and serves it. A listen host also plays (slot 0, player 1's controls);
/// a dedicated server (<see cref="SessionRequest.Dedicated"/>) only serves. The match restarts from a kickoff
/// whenever a player joins, so nobody starts a goal down.
/// </summary>
public sealed class HostArenaMode : IArenaMode
{
    private readonly ArenaContext _context;
    private readonly SessionRequest _request;
    private MatchServer? _server;

    public HostArenaMode(ArenaContext context, SessionRequest request)
    {
        _context = context;
        _request = request;
    }

    public SessionMode Mode => SessionMode.Host;
    public IMatchState Match => _context.Rules;
    public PlayerRoster Roster => _context.Roster;
    public bool CanRestartMatch => true;

    public SessionStatus Status => _server is { IsRunning: true } server
        ? new SessionStatus($"HOSTING  ·  PORT {server.Port}", Roster.HasOpenSlot ? "WAITING FOR AN OPPONENT" : null)
        : new SessionStatus("NOT HOSTING");

    public event Action<string>? Ended;
    public event Action<string, Team>? Notice;

    public void Start()
    {
        if (!_request.Dedicated && Roster.FirstOpenSlot() is { } local)
        {
            Roster.Assign(local, SlotOccupant.Local, NetProtocol.SanitizeName(_request.PlayerName, "HOST"));
            local.Car.InputSource = new ActionMapCarInput(_context.Actions, 1);
        }

        _server = new MatchServer(_context.World, Roster, _context.Rules, _context.SnapshotRate);
        _server.PlayerJoined += slot =>
        {
            Notice?.Invoke($"{slot.Name}  JOINED", slot.Team);
            _context.Rules.Restart();
        };
        _server.PlayerLeft += (slot, name) => Notice?.Invoke($"{name}  LEFT", slot.Team);
        try
        {
            _server.Start(_request.Port);
        }
        catch (Exception exception) when (exception is System.Net.Sockets.SocketException or ArgumentException)
        {
            Ended?.Invoke($"Could not host on port {_request.Port}: {exception.Message}");
        }
    }

    public void RestartMatch() => _context.Rules.Restart();

    public void Update(float deltaTime) => _server?.Update(deltaTime);

    public void LateUpdate(float deltaTime) => _server?.Publish(deltaTime);

    public void Dispose()
    {
        _server?.Dispose();
        _server = null;
    }
}
