using System;
using RocketLeg.Scripts.Net;

namespace RocketLeg.Scripts.Replay;

/// <summary>
/// The last few seconds of the arena as it was shown: the ball's pose and each car's pose and presented state
/// (<see cref="CarStatus"/>), kept in a ring buffer at a fixed sample rate. <see cref="Sample"/> reads back any moment
/// in between, interpolated, so playback is smooth at any frame rate; a body that jumped between two samples (a
/// kickoff, a demolition, the ball leaving play) snaps instead of sweeping. It holds no engine objects.
/// </summary>
public sealed class ReplayRecording
{
    private readonly int _carCount;
    private readonly double _minimumSpacing;
    private readonly double[] _times;
    private readonly BodyFrame[] _balls;
    // Frame-major: frame f's cars are [f * _carCount, (f + 1) * _carCount).
    private readonly CarFrame[] _cars;
    private int _oldest;
    private int _count;

    /// <param name="carCount">Cars in every frame, in a fixed order (the arena's slot order).</param>
    /// <param name="seconds">How much of the past is kept; older frames are overwritten.</param>
    /// <param name="sampleRate">Frames kept per second. Render frames closer together than this are dropped.</param>
    public ReplayRecording(int carCount, float seconds = 12.0f, float sampleRate = 60.0f)
    {
        ArgumentOutOfRangeException.ThrowIfNegative(carCount);
        ArgumentOutOfRangeException.ThrowIfNegativeOrZero(seconds);
        ArgumentOutOfRangeException.ThrowIfNegativeOrZero(sampleRate);
        _carCount = carCount;
        // Keep a frame once at least half an interval has passed, so frame-time jitter at the sample rate itself
        // does not drop every other frame.
        _minimumSpacing = 0.5 / sampleRate;
        // Frames can arrive up to twice the sample rate; size for that so `seconds` is always covered.
        var capacity = Math.Max(2, (int)MathF.Ceiling(seconds * sampleRate * 2.0f));
        _times = new double[capacity];
        _balls = new BodyFrame[capacity];
        _cars = new CarFrame[capacity * carCount];
    }

    public int CarCount => _carCount;
    public bool IsEmpty => _count == 0;
    /// <summary>Time of the oldest frame kept, or 0 when empty.</summary>
    public double StartTime => _count == 0 ? 0.0 : _times[_oldest];
    /// <summary>Time of the newest frame, or 0 when empty.</summary>
    public double EndTime => _count == 0 ? 0.0 : _times[Slot(_count - 1)];

    public void Clear()
    {
        _oldest = 0;
        _count = 0;
    }

    /// <summary>
    /// Keeps the world at <paramref name="time"/> (seconds on any clock that only moves forward). A frame too soon
    /// after the newest one is dropped, as is one from the past.
    /// </summary>
    public void Record(double time, in BodyFrame ball, ReadOnlySpan<CarFrame> cars)
    {
        if (cars.Length != _carCount)
            throw new ArgumentException($"Expected {_carCount} cars, got {cars.Length}.", nameof(cars));
        if (_count > 0 && time - EndTime < _minimumSpacing) return;

        int slot;
        if (_count < _times.Length)
        {
            slot = Slot(_count);
            _count++;
        }
        else
        {
            slot = _oldest;
            _oldest = (_oldest + 1) % _times.Length;
        }
        _times[slot] = time;
        _balls[slot] = ball;
        cars.CopyTo(_cars.AsSpan(slot * _carCount, _carCount));
    }

    /// <summary>
    /// The world at <paramref name="time"/>, clamped to the recording: poses blend between the frames either side,
    /// and each car's state is the nearer frame's. False (and nothing written) when the recording is empty.
    /// </summary>
    public bool Sample(double time, out BodyFrame ball, Span<CarFrame> cars)
    {
        if (cars.Length != _carCount)
            throw new ArgumentException($"Expected {_carCount} cars, got {cars.Length}.", nameof(cars));
        ball = default;
        if (_count == 0) return false;

        var before = LastAtOrBefore(time);
        var after = Math.Min(before + 1, _count - 1);
        var from = Slot(before);
        var to = Slot(after);
        var span = _times[to] - _times[from];
        var amount = span > 1e-9 ? (float)Math.Clamp((time - _times[from]) / span, 0.0, 1.0) : 0.0f;

        ball = BodyFrame.Blend(_balls[from], _balls[to], amount);
        var nearer = amount < 0.5f ? from : to;
        for (var car = 0; car < _carCount; car++)
        {
            var a = _cars[from * _carCount + car];
            var b = _cars[to * _carCount + car];
            cars[car] = new CarFrame(BodyFrame.Blend(a.Body, b.Body, amount), _cars[nearer * _carCount + car].Status);
        }
        return true;
    }

    // Index (0 = oldest) of the newest frame at or before `time`, or 0 when `time` is before them all.
    private int LastAtOrBefore(double time)
    {
        int low = 0, high = _count - 1;
        while (low < high)
        {
            var middle = (low + high + 1) / 2;
            if (_times[Slot(middle)] <= time) low = middle;
            else high = middle - 1;
        }
        return low;
    }

    private int Slot(int index) => (_oldest + index) % _times.Length;
}
