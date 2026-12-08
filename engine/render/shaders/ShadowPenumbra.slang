// Contact-hardening shadows (docs/CONTACT_HARDENING_SHADOWS.md): a light of angular radius a casts a penumbra whose
// half-width grows with the distance d from the occluder to the receiver, d * tan(a). A shadow filter estimates d from
// the mean depth of the blockers around the receiver (percentage-closer soft shadows, Fernando 2005), then filters
// with a tent of that half-width. One module serves every filter that widens this way (the virtual shadow map's
// resident tent and the cascades' bilinear tent): each gathers its own depths into a ShadowBlockers, turns them into
// the penumbra's world half-width, and asks for the tent that covers it on its texels. It reads no bindings, so any
// filter can include it.
#ifndef PLUTO_SHADOW_PENUMBRA
#define PLUTO_SHADOW_PENUMBRA

#include "../include/PlutoGE/render/VirtualShadowConfig.h"

// The blockers a search found: occluder depths nearer the light than the receiver at their texel.
struct ShadowBlockers
{
    float depthSum;
    float count;
};

ShadowBlockers shadowBlockersNone()
{
    ShadowBlockers blockers;
    blockers.depthSum = 0.0;
    blockers.count = 0.0;
    return blockers;
}

// Adds the gathered occluder depths `stored` that lie nearer the light than `receiver` (the receiver plane at each
// texel), counting only lanes `valid` marks.
void addShadowBlockers(inout ShadowBlockers blockers, float4 stored, float4 receiver, float4 valid)
{
    const float4 blocking = float4(stored < receiver) * valid;
    blockers.depthSum += dot(stored, blocking);
    blockers.count += dot(blocking, float4(1.0));
}

// The penumbra's world half-width at a receiver at `receiverDepth`, from the mean depth of `blockers`, for a light
// whose angular radius has tangent `tanAngularRadius`; `depthToWorld` converts a depth difference to world distance
// along the light. Zero without blockers: the receiver is lit throughout the search.
float penumbraHalfWidth(ShadowBlockers blockers, float receiverDepth, float depthToWorld, float tanAngularRadius)
{
    if (blockers.count <= 0.0)
        return 0.0;
    return max(receiverDepth - blockers.depthSum / blockers.count, 0.0) * depthToWorld * tanAngularRadius;
}

// The tent half-width, in texels of world size `texelWorld`, that covers a penumbra of world half-width `halfWidth`:
// the tent's own one-texel reconstruction combined in quadrature with the penumbra, so a level change (texels twice as
// wide) barely changes the result.
float penumbraTexels(float halfWidth, float texelWorld)
{
    const float texels = halfWidth / max(texelWorld, 0.000001);
    return sqrt(1.0 + texels * texels);
}

// penumbraTexels, never narrower than `minimumSupport` (the softness tent: the shadow right at a contact) nor wider
// than `maximumSupport` (what the filter's footprint holds).
float penumbraSupport(float halfWidth, float texelWorld, float minimumSupport, float maximumSupport)
{
    return clamp(penumbraTexels(halfWidth, texelWorld), minimumSupport, max(minimumSupport, maximumSupport));
}

#endif
