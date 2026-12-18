// Baked environment reflections: reflection captures and how the baked ambient volumes adjust them
// (docs/BAKED_ENVIRONMENT_LIGHTING.md). Shared by the forward surface shader (BasicLit.slang) and the deferred probe
// resolve (DiffuseProbeResolve.slang), so both apply identical terms. Requires SceneLightingParameters.slang and
// AmbientProbeSampling.slang.
//
//  - Sky reflection occlusion: a reflection that would show the sky is scaled by the probes' sky visibility along
//    it, so glossy floors indoors stop mirroring a sky they cannot see.
//  - Capture relighting: a capture is a snapshot from one point at bake time. Scaling its reflection by the volume's
//    irradiance relative to the capture's own (the normalisation of Lazarov, "Getting More Physical in Call of Duty:
//    Black Ops II", 2013) darkens corners the capture point could not see into and makes captures follow the live
//    sky and time of day.
#ifndef PLUTO_BAKED_ENVIRONMENT
#define PLUTO_BAKED_ENVIRONMENT

// Brighter than this, relighting would amplify a capture's noise and its missing detail; a capture made under
// darker lighting than the scene is shown in stays dimmer than it should.
static const float BakedCaptureRelightLimit = 4.0;
// Sky visibility is read at least this far above the receiver's tangent plane: below it the probes see the
// receiver's own surface, which cannot occlude its reflection.
static const float BakedReflectionMinimumElevation = 0.2;

float bakedLuminance(float3 color) { return dot(color, float3(0.2126, 0.7152, 0.0722)); }

// iblSettings[index].x: 0 without a capture, otherwise these bits (BasicRenderer packs them from BasicIblCapture).
static const uint IblCaptureEnabled = 1u;
// Looked up by direction alone, not projected onto the box (scene::IblCaptureVolume::infiniteProjection).
static const uint IblCaptureInfiniteProjection = 2u;
// Reflections only: no irradiance, so diffuse light under the capture stays the other ambient terms (realtime captures).
static const uint IblCaptureSpecularOnly = 4u;

// Captures in use this frame: indices 0 to this, most specific first.
int iblCaptureCount() { return int(iblParameters.x + 0.5); }

uint iblCaptureFlags(int index) { return uint(max(iblSettings[index].x, 0.0) + 0.5); }
bool iblInfiniteProjection(int index) { return (iblCaptureFlags(index) & IblCaptureInfiniteProjection) != 0u; }
bool iblSpecularOnly(int index) { return (iblCaptureFlags(index) & IblCaptureSpecularOnly) != 0u; }

// 1 inside capture `index`'s box, fading to 0 at its faces over the blend distance.
float iblWeight(int index, float3 position)
{
    if (iblSettings[index].x < 0.5) return 0;
    const float3 local = position - iblOriginIntensity[index].xyz;
    const float3 edge = min(local, iblSizeBlend[index].xyz - local);
    const float distance = min(edge.x, min(edge.y, edge.z));
    if (distance < 0) return 0;
    return iblSizeBlend[index].w > 0 ? saturate(distance / iblSizeBlend[index].w) : 1;
}

// Capture `index`'s diffuse light as cosine-weighted mean radiance (irradiance / pi), the convention of the probe
// grid, the sky and DDGI. The capture's coefficients (RhiSceneRenderer) are cosine-convolved with the full band
// factors (pi, 2pi/3, pi/4), so they evaluate to irradiance itself.
float3 iblDiffuse(int index, float3 n)
{
    const float basis[9] = {0.282095, 0.488603*n.y, 0.488603*n.z, 0.488603*n.x,
        1.092548*n.x*n.y, 1.092548*n.y*n.z, 0.315392*(3*n.z*n.z-1),
        1.092548*n.x*n.z, 0.546274*(n.x*n.x-n.y*n.y)};
    float3 irradiance = float3(0);
    for (int coefficient = 0; coefficient < 9; ++coefficient)
        irradiance += iblIrradiance[index * 9 + coefficient].rgb * basis[coefficient];
    return max(irradiance, 0.0) * (iblOriginIntensity[index].w / 3.14159265358979);
}

// Bit i set: capture i's box contains `position` (PLUTO_MAX_IBL_CAPTURES is at most 32). The one pass over every
// resident capture; the blends below visit only the set bits.
uint iblCaptureMask(float3 position)
{
    uint mask = 0u;
    const int count = iblCaptureCount();
    for (int index = 0; index < count; ++index)
    {
        const float3 local = position - iblOriginIntensity[index].xyz;
        if (iblSettings[index].x > 0.5 && all(local >= 0.0) && all(local <= iblSizeBlend[index].xyz))
            mask |= 1u << uint(index);
    }
    return mask;
}

// Visits the captures covering `position`, most specific first, each with its blend weight: its own coverage times
// the coverage the earlier ones left. Stops once they cover the point fully, so a receiver deep inside one capture
// tests none after it. `sum` ends as the total weight (the coverage, up to 1).
struct CaptureBlend
{
    float3 position;
    uint mask; // the captures left to visit (iblCaptureMask)
    float sum;

    [mutating] bool next(out int capture, out float weight)
    {
        while (mask != 0u && sum < 0.9999)
        {
            const int candidate = int(firstbitlow(mask));
            mask &= mask - 1u;
            const float own = iblWeight(candidate, position) * (1.0 - sum);
            sum += own;
            if (own > 0.0)
            {
                capture = candidate;
                weight = own;
                return true;
            }
        }
        capture = 0;
        weight = 0.0;
        return false;
    }
};

// `mask` from iblCaptureMask(position): a fragment that blends several times computes it once.
CaptureBlend captureBlend(float3 position, uint mask)
{
    CaptureBlend blend;
    blend.position = position;
    blend.mask = mask;
    blend.sum = 0.0;
    return blend;
}

CaptureBlend captureBlend(float3 position) { return captureBlend(position, iblCaptureMask(position)); }

bool iblRelightsFromAmbient(int index) { return iblSettings[index].w > 0.5; }

// The factor scaling capture `index`'s reflection at a receiver whose ambient volume supplies `gridIrradiance`.
float iblRelightFactor(int index, float3 normal, float3 gridIrradiance)
{
    if (!iblRelightsFromAmbient(index)) return 1.0;
    const float captured = bakedLuminance(iblDiffuse(index, normal));
    // A black capture has nothing to relight.
    return captured > 0.0001 ? clamp(bakedLuminance(gridIrradiance) / captured, 0.0, BakedCaptureRelightLimit) : 1.0;
}

// The direction a reflection lobe's sky visibility is read along. Rough lobes lean towards the normal (GGX's
// dominant direction, Lagarde and de Rousiers, "Moving Frostbite to PBR", 2014).
float3 bakedReflectionLookup(float3 reflection, float3 normal, float roughness)
{
    const float smoothness = 1.0 - saturate(roughness);
    const float3 dominant = normalize(lerp(normal, reflection, smoothness * (sqrt(smoothness) + roughness)));
    const float elevation = dot(dominant, normal);
    return elevation >= BakedReflectionMinimumElevation
        ? dominant : normalize(dominant + normal * (BakedReflectionMinimumElevation - elevation));
}

// Deferred capture reflections (DeferredSurfaceLighting.slang) relight captures from the G-buffer, which holds the
// luminance of the pixel's relighting irradiance (a grid sample's, or a lightmap's sky-visibility texel's) in the
// material target's z: 8 bits, log-encoded against the frame's reference (lightmapLayers.w, the brightest relighting
// capture's mean radiance). Code 0 says the pixel has none, so its captures reflect unscaled as without a volume;
// codes 1 to 255 run evenly in log from CaptureRelightStopsBelow under the reference to CaptureRelightStopsAbove over
// it, 1/16 stop (4.5%) apart. The relight factor is clamped to BakedCaptureRelightLimit, so luminance far above the
// brightest capture is never needed, and far below it the reflection is nearly black. Writers dither the rounding
// (unbiased; a temporal resolve averages it away), which keeps smooth lightmap gradients from banding.
static const float CaptureRelightStopsBelow = 12.0;
static const float CaptureRelightStopsAbove = 4.0;

float encodeCaptureRelight(bool relit, float luminance, float reference, float dither)
{
    if (!relit) return 0.0;
    const float stops = log2(max(luminance, 1e-30) / max(reference, 1e-30));
    const float t = saturate((stops + CaptureRelightStopsBelow) / (CaptureRelightStopsBelow + CaptureRelightStopsAbove));
    return (1.0 + min(floor(t * 254.0 + saturate(dither)), 254.0)) / 255.0;
}

// False for code 0 (no relighting irradiance); else `luminance` is the encoded one.
bool decodeCaptureRelight(float encoded, float reference, out float luminance)
{
    const float code = round(saturate(encoded) * 255.0);
    luminance = reference * exp2((code - 1.0) / 254.0 * (CaptureRelightStopsBelow + CaptureRelightStopsAbove) -
                                 CaptureRelightStopsBelow);
    return code >= 1.0;
}

// The share of a sky reflection the volume leaves visible.
float bakedSkyReflectionVisibility(DiffuseGridSample grid, float3 reflection, float3 normal, float roughness)
{
    return grid.coverage > 0 ? evaluateSkyVisibility(grid.skyVisibility, bakedReflectionLookup(reflection, normal, roughness)) : 1.0;
}

#endif
