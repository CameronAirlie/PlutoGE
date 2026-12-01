using System;
using System.Collections.Generic;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Replay;

namespace RocketLeg.Scripts.Session;

/// <summary>A one-line description of the session for the HUD and pause menu.</summary>
/// <param name="Detail">A second line, such as "WAITING FOR AN OPPONENT"; null when there is nothing to add.</param>
/// <param name="PingMilliseconds">This player's round trip to the host (a client), or the highest of the joined
/// players' (the host); null when not measured.</param>
/// <param name="PingLabel">Whose ping that is when it is not this player's own ("ALEX").</param>
public readonly record struct SessionStatus(string Headline, string? Detail = null, float? PingMilliseconds = null,
                                           string? PingLabel = null);

/// <summary>The scene objects and settings every arena mode works with.</summary>
public sealed record ArenaContext(
    ArenaWorld World,
    RocketLegMatch Rules,
    PlayerRoster Roster,
    InputActionMap? Actions,
    int SnapshotRate,
    float InterpolationDelay,
    bool ClientPrediction = true);

/// <summary>
/// How this machine takes part in the match: who simulates it, who drives which car, and what crosses the network.
/// <see cref="ArenaSession"/> picks one per scene load; a new kind of session (bots, replays, split screen with
/// online players) is a new implementation, with no changes to the HUD, cars or menus.
/// </summary>
public interface IArenaMode : IDisposable
{
    SessionMode Mode { get; }
    IMatchState Match { get; }
    PlayerRoster Roster { get; }
    SessionStatus Status { get; }
    /// <summary>Whether players on this machine may restart the match (only where it is simulated).</summary>
    bool CanRestartMatch { get; }
    /// <summary>The control sets (<c>P1</c>, <c>P2</c>...) this machine's players use.</summary>
    IReadOnlyList<int> LocalPlayerNumbers { get; }
    /// <summary>What this machine records for goal replays: the world where it is simulated, snapshots otherwise.</summary>
    IReplayFeed ReplayFeed { get; }

    /// <summary>The session cannot go on (connection lost, port in use); the argument says why.</summary>
    event Action<string>? Ended;
    /// <summary>Something worth a line in the event feed, such as a player joining.</summary>
    event Action<string, Team>? Notice;

    /// <summary>Called once from the arena's OnCreate, before any script updates.</summary>
    void Start();
    void RestartMatch();
    /// <summary>This machine's players vote to skip the goal replay being shown.</summary>
    void RequestReplaySkip();
    /// <summary>Early in the frame: receive and apply network state.</summary>
    void Update(float deltaTime);
    /// <summary>Late in the frame: publish state.</summary>
    void LateUpdate(float deltaTime);
}
