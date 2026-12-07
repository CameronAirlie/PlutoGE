#ifndef PLUTO_VOLUMETRIC_CLOUD_DENSITY
#define PLUTO_VOLUMETRIC_CLOUD_DENSITY
// Cloud density shared by the cloud pass (VolumetricCloud.slang) and the cloud
// shadow map (CloudShadow.slang), so shadows match the clouds drawn above them.
// CloudOcclusion.cpp mirrors it on the CPU for the deck's mean extinction.
// Include CloudNoise.slang first.
//
// Three scales of baked noise (CloudNoiseVolume.h) build a cloud:
//  - weather, 8 base features across: where the deck is thicker or clearer
//    and how tall its clouds grow;
//  - shape, features of 1 / baseScale: Perlin-Worley masses already eroded
//    into billows by three Worley octaves, cut by the coverage threshold
//    under a height profile that gives flat bases and rounded, narrowing tops;
//  - detail, features of 1 / detailScale: Worley fBm that erodes the edges,
//    wispy toward the base and billowy toward the top, distorted by the shape
//    noise so it does not read as a grid.

// Noise inputs of one cloud volume, from BuildSceneAtmosphere's cloud packet.
struct CloudDensityParameters
{
    float coverage;    // lane 0.w
    float3 windOffset; // lane 1.xyz
    float density;     // lane 1.w
    float baseScale;   // lane 4.w
    float detailScale; // lane 5.x
    float erosion;     // lane 5.y
    float cloudHeight;      // quality bits 16-23: 0 flat layers low in the volume, 1 towers through all of it
    float weatherVariation; // quality bits 24-31: how far coverage and cloud height vary across the deck
};

// The packet's cloudHeight and weatherVariation, from the effect's quality bits (VolumetricCloudShape in BasicRenderer.h).
float2 cloudShapeControls(uint quality)
{
    return float2(float((quality >> 16u) & 255u), float(quality >> 24u)) * (1.0 / 255.0);
}

// Vertical profile of a cloud of the given type at height (0 at the volume's floor, 1 at its top): the share of the
// shape noise that survives there. x is the profile, y the height relative to the cloud's own top.
float2 cloudHeightProfile(float height, float type)
{
    const float top = lerp(0.3, 1.0, type);
    const float relative = height / top;
    // Bases are flat: density reaches its full value 5% of the volume above the floor. Tops narrow from partway
    // up, sooner for low layers, so only the cores of the shape noise reach them and they round off.
    const float profile = smoothstep(0.0, 0.05, height) * (1.0 - smoothstep(lerp(0.25, 0.45, type), 1.0, relative));
    return float2(profile, relative);
}

// Density at a world position whose volume-local position is local (the unit
// box). Zero outside the box.
float cloudDensityLocal(float3 worldPosition, float3 local, CloudDensityParameters cloud)
{
    if (any(abs(local) > 0.5))
        return 0.0;
    const float height = local.y + 0.5;
    const float edge = min(0.5 - abs(local.x), 0.5 - abs(local.z));
    const float edgeFade = smoothstep(0.0, 0.07, edge);
    if (edgeFade <= 0.0 || cloud.density <= 0.0 || height <= 0.0)
        return 0.0;
    float3 p = worldPosition + cloud.windOffset;

    // A column is cloudy where any height in it is, so the sky closes faster than the volume fills. Coverage^1.4 is
    // the share of the volume that keeps about Coverage of the sky clouded (half coverage: about 60% from below).
    // It thins over the outer 15% of the box's sides, so a deck breaks up into scattered clouds toward its edge
    // rather than ending in a wall. The weather map then thickens and clears it, most at half coverage, so an
    // overcast or clear sky stays so, and lets the clouds grow taller where it is thick.
    float coverage = pow(saturate(cloud.coverage), 1.4) * smoothstep(0.0, 0.15, edge);
    float type = cloud.cloudHeight;
    if (cloud.weatherVariation > 0.0)
    {
        const float3 weather = cloudShapeNoise(float3(p.x, 0.0, p.z) * (cloud.baseScale * (1.0 / 32.0)) +
                                               float3(0.0, 0.37, 0.0));
        coverage = saturate(coverage + (weather.z - 0.5) * 4.0 * coverage * (1.0 - coverage) * cloud.weatherVariation);
        type = saturate(type + (weather.z + weather.x - 1.0) * cloud.weatherVariation);
    }
    coverage = max(coverage, 0.001);
    const float2 profile = cloudHeightProfile(height, type);
    if (profile.x <= 0.0)
        return 0.0;

    // Tops lean downwind by up to half a base feature.
    const float windLength = length(cloud.windOffset.xz);
    if (windLength > 1.0)
        p.xz += cloud.windOffset.xz * (height * height * 0.5 / (cloud.baseScale * windLength));
    const float3 shape = cloudShapeNoise(p * (cloud.baseScale * 0.25));
    // As coverage closes, the shape's lows fill in, so an overcast deck is solid rather than full of thin spots.
    const float base = lerp(shape.x, 1.0, smoothstep(0.75, 1.0, coverage) * 0.6);
    // Remapping above the coverage threshold leaves density zero wherever the shape is below it, so the detail
    // sample below can be skipped there without changing the result.
    float density = saturate((base * profile.x - (1.0 - coverage)) / coverage);
    if (density <= 0.0)
        return 0.0;
    if (cloud.erosion > 0.001)
    {
        const float3 distortion = float3(shape.z - 0.5, shape.y - 0.5, 0.5 - shape.z) * 0.3;
        const float detail = cloudShapeNoise(p * (cloud.detailScale * 0.125) + distortion).y;
        const float erosion = lerp(detail, 1.0 - detail, saturate(profile.y * 3.0)) * cloud.erosion;
        density = saturate((density - erosion) / max(1.0 - erosion, 0.001));
    }
    // Clouds thin toward their base, where updrafts carry less water.
    return density * lerp(0.6, 1.0, saturate(profile.y * 3.0)) * edgeFade * cloud.density;
}
#endif
