using System;
using System.Collections.Generic;

namespace RocketLeg.Scripts.Replay;

/// <summary>
/// The last few seconds of play, kept for a goal replay: frames in time order, the oldest dropped once they fall
/// more than <see cref="RetainSeconds"/> behind the newest. It samples any moment in between.
/// </summary>
public sealed class ReplayBuffer
{
    private readonly List<ReplayFrame> _frames = new();

    public ReplayBuffer(double retainSeconds) => RetainSeconds = Math.Max(retainSeconds, 0.1);

    public double RetainSeconds { get; }
    public int Count => _frames.Count;
    public ReplayFrame this[int index] => _frames[index];
    public double StartTime => _frames.Count > 0 ? _frames[0].Time : 0.0;
    public double EndTime => _frames.Count > 0 ? _frames[^1].Time : 0.0;

    /// <summary>Appends a frame. One no newer than the last (a restarted clock) starts the recording afresh.</summary>
    public void Add(ReplayFrame frame)
    {
        if (_frames.Count > 0 && frame.Time <= _frames[^1].Time) _frames.Clear();
        _frames.Add(frame);
        var oldest = frame.Time - RetainSeconds;
        var expired = 0;
        while (expired < _frames.Count - 1 && _frames[expired + 1].Time <= oldest) expired++;
        if (expired > 0) _frames.RemoveRange(0, expired);
    }

    public void Clear() => _frames.Clear();

    /// <summary>
    /// The newest goal in the recording: the time of the last frame with the ball in play before it left play.
    /// False when the recording holds no such moment (it began after the goal, or no goal was scored).
    /// </summary>
    public bool TryFindGoal(out double goalTime)
    {
        for (var index = _frames.Count - 2; index >= 0; index--)
        {
            if (!_frames[index].BallLive || _frames[index + 1].BallLive) continue;
            goalTime = _frames[index].Time;
            return true;
        }
        goalTime = 0.0;
        return false;
    }

    /// <summary>The recording at <paramref name="time"/>, clamped to the frames held; null when empty.</summary>
    public ReplayFrame? Sample(double time)
    {
        if (_frames.Count == 0) return null;
        if (time <= _frames[0].Time) return _frames[0];
        if (time >= _frames[^1].Time) return _frames[^1];
        // The first frame after the time: frames are in order, so a binary search finds it.
        int low = 1, high = _frames.Count - 1;
        while (low < high)
        {
            var middle = (low + high) / 2;
            if (_frames[middle].Time > time) high = middle;
            else low = middle + 1;
        }
        var from = _frames[low - 1];
        var to = _frames[low];
        var span = to.Time - from.Time;
        return ReplayFrame.Interpolate(from, to, span <= 1e-9 ? 1.0f : (float)((time - from.Time) / span));
    }
}
