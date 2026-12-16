// Shading voxel-scene hits from the representative surface records (VCTVoxelize.slang) and the probe volume: shared by
// DDGI's voxel ray source (DDGIVoxelTrace.slang) and its reflection trace (DDGIReflectionTrace.slang). Requires
// DDGICommon.slang with PLUTO_DDGI_SAMPLING and VoxelSceneSampling.slang.
#ifndef PLUTO_DDGI_VOXEL_HITS
#define PLUTO_DDGI_VOXEL_HITS

// Each cascade's representative surface per voxel (VCTVoxelize.slang): 5-bit normal and albedo, validity in bit 31.
// OpenGL guarantees eight image units, so these take 5-7 and the atlases follow.
[[vk::binding(5, 0)]] [format("r32ui")] RWTexture3D<uint> surfaceRecord0 : register(u5, space0);
[[vk::binding(6, 0)]] [format("r32ui")] RWTexture3D<uint> surfaceRecord1 : register(u6, space0);
[[vk::binding(7, 0)]] [format("r32ui")] RWTexture3D<uint> surfaceRecord2 : register(u7, space0);

// The representative surface of the finest cascade's voxel at `position`: diffuse reflectance and normal.
bool voxelSurface(float3 position, out float3 reflectance, out float3 normal, out bool hitIsFoliage)
{
    reflectance = 0.0;
    normal = float3(0, 1, 0);
    hitIsFoliage = false;
    for (uint cascade = 0; cascade < min(voxelCounts.x, 3u); ++cascade)
    {
        float3 coordinate;
        if (!cascadeCoordinate(cascade, position, coordinate))
            continue;
        const int3 cell = min(int3(coordinate * float(voxelCounts.z)), int3(int(voxelCounts.z) - 1));
        const uint packed = cascade == 0 ? surfaceRecord0[cell] : cascade == 1 ? surfaceRecord1[cell] : surfaceRecord2[cell];
        if ((packed & 0x80000000u) == 0u)
            return false;
        normal = normalize(float3(packed & 31u, (packed >> 5) & 31u, (packed >> 10) & 31u) / 31.0 * 2.0 - 1.0);
        reflectance = float3((packed >> 15) & 31u, (packed >> 20) & 31u, (packed >> 25) & 31u) / 31.0;
        hitIsFoliage = vctRecordIsFoliage(packed);
        return true;
    }
    return false;
}

// Light the hit surface reflects from the volume's own irradiance (multiple bounces).
float3 reflectedProbeLight(float3 hitPoint, float3 direction, float voxelSize)
{
    float3 reflectance, normal;
    bool hitIsFoliage;
    // The crossing lies on the surface's near side; its voxel is just beyond.
    if (!voxelSurface(hitPoint + direction * (voxelSize * 0.5), reflectance, normal, hitIsFoliage) &&
        !voxelSurface(hitPoint + direction * voxelSize, reflectance, normal, hitIsFoliage))
        return 0.0;
    // One normal stands for both sides of a thin surface: use the side the ray arrives at.
    if (dot(normal, direction) > 0.0)
        normal = -normal;
    float coverage;
    float3 irradiance = ddgiIrradiance(hitPoint, normal, -direction, coverage);
    irradiance *= coverage;
    // Foliage passes on half of what either side receives (VCTVoxelize.slang's record holds both sides' reflectance).
    if (hitIsFoliage)
    {
        float farCoverage;
        const float3 farIrradiance = ddgiIrradianceToward(hitPoint, normal, -direction, -normal, farCoverage);
        irradiance = (irradiance + farIrradiance * farCoverage) * 0.5;
    }
    return reflectance * irradiance;
}

#endif
