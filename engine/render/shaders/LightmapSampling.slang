// Lightmaps (docs/BAKED_LIGHTING.md): static draws sample baked light from an atlas of one or more pages through their
// secondary UVs.
// The atlas holds render::LightmapEncoding::IrradianceShadowMask: rgb is cosine-weighted mean radiance (irradiance /
// pi, the convention every ambient layer multiplies by the diffuse response), a is the directional light's static
// shadow mask. An optional Directionality layer turns the radiance towards the shading normal (sampleLightmap).
// Requires SceneLightingParameters.slang (bakedLighting, lightmapLayers, lightmapLayersExtra) and SurfaceFeatures.slang.

// BasicRenderer::LightmapAtlasSlot / LightmapAtlasBinding (equal: OpenGL uses the binding as the texture unit). Glass (blended, never lightmapped) leaves it out: its
// pipeline is at OpenGL's fragment sampler limit.
#ifndef PLUTO_GLASS
// One slice per page and layer (render::StackLightmapLayers): slice = page * layers + layer.
[[vk::binding(42, 0)]] Sampler2DArray lightmapAtlas : register(t42, space0);
#endif

// The indirect target's alpha for lightmapped surfaces (DiffuseResponse.slang lists every code): baked bounce light
// that DDGI and SSGI keep (they replace only at 0.5 and above) and screen-space AO still darkens.
static const float BakedIndirectAlpha = 0.375;

// The atlas coordinate of a vertex: uv2 through the draw's rect (BasicDraw::lightmap, xy scale and zw offset). The
// integer part of x is the page (LightmapRect::Packed); every texel of a draw lies inside its page's padding, so
// interpolation never crosses a page. z is 1 for lightmapped draws, so it stays 1 across their triangles; -1 for static
// meshes without texels (LightmapRect::staticReceiver); 0 otherwise.
float3 lightmapCoordinate(float2 uv2, float4 scaleOffset)
{
    if (scaleOffset.x > 0.0)
        return float3(uv2 * scaleOffset.xy + scaleOffset.zw, 1.0);
    return float3(0.0, 0.0, scaleOffset.z < -0.5 ? -1.0 : 0.0);
}

struct LightmapSample
{
    bool present;
    float3 radiance;  // mean radiance from baked sources, turned towards the shading normal when the bake is directional
    float shadowMask; // 1 lit, 0 in static shadow; 1 without a mask
    // The texel's sky visibility (render::LightmapEncoding::SkyVisibility: w share, xyz gradient), scaled by the bake's
    // reflection occlusion; valid when hasSkyVisibility.
    bool hasSkyVisibility;
    float4 skyVisibility;
};

#ifndef PLUTO_GLASS
// The array coordinate of a chart coordinate in `layer` (render::StackLightmapLayers): the page UV and the slice of that
// page's layer. Slices never bleed into each other, so bilinear reads need no clamp.
float3 lightmapLayerCoordinate(float2 coordinate, int layer)
{
    const float page = floor(coordinate.x);
    const float layers = max(lightmapLayers.x, 1.0);
    return float3(coordinate.x - page, coordinate.y, page * layers + float(layer));
}

// Where a lightmap read lands: one bilinear tap, or a cubic B-spline over the 4x4 texels around the point as four
// bilinear taps (Sigg and Hadwiger, GPU Gems 2 ch. 20), the filter Unity's and Unreal's lightmaps use. It hides the
// texel grid, the diamonds and steps bilinear reads leave in gradients and baked shadow edges, at a slight blur. Its
// reach of 2 texels past the point stays inside a chart's padding (2 texels by default, dilated into), so it never
// reads a neighbour's light. lightmapLayersExtra.y switches it on (scene::LightmapFilter); zw are the atlas size.
struct LightmapFootprint
{
    float2 uv[4];
    float4 weights;
    bool bicubic;
};

LightmapFootprint lightmapFootprint(float2 pageUv)
{
    LightmapFootprint footprint;
    footprint.bicubic = lightmapLayersExtra.y > 0.5;
    footprint.uv[0] = pageUv;
    footprint.uv[1] = pageUv;
    footprint.uv[2] = pageUv;
    footprint.uv[3] = pageUv;
    footprint.weights = float4(1.0, 0.0, 0.0, 0.0);
    if (!footprint.bicubic)
        return footprint;
    const float2 size = lightmapLayersExtra.zw;
    const float2 texel = pageUv * size - 0.5;
    const float2 base = floor(texel);
    const float2 f = texel - base;
    const float2 f2 = f * f;
    const float2 f3 = f2 * f;
    // B-spline weights of the texels at base - 1, base, base + 1 and base + 2; each pair becomes one bilinear tap
    // placed between its texels in proportion to their weights.
    const float2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    const float2 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    const float2 w3 = f3 / 6.0;
    const float2 w2 = 1.0 - w0 - w1 - w3;
    const float2 g0 = w0 + w1;
    const float2 g1 = w2 + w3;
    const float2 h0 = (base - 0.5 + w1 / g0) / size;
    const float2 h1 = (base + 1.5 + w3 / g1) / size;
    footprint.uv[0] = float2(h0.x, h0.y);
    footprint.uv[1] = float2(h1.x, h0.y);
    footprint.uv[2] = float2(h0.x, h1.y);
    footprint.uv[3] = float2(h1.x, h1.y);
    footprint.weights = float4(g0.x * g0.y, g1.x * g0.y, g0.x * g1.y, g1.x * g1.y);
    return footprint;
}

// The filtered texel of one slice of the atlas texture array.
float4 sampleLightmapSlice(LightmapFootprint footprint, float slice)
{
    float4 value = footprint.weights.x * lightmapAtlas.SampleLevel(float3(footprint.uv[0], slice), 0.0);
    if (footprint.bicubic)
    {
        value += footprint.weights.y * lightmapAtlas.SampleLevel(float3(footprint.uv[1], slice), 0.0);
        value += footprint.weights.z * lightmapAtlas.SampleLevel(float3(footprint.uv[2], slice), 0.0);
        value += footprint.weights.w * lightmapAtlas.SampleLevel(float3(footprint.uv[3], slice), 0.0);
    }
    return value;
}
#endif

// The baked light at `coordinate` for a surface facing `normal` (world space, after normal mapping). Without a
// directionality layer the normal is unused: lightmaps then hold light for the baked normal only.
LightmapSample sampleLightmap(float3 coordinate, float3 normal)
{
    LightmapSample result;
    result.present = false;
    result.radiance = float3(0.0, 0.0, 0.0);
    result.shadowMask = 1.0;
    result.hasSkyVisibility = false;
    result.skyVisibility = float4(0.0, 0.0, 0.0, 1.0);
#ifndef PLUTO_GLASS
    if (!kSurfaceLightmap || bakedLighting.x < 0.5 || coordinate.z < 0.5)
        return result;
    // The atlas has no mips: its charts are padded for filtered reads at full resolution only. Every layer shares the
    // page coordinate, so one footprint serves them all.
    const float3 page = lightmapLayerCoordinate(coordinate.xy, 0);
    const LightmapFootprint footprint = lightmapFootprint(page.xy);
    const float4 texel = sampleLightmapSlice(footprint, page.z);
    result.present = true;
    result.radiance = max(texel.rgb, float3(0.0, 0.0, 0.0));
    result.shadowMask = bakedLighting.z > 0.5 ? saturate(texel.a) : 1.0;
    if (lightmapLayersExtra.x > -0.5)
    {
        // render::LightmapDirectionalResponse: half-Lambert about the dominant direction, rebalanced so the baked
        // normal gets the stored radiance back. The guard keeps texels filtered across chart seams sane.
        const float4 direction = sampleLightmapSlice(footprint, page.z + lightmapLayersExtra.x);
        result.radiance *= (0.5 + 0.5 * dot(normal, direction.xyz)) / max(direction.w, 0.25);
    }
    if (lightmapLayers.y > -0.5)
    {
        // Occlusion strength blends towards an open sky (share 1, no gradient).
        const float4 sky = sampleLightmapSlice(footprint, page.z + lightmapLayers.y);
        result.hasSkyVisibility = true;
        result.skyVisibility = lerp(float4(0.0, 0.0, 0.0, 1.0), sky, saturate(lightmapLayers.z));
    }
#endif
    return result;
}

// The Lightmap (mode 1) and Lightmap Coverage (mode 2) debug views (PostProcessDebugView, geometryParameters.y),
// written to the albedo target that DisplayOutput.slang shows. facing (0..1, toward the camera) keeps shapes readable.
float3 lightmapDebugColor(float mode, float3 coordinate, LightmapSample lightmap, float facing)
{
    const float shape = 0.55 + 0.45 * facing;
    if (mode < 1.5)
    {
        if (!lightmap.present)
            return float3(0.035, 0.035, 0.035) * shape;
        // Mean radiance through a simple tone curve (the view has no exposure of its own), gamma-encoded: the display
        // target is UNORM and shows debug values as they are.
        const float3 radiance = lightmap.radiance;
        const float3 mapped = radiance / (1.0 + dot(radiance, float3(0.2126, 0.7152, 0.0722)));
        return pow(max(mapped, float3(0.0, 0.0, 0.0)), float3(1.0 / 2.2, 1.0 / 2.2, 1.0 / 2.2));
    }
    float3 tint = float3(0.35, 0.35, 0.37);                       // lit without lightmaps
    if (lightmap.present) tint = float3(0.15, 0.85, 0.25);         // lightmapped
    else if (coordinate.z > 0.5) tint = float3(0.95, 0.80, 0.15);  // has texels; scene lighting is Realtime
    else if (coordinate.z < -0.5) tint = float3(0.95, 0.15, 0.12); // static, left out of the bake
    return tint * shape;
}

// Shadowmask (Shadowmask.h): static geometry's sun shadow is baked, and the realtime shadow holds moving casters only.
bool bakedShadowmask()
{
    return bakedLighting.x > 0.5 && bakedLighting.w > 0.5;
}

// The directional light is Baked: lightmaps and ambient volumes hold all of its light, so surfaces add none of it.
bool directionalLightBaked()
{
    return bakedLighting.x > 0.5 && bakedLighting.y > 1.5;
}
