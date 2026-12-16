# Decals

PlutoGE decals are box-projected into a decal buffer after the depth prepass and
before surfaces shade. Lighting, shadows, reflections and GI therefore see the
decal's colour, normal map and roughness/metallic, as if they were part of the
surface. Decals are clipped by both the projector volume and the receiving
surface normal.

## Bullet impact

Use the physics hit directly:

```cpp
PlutoGE::scene::PhysicsRaycastHit hit;
if (scene.Raycast(muzzlePosition, shotDirection, 1000.0f, hit, playerEntityId))
{
    scene.SpawnDecal(
        hit,
        "Materials/BulletHole.pgemat",
        glm::vec2(0.12f),
        0.06f, // projection depth
        30.0f, // lifetime; zero means permanent
        2.0f); // fade duration
}
```

The helper places the projector just above the hit point and aligns its local
Z axis with the hit normal. The returned entity can be parented, tagged, tinted,
or destroyed like any other entity.

## Authored decals

Add a `Decal Component` to an entity in the inspector, select its material asset,
and use the entity scale as `(width, height, projection depth)`. The material's
albedo map should normally contain transparency and use Mask or Blend alpha mode.
`Normal Cutoff` prevents projection across sharp
corners: `1` accepts only parallel surfaces, `0` accepts surfaces within 90
degrees, and `-1` disables angle rejection.

`Lifetime` of zero keeps the decal indefinitely. For temporary decals,
`Fade Duration` controls the alpha fade at the end of the lifetime.

## C# scripting

The scripting API accepts either a raycast hit or an explicit point and normal:

```csharp
if (Physics.Raycast(origin, direction, 1000.0f, player, out var hit))
{
    GameObject? decal = Decals.Spawn(
        hit,
        "Materials/BulletHole.pgemat",
        new Vector2(0.12f, 0.12f),
        depth: 0.06f,
        lifetime: 30.0f,
        fadeDuration: 2.0f);
}
```

`KinematicFpsController` exposes `bulletHoleMaterial`, `bulletHoleSize`,
`bulletHoleDepth`, `bulletHoleLifetime`, and `bulletHoleFadeDuration`. Assigning
the material enables bullet holes; leaving it empty disables them. The controller
reuses its weapon raycast for damage and decal placement.

Material-reference strings can use `[MaterialAsset]` alongside
`[SerializedField]` to get a filtered material dropdown and material
drag-and-drop support in the script inspector.

## What a decal changes

Each decal has three switches in the inspector, saved only when changed (older
scenes load unchanged):

| Inspector row | Default | Effect |
| --- | --- | --- |
| Affects Albedo | on | Paints the material's colour and albedo map, times the tint. |
| Affects Normal | on | Bends lighting with the material's normal texture. Without a normal texture, nothing changes and the inspector says so. **Normal Strength** (0-4, default 1) scales the bumps. |
| Affects Roughness/Metallic | off | Replaces the surface's roughness and metallic with the material's factors: puddles (roughness 0.1), exposed metal (metallic 1). |

The decal's alpha (albedo map alpha in Blend mode, times the tint's alpha and the
lifetime fade) blends every channel, so one texture's alpha shapes a scratch's
colour, bumps and shine together. Overlapping decals blend in the order drawn.

Meshes have a **Receive Decals** toggle next to Cast Shadows. Turn it off for
characters, vehicles and pickups so blood or scorch marks on the floor do not
paint them as they pass through.

## How it renders

`Decals.slang bufferMain` draws each decal as a fullscreen triangle, scissored to
its projector box, into three targets at render size (`DecalBufferConfig.h`):
albedo (sRGB), normal (encoded world normal) and roughness/metallic, all
premultiplied by coverage. The receiver's facing for `Normal Cutoff` and for the
normal map's tangent frame comes from the depth buffer. Every opaque lit shader
(`BasicLit.slang applyDecalBuffer`) reads the three targets before wetness and
lighting; meshes with Receive Decals off skip them. Glass and other transparent
surfaces never receive decals.

The buffer needs the depth prepass. In the rare frames without one (some debug
views), decals fall back to the older path: albedo composited over the lit image,
without normals or roughness/metallic.

Not supported yet: emissive decals.
