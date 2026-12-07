// Crown normals (docs/FOLIAGE.md, FoliageTypeAsset::crownNormals): a tree's leaves shade as one crown rather than as
// separate cards. A two-sided leaf's own normal is turned out of the crown (its side facing away from the crown's
// centre), then leans toward the crown's normal, the direction from the centre. Leaf cards' own normals carry little
// meaning, and turned toward the viewer as two-sided shading turns them, a wood's colour followed the view: pale seen
// from above (normals up, toward a high sun), dark side-on (normals level, toward the camera). Leaning on the crown,
// the lit side of a tree is the side the sun is on, from wherever it is seen.
//
// Meshes apply it per vertex (transformSurfaceVertex); impostor cards per pixel in their frame's space, where the
// crown's normal is the card position and the atlas depth (impostorCrownNormal). Mesh leaves then skip the two-sided
// flip toward the viewer (foliageCrownVisibleNormal); a card's atlas holds only the crown's near side. Environment
// reflections use a normal leaned back toward the viewer (foliageCrownSpecularNormal).
#ifndef PLUTO_FOLIAGE_CROWN_SLANG
#define PLUTO_FOLIAGE_CROWN_SLANG

// The crown is an upright ellipsoid about its centre, not a sphere: a tall conifer as a sphere put its whole lower half
// on the sphere's underside, leaning down out of the sun and sky, so its top and bottom halves shaded apart. An
// ellipsoid's normal at offset p is its gradient, p with the component along the upright axis weighted by verticalScale
// = (horizontal / vertical semi-axis)^2 (BasicDraw::foliageCrownVerticalScale): on a tall crown, small, so the flanks
// face out and only the tip and base turn up and down. up is the unit upright axis in p's space; the result is not unit.
float3 foliageCrownOffset(float3 offset, float3 up, float verticalScale)
{
    return offset + (verticalScale - 1.0) * dot(offset, up) * up;
}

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

// The normal crown leaves reflect their surroundings about (environment and capture reflections). The crown is a shape
// for diffuse light, not a smooth surface: the reflections come from the leaves' own facets, which, turned toward the
// viewer as two-sided leaves are, face the viewer on average. Reflected about the crown's normal, the top of a tree
// seen from the ground mirrored the bright sky overhead while its flanks mirrored the horizon, so the top shaded pale
// grey above a darker lower half. The crown's share (strength) of the normal leans back toward the viewer, so a tree
// reflects alike all over. normal is the visible normal (foliageCrownVisibleNormal), never facing away.
float3 foliageCrownSpecularNormal(float3 normal, float3 toViewer, float strength)
{
    return normalize(lerp(normal, toViewer, strength));
}

// The same in an impostor frame's space (x right, y up, z toward the viewer; ImpostorLayout.h): corner is the card
// position in [-1, 1] and depth the atlas depth toward the viewer, both in bounds radii, so (corner, depth) is the
// baked surface's offset from the crown's centre. The bake turned two-sided normals toward its viewer, which the crown
// undoes, and the atlas holds the crown's near side only; a result facing away leans into view as a mesh leaf does.
// up is the crown's upright axis in the frame's space, verticalScale its shape (foliageCrownOffset).
float3 impostorCrownNormal(float3 bakedNormal, float2 corner, float depth, float strength, float3 up, float verticalScale)
{
    const float upSquared = dot(up, up);
    const float3 offset = upSquared > 1e-8 ? foliageCrownOffset(float3(corner, depth), up * rsqrt(upSquared), verticalScale)
                                           : float3(corner, depth);
    const float offsetSquared = dot(offset, offset);
    if (offsetSquared <= 1e-8)
        return bakedNormal;
    const float3 leaned = foliageCrownNormal(bakedNormal, offset * rsqrt(offsetSquared), strength);
    return foliageCrownVisibleNormal(leaned, float3(0.0, 0.0, 1.0));
}

#endif
