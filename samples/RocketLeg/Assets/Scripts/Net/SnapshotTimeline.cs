using System;
using System.Collections.Generic;

namespace RocketLeg.Scripts.Net;

/// <summary>
/// Buffers server snapshots and plays them back a little in the past (<see cref="Delay"/>), so there is nearly
/// always a snapshot either side of the playback time to interpolate between. The playback clock runs at real
/// speed and is nudged towards the target delay, which absorbs network jitter without visible jumps.
/// </summary>
public sealed class SnapshotTimeline
{
    private const int Capacity = 64;
    // Further than this from the target and the clock jumps instead of easing (a long hitch or the first snapshot).
    private const double ResyncSeconds = 0.25;
    private const double CorrectionRate = 2.0;

    private readonly List<WorldSnapshot> _snapshots = new(Capacity);
    private double _playback;
    private bool _started;

    public SnapshotTimeline(float delay) => Delay = MathF.Max(delay, 0.0f);

    /// <summary>How far behind the newest snapshot playback runs, in seconds.</summary>
    public float Delay { get; set; }

    /// <summary>Server time currently shown; events stamped at or before it are due.</summary>
    public double PlaybackTime => _playback;

    public bool HasSnapshots => _snapshots.Count > 0;

    public WorldSnapshot? Latest => _snapshots.Count > 0 ? _snapshots[^1] : null;

    public void Add(WorldSnapshot snapshot)
    {
        // TCP keeps order; a repeated or older stamp would only come from a restarted server.
        if (_snapshots.Count > 0 && snapshot.Time <= _snapshots[^1].Time) return;
        if (_snapshots.Count == Capacity) _snapshots.RemoveAt(0);
        _snapshots.Add(snapshot);
    }

    /// <summary>
    /// Advances playback by <paramref name="deltaTime"/> and returns the two snapshots around it and how far between
    /// them it is. When playback runs past the newest snapshot (a late packet), it holds the newest.
    /// </summary>
    public bool Advance(float deltaTime, out WorldSnapshot from, out WorldSnapshot to, out float amount)
    {
        from = to = null!;
        amount = 0.0f;
        if (_snapshots.Count == 0) return false;

        var target = _snapshots[^1].Time - Delay;
        if (!_started || Math.Abs(target - _playback) > ResyncSeconds)
        {
            _playback = target;
            _started = true;
        }
        else
        {
            _playback += deltaTime;
            _playback += (target - _playback) * Math.Min(1.0, deltaTime * CorrectionRate);
        }

        // Drop snapshots that playback has fully passed, keeping the one at or before it.
        while (_snapshots.Count > 2 && _snapshots[1].Time <= _playback) _snapshots.RemoveAt(0);

        from = _snapshots[0];
        if (_snapshots.Count == 1 || _playback <= from.Time)
        {
            to = from;
            return true;
        }
        to = _snapshots[1];
        if (_playback >= to.Time)
        {
            from = to;
            return true;
        }
        amount = (float)((_playback - from.Time) / Math.Max(to.Time - from.Time, 1e-6));
        return true;
    }
}
