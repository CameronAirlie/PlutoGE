using System;
using System.Collections.Generic;
using System.Numerics;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts;

/// <summary>
/// Jolts for the chase camera from things that happen in the arena (goals, demolitions, hard hits). Each jolt fades
/// with distance from the camera, so a goal at the far end barely moves it. The camera collects them once per frame;
/// the player can turn shaking off in the camera settings.
/// </summary>
public static class CameraShake
{
    private readonly record struct Jolt(Vector3 Position, float Strength, float Radius);

    [ResetOnPlay] private static readonly List<Jolt> Pending = new();

    /// <summary>A jolt at <paramref name="position"/>: full <paramref name="strength"/> (0..1) up close, none beyond <paramref name="radius"/> metres.</summary>
    public static void Add(Vector3 position, float strength, float radius)
    {
        if (strength <= 0.0f || radius <= 0.0f || !float.IsFinite(position.X + position.Y + position.Z)) return;
        Pending.Add(new Jolt(position, strength, radius));
        if (Pending.Count > 64) Pending.RemoveAt(0);
    }

    /// <summary>The shake these jolts add for a camera at <paramref name="cameraPosition"/>; clears them.</summary>
    internal static float Collect(Vector3 cameraPosition)
    {
        var total = 0.0f;
        foreach (var jolt in Pending)
        {
            var falloff = 1.0f - Vector3.Distance(jolt.Position, cameraPosition) / jolt.Radius;
            if (falloff > 0.0f) total += jolt.Strength * falloff * falloff;
        }
        Pending.Clear();
        return total;
    }

    internal static void Clear() => Pending.Clear();
}
