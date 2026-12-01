using System.Collections.Generic;
using RocketLeg.Scripts.Net;
using RocketLeg.Scripts.Session;

namespace RocketLeg.Scripts.Replay;

/// <summary>
/// Where this machine's replay recording comes from. Each <see cref="IArenaMode"/> supplies the feed that matches
/// how it sees the match: the simulated world where the match runs, the server's snapshots on a network client.
/// </summary>
public interface IReplayFeed
{
    /// <summary>
    /// Adds what was captured since the last call to <paramref name="buffer"/>. Called once a frame while play is
    /// recorded, never while a replay is showing (the world is then posed from the recording itself).
    /// </summary>
    void Collect(ReplayBuffer buffer, float deltaTime);
}

/// <summary>Records the simulated world once a frame, on a clock of its own (local play and the host).</summary>
public sealed class LiveWorldFeed : IReplayFeed
{
    private readonly ArenaWorld _world;
    private double _time;

    public LiveWorldFeed(ArenaWorld world) => _world = world;

    public void Collect(ReplayBuffer buffer, float deltaTime)
    {
        if (deltaTime <= 0.0f) return;
        _time += deltaTime;
        buffer.Add(_world.CaptureReplayFrame(_time));
    }
}

/// <summary>
/// Records the server's snapshots as they arrive, on the server's clock (a network client). These are the
/// authoritative match, free of this client's prediction and corrections.
/// </summary>
public sealed class SnapshotReplayFeed : IReplayFeed
{
    // Snapshots waiting for the next collection; more only pile up while a replay is showing.
    private const int MaxPending = 32;

    private readonly Queue<WorldSnapshot> _pending = new();

    public void Push(WorldSnapshot snapshot)
    {
        if (_pending.Count == MaxPending) _pending.Dequeue();
        _pending.Enqueue(snapshot);
    }

    public void Collect(ReplayBuffer buffer, float deltaTime)
    {
        while (_pending.TryDequeue(out var snapshot)) buffer.Add(ReplayFrame.From(snapshot));
    }
}
