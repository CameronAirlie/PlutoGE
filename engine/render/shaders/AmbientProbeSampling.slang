// Baked-volume sampling shared by ordinary, graph and transparent materials.
// The atlas layout is owned by RhiSceneRenderer. Visibility and SH remain exact;
// fixed coefficient/tap counts expose independent texture reads to the compiler.
//
// Code size: these functions are inlined into every surface shader, once per call. Small fixed loops (SH
// coefficients, the 2x2 visibility taps, the sun-visibility gather) are unrolled for their independent loads;
// the eight-probe loop of sampleDiffuseVolume is not: unrolled, its visibility tests were 60% of BasicLit's SPIR-V
// and most of each surface pipeline's driver compile time (docs/dev/rendering-performance.md "Shader size").
float4 probeTexel(int index, int row)
{
    const int width = int(probeResolution.w);
    return diffuseProbeAtlas.Load(int3(index % width, (index / width) * PLUTO_AMBIENT_PROBE_ROWS + row, 0));
}

int2 probeVisibilityTexel(int2 texel)
{
    // Octahedral edges join the opposite half of the same edge.
    if (texel.x < 0 || texel.x >= 8) {
        texel.x = texel.x < 0 ? -texel.x-1 : 15-texel.x;
        texel.y = 7-texel.y;
    }
    if (texel.y < 0 || texel.y >= 8) {
        texel.y = texel.y < 0 ? -texel.y-1 : 15-texel.y;
        texel.x = 7-texel.x;
    }
    return texel;
}

float3 probeVisibilityDirection(int2 texel)
{
    texel = probeVisibilityTexel(texel);
    const float2 oct = (float2(texel) + 0.5) / 4.0 - 1.0;
    float3 direction = float3(oct, 1.0 - abs(oct.x) - abs(oct.y));
    if (direction.z < 0)
        direction.xy = (1.0 - abs(oct.yx)) * float2(oct.x >= 0 ? 1 : -1, oct.y >= 0 ? 1 : -1);
    return normalize(direction);
}

float4 preparedProbeHitPoint(int index, int2 texel, float4 surface)
{
    if (probeAtlasParameters.x > 0.0)
    {
        return diffuseProbeAtlas.Load(int3(index % int(probeResolution.w),
            int(probeAtlasParameters.x) + (index / int(probeResolution.w)) * PLUTO_AMBIENT_PROBE_VISIBILITY_ROWS + texel.x + texel.y * 8, 0));
    }
    const float3 point = probeVisibilityDirection(texel) * surface.x;
    return float4(point, dot(surface.yzw, point));
}

float3 probeVisibilityPoint(int index, int2 texel)
{
    texel = probeVisibilityTexel(texel);
    const float4 surface = probeTexel(index, 10 + texel.x + texel.y * 8);
    return preparedProbeHitPoint(index, texel, surface).xyz;
}

// Prove whole-cell visibility/occlusion from conservative baked bounds. Unknown
// returns -1 and preserves all four finite-plane tests, including wall edges.
float summarizedProbeVisibility(int index, int2 cell,
                                   float3 direction, float distance, float bias)
{
    if (probeAtlasParameters.z <= 0.0) return -1.0;
    const int row = int(probeAtlasParameters.z) + (index / int(probeResolution.w)) * PLUTO_AMBIENT_PROBE_SUMMARY_ROWS + ((cell.y+1)*9 + cell.x+1)*2;
    const float4 bounds = diffuseProbeAtlas.Load(int3(index % int(probeResolution.w), row+1, 0));
    const int mode = int(bounds.z);
    const float error = 0.00001 * max(1.0, max(distance, bounds.w));
    if (bounds.y < 0.0) return -1.0;
    // Bound the closest point in the finite hit footprint. Very short rays
    // use the bias-sized footprint rather than half their sampled distance.
    const float minimumPlaneDepth = max(0.0, bounds.y - max(bounds.y * 0.5, bias));
    if (distance + error <= minimumPlaneDepth + bias) return 1.0;
    if (mode == 0)
    {
        if (distance + error <= bounds.y + bias) return 1.0;
        if (distance - error >= bounds.w + bias * 2.0) return 0.0;
    }
    if (mode != 1) return -1.0;
    const float4 plane = diffuseProbeAtlas.Load(int3(index % int(probeResolution.w), row, 0));
    const float denominator = dot(plane.xyz, direction);
    if (abs(denominator) <= 0.00001001) return -1.0;
    const float2 depthRange = float2(plane.w, bounds.x) / denominator;
    const float lowerDepth = min(depthRange.x, depthRange.y), upperDepth = max(depthRange.x, depthRange.y);
    const float projectedDistance = denominator * distance;
    const float planeError = error * max(1.0, abs(denominator));
    const bool onAllPlanes = max(abs(projectedDistance-plane.w), abs(projectedDistance-bounds.x)) + planeError <= bias*2.0;
    if (lowerDepth + bias >= distance + error && (bounds.y + bias >= distance + error || onAllPlanes)) return 1.0;
    const bool offAllPlanes = projectedDistance < plane.w - bias*2.0 - planeError ||
                             projectedDistance > bounds.x + bias*2.0 + planeError;
    if (upperDepth + bias*2.0 <= distance - error && bounds.w + bias*2.0 <= distance - error && offAllPlanes) return 0.0;
    return -1.0;
}

float probeVisibility(int index, float3 direction, float receiverDistance, float bias, bool hasNormals)
{
    float2 oct = direction.xy / max(abs(direction.x) + abs(direction.y) + abs(direction.z), 0.0001);
    if (direction.z < 0)
        oct = (1 - abs(oct.yx)) * float2(oct.x >= 0 ? 1 : -1, oct.y >= 0 ? 1 : -1);
    const float2 coordinate = (oct * 0.5 + 0.5) * 8 - 0.5;
    if (hasNormals) {
        const int2 cell = int2(floor(coordinate));
        const float2 fraction = frac(coordinate);
        const float summary = summarizedProbeVisibility(index, cell, direction, receiverDistance, bias);
        if (summary >= 0.0) return summary;
        float visibility = 0;
        [ForceUnroll] for (int y = 0; y < 2; ++y) [ForceUnroll] for (int x = 0; x < 2; ++x) {
            const int2 texel = probeVisibilityTexel(cell + int2(x,y));
            const float4 surface = probeTexel(index, 10 + texel.x + texel.y * 8);
            const float4 hit = preparedProbeHitPoint(index, texel, surface);
            const float3 hitPoint = hit.xyz;
            const float denominator = dot(surface.yzw, direction);
            float depth = surface.x;
            if (dot(surface.yzw, surface.yzw) > 0.5 && abs(denominator) > 0.00001) {
                const float planeDepth = hit.w / denominator;
                // A visibility texel describes a finite angular footprint, not an
                // infinite plane. At silhouettes (stair risers, wall ends), distant
                // plane extensions must not occlude an unrelated narrow passage.
                const float footprint = max(surface.x * 0.5, bias);
                const float3 separation = direction * planeDepth - hitPoint;
                if (planeDepth > 0 && dot(separation, separation) <= footprint * footprint)
                    depth = planeDepth;
                else {
                    // If the receiver lies on this plane it is unoccluded even
                    // at grazing angles, where projection spans multiple texels.
                    const float planeSeparation = denominator * receiverDistance - hit.w;
                    if (abs(planeSeparation) <= bias * 2) depth = receiverDistance + bias;
                }
            }
            const float2 w = lerp(1-fraction, fraction, float2(x,y));
            const float visible = 1-smoothstep(depth + bias, depth + bias*2, receiverDistance);
            visibility += visible * w.x * w.y;
        }
        return visibility;
    }
    // Keep a full triangle at the map edges. Extrapolating its plane also
    // preserves planar receivers across the octahedral map's seams.
    const int2 cell = clamp(int2(floor(coordinate)), int2(0), int2(6));
    const float2 fraction = coordinate - float2(cell);
    const float3 a = probeVisibilityPoint(index, cell);
    const float3 b = probeVisibilityPoint(index, cell + int2(1, 0));
    const float3 c = probeVisibilityPoint(index, cell + int2(0, 1));
    const float3 d = probeVisibilityPoint(index, cell + int2(1, 1));
    const float3 planeNormal = fraction.x + fraction.y <= 1 ? cross(b-a, c-a) : cross(c-d, b-d);
    const float3 planePoint = fraction.x + fraction.y <= 1 ? a : d;
    const float denominator = dot(planeNormal, direction);
    const float distance = abs(denominator) > 1e-8 ? dot(planeNormal, planePoint) / denominator : -1;
    // Degenerate/discontinuous samples must not produce infinite or negative depths.
    const float visibleDistance = distance > 0 ? distance : min(min(length(a), length(b)), min(length(c), length(d)));
    return receiverDistance <= visibleDistance + bias ? 1 : 0;
}

// Sky visibility (render/SkyIrradiance.h) as a linear function of direction:
// the cosine-weighted share of the sky a surface facing `direction` sees.
float evaluateSkyVisibility(float4 visibility, float3 direction)
{
    return saturate(visibility.w + dot(visibility.xyz, direction));
}

struct ProbeLighting
{
    float3 irradiance;
    float4 skyVisibility; // xyz gradient, w share (evaluateSkyVisibility)
};

// Explicit fixed addresses avoid dynamically indexing a per-fragment SH array.
// Retain the reference's accumulation order and all nine directional terms.
// Sky visibility rides in the .w of SH rows 2-5 (RhiSceneRenderer packs it), so
// it costs no extra loads: share, then the x, y and z gradient.
ProbeLighting evaluateProbeLighting(int index, float3 normal)
{
    const float4 c0 = probeTexel(index, 1), c1 = probeTexel(index, 2), c2 = probeTexel(index, 3), c3 = probeTexel(index, 4);
    float3 light = c0.rgb * 0.282095;
    light += c1.rgb * (0.488603 * normal.y);
    light += c2.rgb * (0.488603 * normal.z);
    light += c3.rgb * (0.488603 * normal.x);
    const float4 c4 = probeTexel(index, 5);
    light += c4.rgb * (1.092548 * normal.x * normal.y);
    light += probeTexel(index, 6).rgb * (1.092548 * normal.y * normal.z);
    light += probeTexel(index, 7).rgb * (0.315392 * (3 * normal.z * normal.z - 1));
    light += probeTexel(index, 8).rgb * (1.092548 * normal.x * normal.z);
    light += probeTexel(index, 9).rgb * (0.546274 * (normal.x * normal.x - normal.y * normal.y));
    ProbeLighting result;
    result.irradiance = light;
    result.skyVisibility = float4(c2.w, c3.w, c4.w, c1.w);
    return result;
}

float3 evaluateProbeIrradiance(int index, float3 normal) { return evaluateProbeLighting(index, normal).irradiance; }

// The current sky without clouds (liveSkyRadiance).
float3 clearLiveSkyRadiance(float3 n)
{
    if (skyIrradiance[0].w < 0.5) return float3(cameraPositionAmbient.w);
    float3 radiance = skyIrradiance[0].rgb * 0.282095;
    radiance += skyIrradiance[1].rgb * (0.488603 * n.y);
    radiance += skyIrradiance[2].rgb * (0.488603 * n.z);
    radiance += skyIrradiance[3].rgb * (0.488603 * n.x);
    radiance += skyIrradiance[4].rgb * (1.092548 * n.x * n.y);
    radiance += skyIrradiance[5].rgb * (1.092548 * n.y * n.z);
    radiance += skyIrradiance[6].rgb * (0.315392 * (3 * n.z * n.z - 1));
    radiance += skyIrradiance[7].rgb * (1.092548 * n.x * n.z);
    radiance += skyIrradiance[8].rgb * (0.546274 * (n.x * n.x - n.y * n.y));
    return max(radiance, 0.0) * physicalSkySettings.z;
}

// The current sky's cosine-weighted mean radiance (SkyIrradiance.h), for volumes
// baked with a live sky, with the cloud base replacing the sky clouds over
// position block. Without a physical sky this is the flat ambient radiance.
float3 liveSkyRadiance(float3 n, float3 position)
{
    const CloudLighting cloud = evaluateCloudLighting(cloudOcclusion, position, float3(0.0, 1.0, 0.0));
    return cloudySky(clearLiveSkyRadiance(n), cloudOvercastRadiance(cloud.overcast, n), cloud);
}

// One volume's lighting at a receiver, or several volumes' composited.
struct DiffuseGridSample
{
    float3 irradiance;    // Including the live sky.
    // Interpolated sky visibility, already weakened by each volume's reflection
    // occlusion strength: evaluate it along a reflection to occlude the sky there.
    float4 skyVisibility;
    float coverage;       // 0 outside every volume.
};

DiffuseGridSample emptyDiffuseGridSample()
{
    DiffuseGridSample sample;
    sample.irradiance = float3(0);
    sample.skyVisibility = float4(0, 0, 0, 1);
    sample.coverage = 0;
    return sample;
}

// Eight cell neighbours, visibility rejection, normal weighting and normalized
// interpolation. Invalid/occluded probes never contribute light across walls.
// positionError is the receiver's reconstruction uncertainty (0 for exact
// rasterized positions); depth-reconstructed receivers far from the camera
// need a matching bias or entire visibility texels read as occluded.
// sky: the volume's live sky scale and reflection occlusion strength (volumeSky).
DiffuseGridSample sampleDiffuseVolume(float3 position, float3 normal, float3 receiverNormal, float3 uvw, float3 size, float3 res, int base, bool preparedNormals, float positionError, float2 sky)
{
    if (any(uvw < 0) || any(uvw > 1)) return emptyDiffuseGridSample();
    const int3 resolution = int3(res);
    const float3 grid = uvw * res - 0.5;
    const int3 cell = int3(floor(grid));
    const float3 fraction = frac(grid);
    float3 irradiance = float3(0);
    float4 skyVisibility = float4(0);
    float sum = 0;
    const float spacing = min(size.x/res.x, min(size.y/res.y, size.z/res.z));
    const float bias = max(min(0.002, spacing * 0.01), min(positionError, spacing * 0.25));
    // A real loop (see the file comment): one copy of the visibility test, not eight.
    [loop] for (int neighbour = 0; neighbour < 8; ++neighbour) {
        const int x = neighbour & 1, y = (neighbour >> 1) & 1, z = neighbour >> 2;
        const int3 c = clamp(cell + int3(x,y,z), int3(0), resolution - 1);
        const int index = base + c.x + resolution.x * (c.y + resolution.y * c.z);
        const float4 probe = probeTexel(index, 0);
        if (probe.w < 0.5) continue;
        // A probe on the back side of the receiver cannot illuminate its
        // front face. In particular, a visibility hit on the wall itself is
        // not permission to transfer lighting through that wall.
        if (dot(receiverNormal, probe.xyz-position) < -bias) continue;
        const float3 delta = position + receiverNormal * bias - probe.xyz;
        const float distance = length(delta);
        const float3 direction = delta / max(distance, 0.0001);
        const bool hasNormals = probeAtlasParameters.y > 0.5 ? preparedNormals : probeTexel(index, 1).w > 0.5;
        const float visibility = probeVisibility(index, direction, distance, bias, hasNormals);
        if (visibility <= 0) continue;
        const float3 w = lerp(1-fraction, fraction, float3(x,y,z));
        const float weight = w.x*w.y*w.z * max(0.05, dot(receiverNormal, -direction)) * visibility;
        const ProbeLighting light = evaluateProbeLighting(index, normal);
        irradiance += max(light.irradiance,0.0) * weight;
        skyVisibility += light.skyVisibility * weight;
        sum += weight;
    }
    // Within the baked volume, missing visibility means darkness, not fallback
    // sky lighting, which would otherwise reintroduce leaks through solid walls.
    DiffuseGridSample sample;
    sample.irradiance = irradiance / max(sum,0.00001);
    skyVisibility /= max(sum,0.00001);
    // Visibility is linear in its coefficients, so interpolating them interpolates
    // it in every direction; the live sky factorises as visibility * irradiance.
    if (sky.x > 0.0) sample.irradiance += sky.x * evaluateSkyVisibility(skyVisibility, normal) * liveSkyRadiance(normal, position);
    // Both terms are irradiance: the baker (SceneBaker) accumulates pi times radiance with the full cosine band
    // factors, and scales the live sky's mean radiance by pi (skyIrradianceScale). Receivers take cosine-weighted mean
    // radiance, as from the sky, captures and DDGI (DiffuseResponse.slang).
    sample.irradiance *= 1.0 / 3.14159265358979;
    sample.skyVisibility = lerp(float4(0, 0, 0, 1), skyVisibility, sky.y);
    sample.coverage = 1;
    return sample;
}

#include "AdaptiveProbeSampling.slang"

float4 volumeOrigin(int index) { return probeAtlasParameters.y > 0.5 ? probeVolumes[index].origin : probeTexel(index, 0); }
float4 volumeSize(int index) { return probeAtlasParameters.y > 0.5 ? probeVolumes[index].size : probeTexel(index, 1); }
float4 volumeResolution(int index) { return probeAtlasParameters.y > 0.5 ? probeVolumes[index].resolutionBase : probeTexel(index, 2); }
// Live sky scale and reflection occlusion strength (AmbientProbeVolumeParameters).
float2 volumeSky(int index)
{
    return probeAtlasParameters.y > 0.5
        ? float2(probeVolumes[index].worldToGridRows[0].w, probeVolumes[index].worldToGridRows[1].w)
        : float2(probeTexel(index, 3).w, probeTexel(index, 4).w);
}

// The probe debug view (render/AmbientProbeDebug.h): grid probe `probe` (counted over the grids, without the metadata
// columns) toward `normal`, its volume's live sky included as surfaces receive it, as cosine-weighted mean radiance.
float3 gridProbeDebugIrradiance(int probe, float3 normal, float3 position)
{
    const int index = probe + int(probeOrigin.w);
    const ProbeLighting light = evaluateProbeLighting(index, normal);
    float3 irradiance = max(light.irradiance, 0.0);
    for (int volume = 0; volume < int(probeOrigin.w); ++volume) {
        const float4 resolution = volumeResolution(volume);
        const int base = int(resolution.w);
        if (index < base || index >= base + int(resolution.x * resolution.y * resolution.z)) continue;
        const float liveSky = volumeSky(volume).x;
        if (liveSky > 0.0) irradiance += liveSky * evaluateSkyVisibility(light.skyVisibility, normal) * liveSkyRadiance(normal, position);
        break;
    }
    return irradiance / 3.14159265358979;
}

float3 diffuseVolumeCoordinates(int index, float3 position)
{
    const float3 delta = position - volumeOrigin(index).xyz;
    const float3 x = probeAtlasParameters.y > 0.5 ? probeVolumes[index].worldToGridRows[0].xyz : probeTexel(index,3).xyz;
    const float3 y = probeAtlasParameters.y > 0.5 ? probeVolumes[index].worldToGridRows[1].xyz : probeTexel(index,4).xyz;
    const float3 z = probeAtlasParameters.y > 0.5 ? probeVolumes[index].worldToGridRows[2].xyz : probeTexel(index,5).xyz;
    const float3 local = dot(x,x)>0 ? float3(dot(x,delta),dot(y,delta),dot(z,delta)) : delta;
    return local / volumeSize(index).xyz;
}

// Volumes arrive most specific first (priority, then smallest volume). Returns
// the first containing position, PLUTO_AMBIENT_PROBE_VOLUMES for the adaptive
// volume (AdaptiveProbeSampling.slang), which comes after every grid, or -1.
// Cheap: bounds only.
int selectDiffuseVolume(float3 position)
{
    for (int i=0; i<int(probeOrigin.w); ++i) {
        const float3 uvw = diffuseVolumeCoordinates(i,position);
        if (all(uvw>=0) && all(uvw<=1)) return i;
    }
    return adaptiveVolumeContains(position) ? PLUTO_AMBIENT_PROBE_VOLUMES : -1;
}

// 1 deep inside a volume, falling to 0 at its faces over the blend distance.
float diffuseVolumeEdgeWeight(int index, float3 uvw)
{
    const float3 edge = min(uvw, 1-uvw) * volumeSize(index).xyz;
    const float distance = min(edge.x, min(edge.y, edge.z));
    const float blend = volumeOrigin(index).w;
    return blend > 0 ? saturate(distance / blend) : 1;
}

DiffuseGridSample sampleDiffuseVolumeAt(int volume, float3 position, float3 normal, float3 receiverNormal, float positionError = 0.0)
{
    if (volume<0) return emptyDiffuseGridSample();
    const float4 resolution = volumeResolution(volume);
    return sampleDiffuseVolume(position,normal,receiverNormal,diffuseVolumeCoordinates(volume,position),
        volumeSize(volume).xyz,resolution.xyz,int(resolution.w), volumeSize(volume).w > 0.5, positionError, volumeSky(volume));
}

// The share of the Mixed sun that static geometry lets through to `position` (1 lit, 0 in static shadow), from the
// probes' baked sun visibility (SH row 6 .w, RhiSceneRenderer's atlas; 1 for volumes baked without it), for
// shadowmask surfaces without lightmaps. Plain trilinear over the probes in front of the receiver, without the
// per-direction visibility test irradiance makes: the value is a soft, coarse shadow. 1 outside every volume.
float probeSunVisibility(float3 position, float3 receiverNormal)
{
    float visibility = 0;
    float coverage = 0;
    for (int i=0; i<int(probeOrigin.w) && coverage<0.999; ++i) {
        const float3 uvw = diffuseVolumeCoordinates(i,position);
        if (any(uvw<0) || any(uvw>1)) continue;
        const float weight = max(diffuseVolumeEdgeWeight(i,uvw), 0.0001) * (1-coverage);
        const float4 resolution = volumeResolution(i);
        const int3 cells = int3(resolution.xyz);
        const float3 grid = uvw * resolution.xyz - 0.5;
        const int3 cell = int3(floor(grid));
        const float3 fraction = frac(grid);
        float share = 0, sum = 0;
        [ForceUnroll] for (int neighbour = 0; neighbour < 8; ++neighbour) {
            const int3 corner = int3(neighbour & 1, (neighbour >> 1) & 1, neighbour >> 2);
            const int3 c = clamp(cell + corner, int3(0), cells - 1);
            const int index = int(resolution.w) + c.x + cells.x * (c.y + cells.y * c.z);
            const float4 probe = probeTexel(index, 0);
            // Probes inside geometry, or behind the receiver (they see the other side of a wall), do not count.
            if (probe.w < 0.5 || dot(receiverNormal, probe.xyz - position) < -0.05) continue;
            const float3 w = lerp(1.0 - fraction, fraction, float3(corner));
            share += saturate(probeTexel(index, 6).w) * w.x * w.y * w.z;
            sum += w.x * w.y * w.z;
        }
        visibility += (sum > 0 ? share / sum : 1.0) * weight;
        coverage += weight;
    }
    // The adaptive volume fills what the grids leave.
    if (coverage < 0.999 && adaptiveVolumeContains(position)) {
        const float weight = max(adaptiveVolumeEdgeWeight(adaptiveVolumeCoordinates(position)), 0.0001) * (1-coverage);
        visibility += adaptiveProbeSunVisibility(position, receiverNormal) * weight;
        coverage += weight;
    }
    return visibility + (1.0 - min(coverage, 1.0));
}

// Composites overlapping volumes front to back: each claims only the coverage
// earlier ones left. The result is normalized, so the outermost face of the
// combined volumes stays a hard boundary, as with a single volume.
DiffuseGridSample sampleDiffuseGrid(float3 position, float3 normal, float3 receiverNormal, float positionError = 0.0)
{
    DiffuseGridSample result = emptyDiffuseGridSample();
    result.skyVisibility = float4(0);
    float coverage = 0;
    for (int i=0; i<int(probeOrigin.w) && coverage<0.999; ++i) {
        const float3 uvw = diffuseVolumeCoordinates(i,position);
        if (any(uvw<0) || any(uvw>1)) continue;
        const float weight = max(diffuseVolumeEdgeWeight(i,uvw), 0.0001) * (1-coverage);
        const DiffuseGridSample volume = sampleDiffuseVolumeAt(i,position,normal,receiverNormal,positionError);
        result.irradiance += volume.irradiance * weight;
        result.skyVisibility += volume.skyVisibility * weight;
        coverage += weight;
    }
    // The adaptive volume fills what the grids leave (they override it where they are).
    if (coverage < 0.999 && adaptiveVolumeContains(position)) {
        const DiffuseGridSample volume = sampleAdaptiveVolume(position,normal,receiverNormal,positionError);
        if (volume.coverage > 0) {
            const float weight = max(adaptiveVolumeEdgeWeight(adaptiveVolumeCoordinates(position)), 0.0001) * (1-coverage);
            result.irradiance += volume.irradiance * weight;
            result.skyVisibility += volume.skyVisibility * weight;
            coverage += weight;
        }
    }
    if (coverage <= 0) return emptyDiffuseGridSample();
    result.irradiance /= coverage;
    result.skyVisibility /= coverage;
    result.coverage = 1;
    return result;
}
