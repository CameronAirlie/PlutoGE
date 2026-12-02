using System;
using System.Numerics;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts;

/// <summary>
/// The goal explosion: a white flash, a fireball in the scoring team's colour, sparks that bounce around the goal,
/// slow lit smoke and embers drifting down, with a light flash. The entity's own particle system is the fireball;
/// the other layers are child emitters made here, and the child <c>Flash</c> holds a point light.
/// </summary>
public sealed class GoalExplosion : ScriptBehaviour
{
    private const string Effects = "project://Effects/";

    [SerializedField] private int particleCount = 260;
    [SerializedField] private float flashIntensity = 320.0f;
    [SerializedField] private float flashDuration = 1.4f;
    // A second, smaller crackle of sparks this long after the blast.
    [SerializedField] private float crackleDelay = 0.18f;

    private ParticleSystemComponent? _fireball;
    private ParticleSystemComponent? _flashBurst;
    private ParticleSystemComponent? _sparks;
    private ParticleSystemComponent? _smoke;
    private ParticleSystemComponent? _embers;
    private LightComponent? _flash;
    private float _flashTimer;
    private float _crackleTimer;
    private Vector3 _position;
    private Team? _team;

    public override void OnCreate()
    {
        _fireball = GameObject.GetComponent<ParticleSystemComponent>();
        _flashBurst = Layer("Flash Burst", "GoalFlash");
        _smoke = Layer("Smoke", "GoalSmoke");
        _sparks = Layer("Sparks", "GoalSparksOrange");
        _embers = Layer("Embers", "GoalEmbersOrange");
        _flash = GameObject.FindChild("Flash")?.GetComponent<LightComponent>();
        foreach (var layer in new[] { _fireball, _flashBurst, _smoke, _sparks, _embers }) layer?.Stop();
        if (_flash is not null) _flash.Intensity = 0.0f;
    }

    public void Play(Vector3 worldPosition, Team scoringTeam)
    {
        var scale = Math.Max(particleCount, 1) / 260.0f;
        _position = worldPosition;
        GameObject.WorldPosition = worldPosition;
        UseTeam(scoringTeam);

        Emit(_flashBurst, 14);
        Emit(_fireball, (int)(220 * scale));
        Emit(_sparks, (int)(260 * scale));
        Emit(_smoke, (int)(55 * scale));
        Emit(_embers, (int)(140 * scale));
        _crackleTimer = crackleDelay;
        CameraShake.Add(worldPosition, 1.0f, 70.0f);

        if (_flash is not null) _flash.Color = scoringTeam == Team.Blue ? new Vector3(0.45f, 0.75f, 1.0f) : new Vector3(1.0f, 0.6f, 0.25f);
        _flashTimer = MathF.Max(flashDuration, 0.01f);
    }

    public override void OnUpdate(float deltaTime)
    {
        if (_crackleTimer > 0.0f)
        {
            _crackleTimer -= deltaTime;
            if (_crackleTimer <= 0.0f) Emit(_sparks, 90);
        }
        if (_flash is null || _flashTimer <= 0.0f) return;
        _flashTimer = MathF.Max(0.0f, _flashTimer - deltaTime);
        var t = _flashTimer / MathF.Max(flashDuration, 0.01f);
        // A hard white-hot pop that settles into the team's glow.
        _flash.Intensity = flashIntensity * t * t * (1.0f + 1.5f * MathF.Pow(t, 8.0f));
    }

    private void UseTeam(Team team)
    {
        if (_team == team) return;
        _team = team;
        if (_fireball is not null) _fireball.ParticleSystemAsset = $"{Effects}GoalFireball{team}.plutoparticles";
        if (_sparks is not null) _sparks.ParticleSystemAsset = $"{Effects}GoalSparks{team}.plutoparticles";
        if (_embers is not null) _embers.ParticleSystemAsset = $"{Effects}GoalEmbers{team}.plutoparticles";
    }

    private void Emit(ParticleSystemComponent? layer, int count)
    {
        if (layer is not null && count > 0) layer.Emit(_position, count);
    }

    private ParticleSystemComponent? Layer(string name, string effect)
    {
        var entity = GameObject.FindChild(name) ?? GameObject.Create(name, GameObject);
        if (entity is null) return null;
        entity.Position = Vector3.Zero;
        var particles = entity.GetComponent<ParticleSystemComponent>() ?? entity.AddComponent<ParticleSystemComponent>();
        if (particles is not null) particles.ParticleSystemAsset = $"{Effects}{effect}.plutoparticles";
        return particles;
    }
}
