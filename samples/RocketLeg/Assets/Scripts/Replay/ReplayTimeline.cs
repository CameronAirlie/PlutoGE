using System;
using System.Collections.Generic;

namespace RocketLeg.Scripts.Replay;

/// <summary>How a goal replay is paced around the goal.</summary>
/// <param name="SlowLead">Recorded seconds before the goal that play in slow motion.</param>
/// <param name="SlowTail">Recorded seconds after the goal that stay in slow motion.</param>
/// <param name="SlowRate">Playback speed in slow motion (0.4 = 40%).</param>
/// <param name="Tail">Recorded seconds shown after the goal, ending the replay.</param>
public readonly record struct ReplayPacing(float SlowLead = 0.8f, float SlowTail = 0.3f, float SlowRate = 0.4f, float Tail = 1.2f)
{
    public static ReplayPacing Default => new(0.8f, 0.3f, 0.4f, 1.2f);
}

/// <summary>
/// Maps time into a goal replay (playback seconds) onto the recording: normal speed in the build-up, slow motion
/// around the goal, then a short tail at normal speed. <see cref="Plan"/> fits it to the time the match holds for
/// the replay, cutting the build-up first, and to what was recorded.
/// </summary>
public sealed class ReplayTimeline
{
    private readonly Segment[] _segments;

    private ReplayTimeline(Segment[] segments, double goalTime)
    {
        _segments = segments;
        GoalTime = goalTime;
        foreach (var segment in segments) Duration += (float)segment.PlaybackLength;
    }

    /// <summary>Playback seconds from the first recorded moment shown to the last.</summary>
    public float Duration { get; }
    public double GoalTime { get; }
    public double StartTime => _segments.Length > 0 ? _segments[0].Start : GoalTime;
    public double EndTime => _segments.Length > 0 ? _segments[^1].End : GoalTime;

    /// <summary>
    /// A replay of the goal at <paramref name="goalTime"/> lasting at most <paramref name="duration"/> seconds,
    /// using only recorded time between <paramref name="earliest"/> and <paramref name="latest"/>.
    /// </summary>
    public static ReplayTimeline Plan(double goalTime, double earliest, double latest, float duration, ReplayPacing pacing)
    {
        var slowRate = Math.Clamp(pacing.SlowRate, 0.05f, 1.0f);
        var slowStart = goalTime - Math.Max(pacing.SlowLead, 0.0f);
        var tailEnd = Math.Min(goalTime + Math.Max(pacing.Tail, 0.0f), latest);
        var slowEnd = Math.Min(goalTime + Math.Max(pacing.SlowTail, 0.0f), tailEnd);
        var planned = new[]
        {
            new Segment(earliest, slowStart, 1.0f),
            new Segment(slowStart, slowEnd, slowRate),
            new Segment(slowEnd, tailEnd, 1.0f),
        };

        // Keep the end (the goal and its slow motion) and spend what time is left on the build-up, back to front.
        var remaining = (double)Math.Max(duration, 0.0f);
        var kept = new List<Segment>();
        for (var index = planned.Length - 1; index >= 0 && remaining > 1e-6; index--)
        {
            var segment = planned[index].ClampStart(earliest);
            if (segment.End <= segment.Start) continue;
            if (segment.PlaybackLength > remaining)
                segment = segment with { Start = segment.End - remaining * segment.Rate };
            remaining -= segment.PlaybackLength;
            kept.Insert(0, segment);
        }
        return new ReplayTimeline(kept.ToArray(), goalTime);
    }

    /// <summary>The recorded time shown <paramref name="playback"/> seconds into the replay (clamped to its ends).</summary>
    public double RecordedTime(double playback)
    {
        if (_segments.Length == 0) return GoalTime;
        if (playback <= 0.0) return _segments[0].Start;
        foreach (var segment in _segments)
        {
            if (playback <= segment.PlaybackLength) return segment.Start + playback * segment.Rate;
            playback -= segment.PlaybackLength;
        }
        return _segments[^1].End;
    }

    /// <summary>Playback speed <paramref name="playback"/> seconds in: below 1 in slow motion.</summary>
    public float Rate(double playback)
    {
        foreach (var segment in _segments)
        {
            if (playback <= segment.PlaybackLength) return segment.Rate;
            playback -= segment.PlaybackLength;
        }
        return 1.0f;
    }

    private readonly record struct Segment(double Start, double End, float Rate)
    {
        public double PlaybackLength => Math.Max(End - Start, 0.0) / Rate;

        public Segment ClampStart(double earliest) => this with { Start = Math.Max(Start, earliest) };
    }
}
