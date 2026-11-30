using System;
using RocketLeg.Scripts.Net;

namespace RocketLeg.Scripts.Session;

/// <summary>
/// Sessions chosen at launch through environment variables, skipping the menu. A headless server process
/// (<c>PLUTOGE_HEADLESS=1</c>, set by PlutoGEServer) hosts a dedicated match by default.
/// <list type="table">
/// <item><term>ROCKETLEG_MODE</term><description><c>local</c>, <c>host</c>, <c>join</c> or <c>server</c> (dedicated).</description></item>
/// <item><term>ROCKETLEG_ADDRESS</term><description>Host to join (default 127.0.0.1).</description></item>
/// <item><term>ROCKETLEG_PORT</term><description>Port to host on or join (default 7777).</description></item>
/// <item><term>ROCKETLEG_NAME</term><description>Player name.</description></item>
/// </list>
/// </summary>
public static class LaunchOptions
{
    public const string ModeVariable = "ROCKETLEG_MODE";

    public static bool IsHeadless => Environment.GetEnvironmentVariable("PLUTOGE_HEADLESS") == "1";

    /// <summary>The launch session, or null to show the menu (or play locally when the arena is opened directly).</summary>
    public static SessionRequest? FromEnvironment()
    {
        var mode = Environment.GetEnvironmentVariable(ModeVariable)?.Trim().ToLowerInvariant();
        if (string.IsNullOrEmpty(mode)) mode = IsHeadless ? "server" : null;
        var port = ushort.TryParse(Environment.GetEnvironmentVariable("ROCKETLEG_PORT"), out var parsed) && parsed > 0
            ? parsed : NetProtocol.DefaultPort;
        var name = Environment.GetEnvironmentVariable("ROCKETLEG_NAME") ?? "PLAYER";
        var address = Environment.GetEnvironmentVariable("ROCKETLEG_ADDRESS");
        return mode switch
        {
            "local" => SessionRequest.Local(),
            "host" => SessionRequest.Host(name, port),
            "server" or "dedicated" => SessionRequest.DedicatedServer(port),
            "join" or "client" => SessionRequest.Join(name, string.IsNullOrWhiteSpace(address) ? "127.0.0.1" : address, port),
            _ => null,
        };
    }
}
