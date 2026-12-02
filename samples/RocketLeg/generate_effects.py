"""Writes RocketLeg's particle effects (Assets/Effects), their materials (Assets/Materials/Fx*) and sprite textures
(Assets/Textures/Fx*).

Team effects come in Blue and Orange variants: a particle's glow comes from its material's emission, which is one
colour per material, so each team gets its own asset. Scripts pick the variant at runtime (CarVisuals,
GoalExplosion, ImpactEffects). Particles are quads shaped by soft sprite textures (the built-in circle is a
hard-edged disc, which reads as bubbles).

Run from anywhere: python generate_effects.py (needs numpy and Pillow). It rewrites only the files listed here and
keeps existing asset IDs, so references from scenes stay valid. Hand-tuning in the editor is overwritten by the next
run.
"""

import os
import re
import uuid

import numpy as np
from PIL import Image

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "Assets")

BLUE = (0.12, 0.42, 1.0)
ORANGE = (1.0, 0.5, 0.1)
TEAMS = {"Blue": BLUE, "Orange": ORANGE}

# name: (emission, sprite). Emission is added on top of the particle colour, blooms, and fades with the particle's
# alpha (sprite alpha included). Kept saturated: bright white-ish emission tonemaps to pastel.
MATERIALS = {
    "FxHotCore": ((3.4, 3.0, 2.4), "FxSoftGlow"),
    "FxSpark": ((4.5, 2.0, 0.45), "FxSoftGlow"),
    "FxFlash": ((3.0, 2.9, 2.7), "FxSoftGlow"),
    "FxGlowBlue": ((0.08, 0.8, 4.8), "FxSoftGlow"),
    "FxGlowOrange": ((4.6, 1.2, 0.08), "FxSoftGlow"),
    # Smoke shows its particle colour (lit by the Smoke lighting model), shaped by a noisy puff.
    "FxSmoke": ((0.0, 0.0, 0.0), "FxSmokePuff"),
}

BASE = {
    "PlayOnAwake": "false",
    "Looping": "false",
    "Prewarm": "false",
    "Duration": 0.1,
    "MaxParticles": 200,
    "StartLifetime": 1.0,
    "LifetimeVariation": 0.2,
    "StartSpeed": 5.0,
    "SpeedVariation": 0.3,
    "StartSize": 0.3,
    "SizeVariation": 0.3,
    "StartColor": (1, 1, 1, 1),
    "ColorOverLifetimeEnabled": "false",
    "EndColor": (1, 1, 1, 0),
    "SizeOverLifetimeEnabled": "false",
    "EndSize": 0.0,
    "GravityModifier": 0.0,
    "Drag": 0.0,
    "Buoyancy": 0.0,
    "VelocityStretch": 0.0,
    "TurbulenceStrength": 0.0,
    "TurbulenceFrequency": 0.5,
    "RotationSpeed": 0.0,
    "RotationSpeedVariation": 0.0,
    "StartRotation": 0.0,
    "StartRotationVariation": 180.0,
    "FadeInFraction": 0.0,
    "FadeOutFraction": 0.4,
    "EmissionRateOverTime": 0.0,
    "BurstTime": 0.0,
    "BurstCount": 0,
    "SimulationSpace": "World",
    "Shape": "Point",
    "ShapeSize": (1, 1, 1),
    "ShapeRadius": 0.1,
    "ConeAngle": 25.0,
    "RenderShape": "Quad",
    "RenderMode": "Billboard",
    "MaterialAsset": "",
    "SoftParticlesEnabled": "false",
    "SoftParticleDistance": 0.5,
    "Lighting": "Unlit",
    "SmokeLightingStrength": 0.65,
    "SmokeAmbient": 0.35,
    "CollisionEnabled": "false",
    "CollisionMode": "Kill",
    "CollisionDampening": 0.0,
    "CollisionBounce": 0.5,
    "CollisionLifetimeLoss": 0.0,
    "CollisionRadius": 0.05,
    "CollisionMaxChecksPerFrame": 256,
    "TrailsEnabled": "false",
}


def material(name):
    return f"project://Materials/{name}.plutomaterial"


def dim(colour, scale, alpha):
    return tuple(c * scale for c in colour) + (alpha,)


def smoke(**overrides):
    settings = dict(SoftParticlesEnabled="true", Lighting="Smoke", MaterialAsset=material("FxSmoke"),
                    RotationSpeed=25, RotationSpeedVariation=1, FadeInFraction=0.12, FadeOutFraction=0.6)
    settings.update(overrides)
    return settings


def effects():
    out = {}

    # ---- Boost: a team flame of stretched glowing streaks, a white-hot core and thin smoke behind ------------------
    for team, colour in TEAMS.items():
        out[f"BoostFlame{team}"] = dict(
            Looping="true", Duration=1, MaxParticles=500, StartLifetime=0.22, LifetimeVariation=0.3,
            StartSpeed=15, SpeedVariation=0.25, StartSize=0.62, SizeVariation=0.3, StartColor=colour + (1,),
            ColorOverLifetimeEnabled="true", EndColor=dim(colour, 0.6, 0.0), SizeOverLifetimeEnabled="true",
            EndSize=0.2, VelocityStretch=0.04, FadeOutFraction=0.6, EmissionRateOverTime=480, Shape="Cone",
            ShapeRadius=0.1, ConeAngle=7, SimulationSpace="Local", MaterialAsset=material(f"FxGlow{team}"))
    # The scene's default (before CarVisuals picks the team's variant).
    out["BoostFlame"] = dict(out["BoostFlameOrange"])
    out["BoostCore"] = dict(
        Looping="true", Duration=1, MaxParticles=160, StartLifetime=0.1, LifetimeVariation=0.25, StartSpeed=10,
        SpeedVariation=0.2, StartSize=0.42, SizeVariation=0.2, StartColor=(1, 0.95, 0.85, 1),
        SizeOverLifetimeEnabled="true", EndSize=0.12, VelocityStretch=0.025, FadeOutFraction=0.5,
        EmissionRateOverTime=320, Shape="Cone", ShapeRadius=0.05, ConeAngle=3, SimulationSpace="Local",
        MaterialAsset=material("FxHotCore"))
    out["BoostSmoke"] = smoke(
        Looping="true", Duration=1, MaxParticles=120, StartLifetime=0.7, LifetimeVariation=0.35, StartSpeed=3.0,
        SpeedVariation=0.4, StartSize=0.25, SizeVariation=0.3, StartColor=(0.34, 0.35, 0.38, 0.22),
        SizeOverLifetimeEnabled="true", EndSize=0.9, Drag=2.5, Buoyancy=0.4, TurbulenceStrength=1.2,
        TurbulenceFrequency=0.8, EmissionRateOverTime=45, Shape="Cone", ShapeRadius=0.12, ConeAngle=14,
        SmokeLightingStrength=0.6, SmokeAmbient=0.4)

    # ---- Goal explosion: flash, team fireball, sparks, lit smoke, drifting embers ----------------------------------
    out["GoalFlash"] = dict(
        MaxParticles=40, StartLifetime=0.4, LifetimeVariation=0.3, StartSpeed=4, SpeedVariation=0.5, StartSize=8.0,
        SizeVariation=0.3, StartColor=(1, 1, 1, 1), SizeOverLifetimeEnabled="true", EndSize=15.0,
        FadeOutFraction=0.85, Shape="Sphere", ShapeRadius=0.8, MaterialAsset=material("FxFlash"))
    for team, colour in TEAMS.items():
        out[f"GoalFireball{team}"] = dict(
            MaxParticles=260, StartLifetime=1.1, LifetimeVariation=0.4, StartSpeed=20, SpeedVariation=0.6,
            StartSize=3.4, SizeVariation=0.5, StartColor=colour + (1,), ColorOverLifetimeEnabled="true",
            EndColor=dim(colour, 0.35, 0.0), SizeOverLifetimeEnabled="true", EndSize=1.4, GravityModifier=0.1,
            Drag=3.0, RotationSpeed=60, RotationSpeedVariation=1, FadeOutFraction=0.65, Shape="Sphere",
            ShapeRadius=1.2, MaterialAsset=material(f"FxGlow{team}"))
        out[f"GoalSparks{team}"] = dict(
            MaxParticles=320, StartLifetime=1.2, LifetimeVariation=0.45, StartSpeed=27, SpeedVariation=0.55,
            StartSize=0.16, SizeVariation=0.4, StartColor=(1, 0.95, 0.85, 1), ColorOverLifetimeEnabled="true",
            EndColor=colour + (0.0,), GravityModifier=1.2, Drag=1.1, VelocityStretch=0.04, FadeOutFraction=0.5,
            Shape="Sphere", ShapeRadius=0.6, MaterialAsset=material(f"FxGlow{team}"), CollisionEnabled="true",
            CollisionMode="Bounce", CollisionBounce=0.4, CollisionDampening=0.35, CollisionLifetimeLoss=0.2,
            CollisionRadius=0.08, CollisionMaxChecksPerFrame=160)
        out[f"GoalEmbers{team}"] = dict(
            MaxParticles=200, StartLifetime=3.0, LifetimeVariation=0.4, StartSpeed=11, SpeedVariation=0.6,
            StartSize=0.26, SizeVariation=0.5, StartColor=colour + (1,), GravityModifier=0.1, Drag=1.3,
            TurbulenceStrength=2.5, TurbulenceFrequency=0.35, FadeInFraction=0.05, FadeOutFraction=0.5,
            Shape="Sphere", ShapeRadius=1.5, MaterialAsset=material(f"FxGlow{team}"))
    out["GoalSmoke"] = smoke(
        MaxParticles=90, StartLifetime=3.0, LifetimeVariation=0.35, StartSpeed=8, SpeedVariation=0.5, StartSize=2.5,
        SizeVariation=0.4, StartColor=(0.3, 0.31, 0.34, 0.45), SizeOverLifetimeEnabled="true", EndSize=6.5,
        Drag=2.4, Buoyancy=0.35, TurbulenceStrength=1.4, TurbulenceFrequency=0.25, Shape="Sphere", ShapeRadius=2.0,
        SoftParticleDistance=1.0, SmokeLightingStrength=0.8, SmokeAmbient=0.35)
    # The scene's Goal Explosion entity keeps its own asset: the fireball (GoalExplosion swaps in the team's).
    out["GoalExplosion"] = dict(out["GoalFireballOrange"])

    # ---- Impacts (ImpactEffects): a cone along the hit surface's normal ------------------------------------------
    out["ImpactSparks"] = dict(
        MaxParticles=260, StartLifetime=0.45, LifetimeVariation=0.4, StartSpeed=12, SpeedVariation=0.6,
        StartSize=0.1, SizeVariation=0.4, StartColor=(1, 0.85, 0.55, 1), ColorOverLifetimeEnabled="true",
        EndColor=(1, 0.3, 0.05, 0), GravityModifier=1.3, Drag=0.6, VelocityStretch=0.035, FadeOutFraction=0.4,
        Shape="Cone", ShapeRadius=0.15, ConeAngle=62, MaterialAsset=material("FxSpark"), CollisionEnabled="true",
        CollisionMode="Bounce", CollisionBounce=0.35, CollisionDampening=0.4, CollisionLifetimeLoss=0.2,
        CollisionRadius=0.04, CollisionMaxChecksPerFrame=128)
    out["ImpactDust"] = smoke(
        MaxParticles=120, StartLifetime=0.8, LifetimeVariation=0.35, StartSpeed=4.0, SpeedVariation=0.5,
        StartSize=0.4, SizeVariation=0.4, StartColor=(0.5, 0.51, 0.54, 0.35), SizeOverLifetimeEnabled="true",
        EndSize=1.6, Drag=3.5, Buoyancy=0.2, TurbulenceStrength=0.8, Shape="Cone", ShapeRadius=0.3, ConeAngle=75,
        SmokeLightingStrength=0.7, SmokeAmbient=0.45)
    out["ImpactFlash"] = dict(
        MaxParticles=24, StartLifetime=0.14, LifetimeVariation=0.2, StartSpeed=0, SpeedVariation=0, StartSize=1.8,
        SizeVariation=0.2, StartColor=(1, 1, 1, 0.9), SizeOverLifetimeEnabled="true", EndSize=3.4,
        FadeOutFraction=0.9, Shape="Point", MaterialAsset=material("FxFlash"))
    for team, colour in TEAMS.items():
        out[f"BallHit{team}"] = dict(
            MaxParticles=200, StartLifetime=0.32, LifetimeVariation=0.35, StartSpeed=16, SpeedVariation=0.5,
            StartSize=0.22, SizeVariation=0.4, StartColor=colour + (1,), ColorOverLifetimeEnabled="true",
            EndColor=dim(colour, 0.5, 0.0), Drag=2.0, VelocityStretch=0.035, FadeOutFraction=0.5, Shape="Cone",
            ShapeRadius=0.2, ConeAngle=70, MaterialAsset=material(f"FxGlow{team}"))
    return out


# ---- Sprites -------------------------------------------------------------------------------------------------------

def soft_glow(size=128):
    """White, alpha falling smoothly from a bright core to nothing at the edge."""
    y, x = np.mgrid[0:size, 0:size]
    r = np.hypot(x - (size - 1) / 2, y - (size - 1) / 2) / (size / 2)
    alpha = 0.85 * np.clip(1 - r * r, 0, 1) ** 1.5 + 0.15 * np.exp(-(r / 0.25) ** 2)
    return np.clip(alpha / alpha.max(), 0, 1)


def value_noise(size, cells, rng):
    grid = rng.random((cells + 1, cells + 1))
    t = np.linspace(0, cells, size, endpoint=False)
    i = t.astype(int)
    f = t - i
    f = f * f * (3 - 2 * f)
    a = grid[np.ix_(i, i)]
    b = grid[np.ix_(i, i + 1)]
    c = grid[np.ix_(i + 1, i)]
    d = grid[np.ix_(i + 1, i + 1)]
    fy, fx = f[:, None], f[None, :]
    return (a * (1 - fx) + b * fx) * (1 - fy) + (c * (1 - fx) + d * fx) * fy


def smoke_puff(size=128):
    """A soft round puff broken up by billowing noise."""
    rng = np.random.default_rng(7)
    noise = sum(value_noise(size, cells, rng) * weight for cells, weight in ((4, 0.5), (8, 0.3), (16, 0.2)))
    y, x = np.mgrid[0:size, 0:size]
    r = np.hypot(x - (size - 1) / 2, y - (size - 1) / 2) / (size / 2)
    falloff = np.clip(1 - r, 0, 1) ** 1.4
    alpha = np.clip(falloff * (0.45 + 1.1 * noise) - 0.08, 0, 1)
    return alpha / alpha.max()


def write_sprite(name, alpha, luminance=None):
    rgb = np.ones(alpha.shape) if luminance is None else luminance
    pixels = np.dstack([rgb, rgb, rgb, alpha])
    path = os.path.join(ROOT, "Textures", f"{name}.png")
    Image.fromarray((np.clip(pixels, 0, 1) * 255 + 0.5).astype(np.uint8), "RGBA").save(path)
    write_meta(path)


# ---- Files ---------------------------------------------------------------------------------------------------------

def fmt(value):
    if isinstance(value, tuple):
        return ",".join(fmt(v) for v in value)
    if isinstance(value, float):
        text = f"{value:.4f}".rstrip("0").rstrip(".")
        return text if text not in ("", "-0") else "0"
    return str(value)


def write_meta(path):
    meta = path + ".plutometa"
    asset_id = uuid.uuid4().hex
    if os.path.exists(meta):
        match = re.search(r"^ID\t([0-9a-f]{32})", open(meta, encoding="utf-8").read(), re.M)
        if match:
            asset_id = match.group(1)
    with open(meta, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(f"PLUTOASSET\t1\nID\t{asset_id}\nIMPORTER_VERSION\t1\n")


def write_asset(path, text):
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)
    write_meta(path)


def main():
    write_sprite("FxSoftGlow", soft_glow())
    puff = smoke_puff()
    write_sprite("FxSmokePuff", puff, 0.75 + 0.25 * puff)
    for name, (emission, sprite) in MATERIALS.items():
        write_asset(os.path.join(ROOT, "Materials", f"{name}.plutomaterial"),
                    "Color=1,1,1,1\nSurfaceType=Standard\nAlphaMode=Blend\nCastsShadow=false\nTwoSided=true\n"
                    f"Metallic=0\nRoughness=1\nEmission={fmt(emission)}\n"
                    f"AlbedoTexture=project://Textures/{sprite}.png\n"
                    "ShaderGraph=engine://builtin/shadergraph/default-lit\n")
    for name, overrides in effects().items():
        settings = dict(BASE)
        settings.update(overrides)
        lines = ["ParticleSystemVersion=2"] + [f"{key}={fmt(value)}" for key, value in settings.items()]
        write_asset(os.path.join(ROOT, "Effects", f"{name}.plutoparticles"), "\n".join(lines) + "\n")
    print(f"Wrote {len(MATERIALS)} materials, 2 sprites and {len(effects())} effects.")


if __name__ == "__main__":
    main()
