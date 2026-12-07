// Crown normals (docs/FOLIAGE.md, FoliageTypeAsset::crownNormals): a tree's leaves shade as one crown rather than as
// separate cards. A two-sided leaf's own normal is turned out of the crown (its side facing away from the crown's
// centre), then leans toward the crown's normal, the direction from the centre. Leaf cards' own normals carry little
// meaning, and turned toward the viewer as two-sided shading turns them, a wood's colour followed the view: pale seen
// from above (normals up, toward a high sun), dark side-on (normals level, toward the camera). Leaning on the crown,
// the lit side of a tree is the side the sun is on, from wherever it is seen.
//
// Meshes apply it per vertex (transformSurfaceVertex); impostor cards per pixel in their frame's space, where the
// crown's normal is the card position and the atlas depth (impostorCrownNormal). Mesh leaves then skip the two-sided
// flip toward the viewer (foliageCrownVisibleNormal); a card's atlas holds only the crown's near side.
#ifndef PLUTO_FOLIAGE_CROWN_SLANG
#define PLUTO_FOLIAGE_CROWN_SLANG

// A leaf normal leaned on the crown: crown is the unit direction from the crown's centre, strength in (0, 1].
float3 foliageCrownNormal(float3 leafNormal, float3 crown, float strength)
{
    const float3 outward = dot(leafNormal, crown) < 0.0 ? -leafNormal : leafNormal;
    const float3 leaned = lerp(outward, crown, strength);
    const float lengthSquared = dot(leaned, leaned);
    return lengthSquared > 1e-8 ? leaned * rsqrt(lengthSquared) : crown;
}

// Crown-shaded leaves keep their crown's side rather than turning toward the viewer, so the far side of a crown, seen
// through its gaps, faces away. Specular needs a normal in view (one facing away reaches the grazing Fresnel limit and
// mirrors the sky): such a normal leans just far enough into view, which keeps its side for the light.
float3 foliageCrownVisibleNormal(float3 normal, float3 toViewer)
{
    const float minimumFacing = 0.05;
    const float facing = dot(normal, toViewer);
    return facing >= minimumFacing ? normal : normalize(normal + (minimumFacing - facing) * toViewer);
}

// The same in an impostor frame's space (x right, y up, z toward the viewer; ImpostorLayout.h): corner is the card
// position in [-1, 1] and depth the atlas depth toward the viewer, both in bounds radii, so (corner, depth) is the
// baked surface's offset from the crown's centre. The bake turned two-sided normals toward its viewer, which the crown
// undoes, and the atlas holds the crown's near side only; a result facing away leans into view as a mesh leaf does.
float3 impostorCrownNormal(float3 bakedNormal, float2 corner, float depth, float strength)
{
    const float3 offset = float3(corner, depth);
    const float offsetSquared = dot(offset, offset);
    if (offsetSquared <= 1e-8)
        return bakedNormal;
    const float3 leaned = foliageCrownNormal(bakedNormal, offset * rsqrt(offsetSquared), strength);
    return foliageCrownVisibleNormal(leaned, float3(0.0, 0.0, 1.0));
}

#endif
