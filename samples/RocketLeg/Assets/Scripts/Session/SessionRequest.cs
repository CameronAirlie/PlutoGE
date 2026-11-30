using System;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Net;

namespace RocketLeg.Scripts.Session;

public enum SessionMode
{
    /// <summary>Two players on one machine (the original game).</summary>
    Local,
    /// <summary>This machine simulates the match and accepts clients; with <see cref="SessionRequest.Dedicated"/>, nobody plays on it.</summary>
    Host,
    /// <summary>This machine joins a host and mirrors its match.</summary>
    Client,
}

/// <summary>What kind of match the arena should run, chosen in the main menu or by launch options.</summary>
public sealed record SessionRequest(
    SessionMode Mode,
    string PlayerName,
    string Address = "127.0.0.1",
    ushort Port = NetProtocol.DefaultPort,
    bool Dedicated = false)
{
    public static SessionRequest Local() => new(SessionMode.Local, string.Empty);

    public static SessionRequest Host(string playerName, ushort port) => new(SessionMode.Host, playerName, Port: port);

    public static SessionRequest DedicatedServer(ushort port) => new(SessionMode.Host, string.Empty, Port: port, Dedicated: true);

    public static SessionRequest Join(string playerName, string address, ushort port) =>
        new(SessionMode.Client, playerName, address, port);
}

/// <summary>
/// Carries the chosen session from the main menu to the arena scene, across the scene load. Static state survives
/// scene loads but not the end of play, when anything left over is disposed.
/// </summary>
public static class GameSession
{
    [ResetOnPlay] private static SessionRequest? _pending;
    [ResetOnPlay] private static MatchClient? _client;
    [ResetOnPlay] private static string? _exitMessage;

    static GameSession()
    {
        Application.PlayStopped += () =>
        {
            _client?.Dispose();
            _client = null;
            _pending = null;
        };
    }

    /// <summary>
    /// Queues the session for the arena. A client request may pass a client that has already been seated by the
    /// host, so the arena continues that connection instead of opening a new one.
    /// </summary>
    public static void Begin(SessionRequest request, MatchClient? seatedClient = null)
    {
        if (!ReferenceEquals(_client, seatedClient)) _client?.Dispose();
        _pending = request;
        _client = seatedClient;
    }

    /// <summary>The queued session (and seated client), handed over once.</summary>
    public static (SessionRequest? Request, MatchClient? Client) Take()
    {
        var taken = (_pending, _client);
        _pending = null;
        _client = null;
        return taken;
    }

    /// <summary>A message for the main menu to show after leaving the arena ("The host closed the match").</summary>
    public static void SetExitMessage(string? message) => _exitMessage = message;

    public static string? TakeExitMessage()
    {
        var message = _exitMessage;
        _exitMessage = null;
        return message;
    }
}
