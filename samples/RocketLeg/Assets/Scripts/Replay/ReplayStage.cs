using System;
using RocketLeg.Scripts.Session;

namespace RocketLeg.Scripts.Replay;

/// <summary>
/// Puts the arena's own cars and ball on stage for a replay: <see cref="Begin"/> turns them into puppets (no
/// simulation, no collisions), <see cref="Show"/> poses them and their presented state from a recorded frame, and
/// <see cref="End"/> hands them back. The match holds play meanwhile, so nothing else moves them.
/// </summary>
public sealed class ReplayStage
{
    private readonly ArenaWorld _world;
    private bool _active;

    public ReplayStage(ArenaWorld world) => _world = world;

    public void Begin()
    {
        if (_active) return;
        _active = true;
        foreach (var car in _world.Cars) car.BeginPuppet();
        _world.Ball?.BeginPuppet();
    }

    public void Show(ReplayFrame frame)
    {
        if (!_active) return;
        for (var slot = 0; slot < Math.Min(_world.Cars.Count, frame.Cars.Length); slot++)
        {
            var car = _world.Cars[slot];
            ArenaWorld.Pose(car.GameObject, frame.Cars[slot].Body);
            car.ShowPuppetStatus(frame.Cars[slot].Status);
        }
        if (_world.Ball is { } ball) ArenaWorld.Pose(ball.GameObject, frame.Ball);
    }

    public void End()
    {
        if (!_active) return;
        _active = false;
        foreach (var car in _world.Cars) car.EndPuppet();
        _world.Ball?.EndPuppet();
    }
}
