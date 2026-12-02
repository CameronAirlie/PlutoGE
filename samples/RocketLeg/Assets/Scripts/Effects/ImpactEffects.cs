using System;
using System.Collections.Generic;
using System.Numerics;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts;

/// <summary>
/// Sparks, dust and flashes where things collide: cars on the arena, cars on cars and cars on the ball (reported by
/// <see cref="CarVisuals"/>), and the ball on the arena (reported by <see cref="RocketBall"/>). Effects come from
/// small pools of emitters under an <c>Impact Effects</c> entity made on first use, each turned to the hit
/// surface's normal so its cone sprays away from the surface. Purely presentation: the simulation never reads it.
/// <para>
/// Network rollback replays physics steps and so repeats contacts; a short cooldown per pair of entities keeps a
/// replayed hit from bursting twice.
/// </para>
/// </summary>
public static class ImpactEffects
{
    // Closing speeds (m/s) at which an impact starts to show and at which it is at full strength.
    private const float ArenaMinimumSpeed = 5.0f;
    private const float ArenaFullSpeed = 22.0f;
    private const float CarMinimumSpeed = 3.0f;
    private const float CarFullSpeed = 25.0f;
    private const float BallMinimumSpeed = 2.0f;
    private const float BallFullSpeed = 30.0f;
    private const float BallArenaMinimumSpeed = 9.0f;
    private const float BallArenaFullSpeed = 35.0f;
    private const double PairCooldown = 0.25;
    private const int EmittersPerEffect = 6;

    private sealed class Pool
    {
        public readonly List<(GameObject Entity, ParticleSystemComponent Particles)> Emitters = new();
        public int Next;
    }

    [ResetOnPlay] private static GameObject? _root;
    [ResetOnPlay] private static readonly Dictionary<string, Pool> Pools = new();
    [ResetOnPlay] private static readonly Dictionary<(uint, uint), double> LastHit = new();

    /// <summary>A car body hit the arena (wall, floor, ceiling, goal frame).</summary>
    public static void CarHitArena(uint car, uint surface, Vector3 point, Vector3 normal, float closingSpeed)
    {
        var strength = Strength(closingSpeed, ArenaMinimumSpeed, ArenaFullSpeed);
        if (strength <= 0.0f || !TakePair(car, surface)) return;
        Emit("ImpactSparks", point, normal, 8 + (int)(70 * strength));
        Emit("ImpactDust", point, normal, 2 + (int)(10 * strength));
        if (strength > 0.45f) Emit("ImpactFlash", point + normal * 0.1f, normal, 1);
        if (strength > 0.5f) CameraShake.Add(point, 0.25f * strength, 14.0f);
    }

    /// <summary>Two cars collided (a bump; demolitions have their own burst).</summary>
    public static void CarHitCar(uint car, uint other, Vector3 point, Vector3 normal, float closingSpeed)
    {
        var strength = Strength(closingSpeed, CarMinimumSpeed, CarFullSpeed);
        if (strength <= 0.0f || !TakePair(car, other)) return;
        // Both ways along the contact, so the sparks fly out of the seam between the cars.
        Emit("ImpactSparks", point, normal, 10 + (int)(50 * strength));
        Emit("ImpactSparks", point, -normal, 10 + (int)(50 * strength));
        Emit("ImpactFlash", point, normal, strength > 0.5f ? 2 : 1);
        if (strength > 0.4f) Emit("ImpactDust", point, Vector3.UnitY, 2 + (int)(6 * strength));
        CameraShake.Add(point, 0.4f * strength, 18.0f);
    }

    /// <summary>A car touched the ball: a burst in the toucher's colour, out of the ball's side.</summary>
    public static void CarHitBall(uint car, uint ball, Team team, Vector3 point, Vector3 normal, float closingSpeed)
    {
        var strength = Strength(closingSpeed, BallMinimumSpeed, BallFullSpeed);
        if (strength <= 0.0f || !TakePair(car, ball)) return;
        Emit(team == Team.Blue ? "BallHitBlue" : "BallHitOrange", point, normal, 10 + (int)(60 * strength));
        Emit("ImpactFlash", point, normal, strength > 0.5f ? 2 : 1);
        if (strength > 0.6f) Emit("ImpactSparks", point, normal, (int)(40 * strength));
    }

    /// <summary>The ball bounced off the arena.</summary>
    public static void BallHitArena(uint ball, uint surface, Vector3 point, Vector3 normal, float closingSpeed)
    {
        var strength = Strength(closingSpeed, BallArenaMinimumSpeed, BallArenaFullSpeed);
        if (strength <= 0.0f || !TakePair(ball, surface)) return;
        Emit("ImpactDust", point, normal, 3 + (int)(12 * strength));
        if (strength > 0.35f) Emit("ImpactFlash", point + normal * 0.1f, normal, 1);
        if (strength > 0.6f) Emit("ImpactSparks", point, normal, (int)(30 * strength));
    }

    /// <summary>
    /// How hard two bodies met along <paramref name="normal"/> (pointing towards the first): the larger of the
    /// solver's impulse per kilogram and the approach speed of their velocities from before the contact. Kinematic
    /// bodies (replays, network replicas) report no impulse, so the velocities carry those.
    /// </summary>
    public static float ClosingSpeed(Vector3 velocity, Vector3 otherVelocity, Vector3 normal, float impulse, float mass)
    {
        var approach = -Vector3.Dot(velocity - otherVelocity, normal);
        var fromImpulse = mass > 0.0f ? impulse / mass : 0.0f;
        return MathF.Max(approach, fromImpulse);
    }

    private static float Strength(float speed, float minimum, float full) =>
        speed < minimum || !float.IsFinite(speed) ? 0.0f : Math.Clamp((speed - minimum) / (full - minimum), 0.0f, 1.0f);

    private static bool TakePair(uint a, uint b)
    {
        var key = a < b ? (a, b) : (b, a);
        var now = Time.UnscaledTimeSinceStart;
        if (LastHit.TryGetValue(key, out var last) && now - last < PairCooldown && now >= last) return false;
        LastHit[key] = now;
        if (LastHit.Count > 256) LastHit.Clear();
        return true;
    }

    private static void Emit(string effect, Vector3 point, Vector3 normal, int count)
    {
        if (count <= 0 || !float.IsFinite(point.X + point.Y + point.Z)) return;
        if (EmitterFor(effect) is not { } emitter) return;
        emitter.Entity.WorldPosition = point;
        emitter.Entity.WorldRotationQuaternion = AlongY(normal);
        emitter.Particles.Emit(point, count);
    }

    private static (GameObject Entity, ParticleSystemComponent Particles)? EmitterFor(string effect)
    {
        if (_root is null || !_root.IsAlive)
        {
            Pools.Clear();
            _root = GameObject.Create("Impact Effects");
            if (_root is null) return null;
        }
        if (!Pools.TryGetValue(effect, out var pool))
        {
            pool = new Pool();
            for (var index = 0; index < EmittersPerEffect; index++)
            {
                var entity = GameObject.Create($"{effect} {index + 1}", _root);
                var particles = entity?.AddComponent<ParticleSystemComponent>();
                if (entity is null || particles is null) break;
                particles.ParticleSystemAsset = $"project://Effects/{effect}.plutoparticles";
                particles.Stop();
                pool.Emitters.Add((entity, particles));
            }
            Pools[effect] = pool;
        }
        if (pool.Emitters.Count == 0) return null;
        // Emits land on the emitter's next update with its transform then, so each impact this frame gets its own.
        var emitter = pool.Emitters[pool.Next];
        pool.Next = (pool.Next + 1) % pool.Emitters.Count;
        return emitter;
    }

    /// <summary>The rotation taking +Y (an emitter cone's axis) to <paramref name="direction"/>.</summary>
    private static Quaternion AlongY(Vector3 direction)
    {
        if (direction.LengthSquared() < 1e-6f) return Quaternion.Identity;
        direction = Vector3.Normalize(direction);
        var dot = Vector3.Dot(Vector3.UnitY, direction);
        if (dot > 0.9999f) return Quaternion.Identity;
        if (dot < -0.9999f) return Quaternion.CreateFromAxisAngle(Vector3.UnitX, MathF.PI);
        var axis = Vector3.Normalize(Vector3.Cross(Vector3.UnitY, direction));
        return Quaternion.CreateFromAxisAngle(axis, MathF.Acos(Math.Clamp(dot, -1.0f, 1.0f)));
    }
}
