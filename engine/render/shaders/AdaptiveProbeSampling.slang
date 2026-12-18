// The scene's adaptive probe volume (docs/ADAPTIVE_PROBE_VOLUMES.md; scene/AdaptiveProbeVolume.h owns the layout):
// probes in bricks of 4 x 4 x 4, dense near static geometry and sparse in open air. Included by
// AmbientProbeSampling.slang after its grid helpers; sampleDiffuseGrid fills the coverage the grid volumes leave with it.
//
// adaptiveProbe (SceneLightingParameters.slang):
//   [0] origin xyz, finest lattice spacing
//   [1] top cells xyz, finest lattice units a top cell spans (0: no volume)
//   [2] asuint: probe data width, first brick record word; live sky scale, reflection occlusion strength
//   [3] the authored box's size xyz (from origin), blend distance
#ifndef PLUTO_ADAPTIVE_PROBE_SAMPLING
#define PLUTO_ADAPTIVE_PROBE_SAMPLING

// The lookup stream, 4096 words a row (BuildAdaptiveProbeIndex), and 25 RGBA16F texels a probe.
[[vk::binding(28, 0)]] Sampler2D<uint> adaptiveProbeIndex : register(t28, space0);
[[vk::binding(29, 0)]] Sampler2D adaptiveProbeData : register(t29, space0);

static const uint AdaptiveProbeNone = 0xFFFFFFFFu;
static const int AdaptiveProbeTexels = 25;
static const uint AdaptiveProbeBrickRecord = 68;

bool adaptiveProbePresent() { return adaptiveProbe[1].w > 0.5; }

uint adaptiveIndexWord(uint word) { return adaptiveProbeIndex.Load(int3(int(word & 4095u), int(word >> 12), 0)); }

// A probe's column in the data texture and its first row: computed once a probe, not once a texel.
int2 adaptiveProbeAddress(uint probe)
{
    const uint width = asuint(adaptiveProbe[2].x);
    return int2(int(probe % width), int(probe / width) * AdaptiveProbeTexels);
}

float4 adaptiveProbeTexel(int2 address, int row) { return adaptiveProbeData.Load(int3(address.x, address.y + row, 0)); }

// The brick holding a position and where in it, as scene::FindAdaptiveProbeCell finds it.
struct AdaptiveProbeCell
{
    uint record;     // the brick's first record word; AdaptiveProbeNone outside the volume
    float3 lattice;  // the brick's first probe, in finest lattice units
    float cellSize;  // finest lattice units a cell of the brick spans
    int3 cell;       // 0..2
    float3 fraction;
};

AdaptiveProbeCell findAdaptiveProbeCell(float3 position)
{
    AdaptiveProbeCell result;
    result.record = AdaptiveProbeNone;
    result.lattice = 0;
    result.cellSize = 1;
    result.cell = 0;
    result.fraction = 0;
    if (!adaptiveProbePresent()) return result;
    const float topLattice = adaptiveProbe[1].w;
    const int3 topResolution = int3(adaptiveProbe[1].xyz);
    const float3 units = float3(topResolution) * topLattice;
    float3 local = (position - adaptiveProbe[0].xyz) / adaptiveProbe[0].w;
    if (any(local < 0.0) || any(local > units)) return result;
    local = min(local, units - 0.0001);
    const int3 top = clamp(int3(floor(local / topLattice)), int3(0), topResolution - 1);
    const uint entry = adaptiveIndexWord(uint(top.x + topResolution.x * (top.y + topResolution.y * top.z)));
    const uint depth = entry & 3u;
    const int n = depth == 0u ? 1 : depth == 1u ? 3 : depth == 2u ? 9 : 27;
    const float extent = topLattice / float(n);
    const int3 sub = clamp(int3(floor((local - float3(top) * topLattice) / extent)), int3(0), int3(n - 1));
    // The brick and its level (in the top two bits). Bricks are aligned to their size, so the level places it: the
    // record's own lattice and level words need not be read.
    const uint word = adaptiveIndexWord((entry >> 2) + uint(sub.x + n * (sub.y + n * sub.z)));
    if (word == AdaptiveProbeNone) return result;
    const uint level = word >> 30;
    const uint record = asuint(adaptiveProbe[2].y) + (word & 0x3FFFFFFFu) * AdaptiveProbeBrickRecord;
    result.cellSize = level == 0u ? 1.0 : level == 1u ? 3.0 : level == 2u ? 9.0 : 27.0;
    result.lattice = floor(local / (result.cellSize * 3.0)) * (result.cellSize * 3.0);
    const float3 grid = (local - result.lattice) / result.cellSize;
    result.cell = clamp(int3(floor(grid)), int3(0), int3(2));
    result.fraction = saturate(grid - float3(result.cell));
    result.record = record;
    return result;
}

// The probe at corner `corner` of the cell (each 0 or 1).
uint adaptiveCellProbe(AdaptiveProbeCell cell, int3 corner)
{
    const int3 ijk = cell.cell + corner;
    return adaptiveIndexWord(cell.record + 4u + uint(ijk.x + 4 * (ijk.y + 4 * ijk.z)));
}

float3 adaptiveProbePosition(AdaptiveProbeCell cell, int3 corner, float3 offset)
{
    return adaptiveProbe[0].xyz + (cell.lattice + float3(cell.cell + corner) * cell.cellSize) * adaptiveProbe[0].w + offset;
}

// The ray distance of octahedral texel `texel` (0..7 each way; u + v * 8, four a texel).
float adaptiveProbeDistance(int2 address, int2 texel)
{
    const int ray = texel.x + texel.y * 8;
    const float4 distances = adaptiveProbeTexel(address, 9 + (ray >> 2));
    const int lane = ray & 3;
    return lane == 0 ? distances.x : lane == 1 ? distances.y : lane == 2 ? distances.z : distances.w;
}

// The unit direction of octahedral texel `texel` (0..7 each way, no wrap: probeVisibilityDirection without it).
float3 adaptiveRayDirection(int2 texel)
{
    const float2 oct = (float2(texel) + 0.5) / 4.0 - 1.0;
    const float z = 1.0 - abs(oct.x) - abs(oct.y);
    const float2 xy = z < 0 ? (1.0 - abs(oct.yx)) * float2(oct.x >= 0 ? 1 : -1, oct.y >= 0 ? 1 : -1) : oct;
    return normalize(float3(xy, z));
}

// Whether the receiver is in front of the geometry the probe sees along `direction`: the grids' path for probes
// without hit normals (probeVisibility), on the probe's ray distances. The cell is clamped inside the map, so its four
// corners never wrap.
float adaptiveProbeVisibility(int2 address, float3 direction, float receiverDistance, float bias)
{
    float2 oct = direction.xy / max(abs(direction.x) + abs(direction.y) + abs(direction.z), 0.0001);
    if (direction.z < 0)
        oct = (1 - abs(oct.yx)) * float2(oct.x >= 0 ? 1 : -1, oct.y >= 0 ? 1 : -1);
    const float2 coordinate = (oct * 0.5 + 0.5) * 8 - 0.5;
    const int2 cell = clamp(int2(floor(coordinate)), int2(0), int2(6));
    const float2 fraction = coordinate - float2(cell);
    const float3 a = adaptiveRayDirection(cell) * adaptiveProbeDistance(address, cell);
    const float3 b = adaptiveRayDirection(cell + int2(1, 0)) * adaptiveProbeDistance(address, cell + int2(1, 0));
    const float3 c = adaptiveRayDirection(cell + int2(0, 1)) * adaptiveProbeDistance(address, cell + int2(0, 1));
    const float3 d = adaptiveRayDirection(cell + int2(1, 1)) * adaptiveProbeDistance(address, cell + int2(1, 1));
    const float3 planeNormal = fraction.x + fraction.y <= 1 ? cross(b-a, c-a) : cross(c-d, b-d);
    const float3 planePoint = fraction.x + fraction.y <= 1 ? a : d;
    const float denominator = dot(planeNormal, direction);
    const float distance = abs(denominator) > 1e-8 ? dot(planeNormal, planePoint) / denominator : -1;
    const float visibleDistance = distance > 0 ? distance : min(min(length(a), length(b)), min(length(c), length(d)));
    return receiverDistance <= visibleDistance + bias ? 1 : 0;
}

// The authored box's coordinates (0..1 inside).
float3 adaptiveVolumeCoordinates(float3 position)
{
    return (position - adaptiveProbe[0].xyz) / max(adaptiveProbe[3].xyz, 0.0001);
}

bool adaptiveVolumeContains(float3 position)
{
    if (!adaptiveProbePresent()) return false;
    const float3 uvw = adaptiveVolumeCoordinates(position);
    return all(uvw >= 0) && all(uvw <= 1);
}

// 1 deep inside the box, falling to 0 at its faces over the blend distance (diffuseVolumeEdgeWeight).
float adaptiveVolumeEdgeWeight(float3 uvw)
{
    const float3 edge = min(uvw, 1 - uvw) * adaptiveProbe[3].xyz;
    const float distance = min(edge.x, min(edge.y, edge.z));
    const float blend = adaptiveProbe[3].w;
    return blend > 0 ? saturate(distance / blend) : 1;
}

// sampleDiffuseVolume for the adaptive volume: the eight probes of the receiver's brick cell, with the same rejection
// and weighting. Coverage 0 where no brick holds the position.
DiffuseGridSample sampleAdaptiveVolume(float3 position, float3 normal, float3 receiverNormal, float positionError)
{
    const AdaptiveProbeCell cell = findAdaptiveProbeCell(position);
    if (cell.record == AdaptiveProbeNone) return emptyDiffuseGridSample();
    const float spacing = adaptiveProbe[0].w * cell.cellSize;
    const float bias = max(min(0.002, spacing * 0.01), min(positionError, spacing * 0.25));
    float3 irradiance = float3(0);
    float4 skyVisibility = float4(0);
    float sum = 0;
    // A real loop, as sampleDiffuseVolume's: one copy of the visibility test.
    [loop] for (int neighbour = 0; neighbour < 8; ++neighbour) {
        const int3 corner = int3(neighbour & 1, (neighbour >> 1) & 1, neighbour >> 2);
        const int2 probe = adaptiveProbeAddress(adaptiveCellProbe(cell, corner));
        const float4 c8 = adaptiveProbeTexel(probe, 8);
        if (c8.w < 0.5) continue;
        const float4 c5 = adaptiveProbeTexel(probe, 5), c6 = adaptiveProbeTexel(probe, 6), c7 = adaptiveProbeTexel(probe, 7);
        const float3 probePosition = adaptiveProbePosition(cell, corner, float3(c5.w, c6.w, c7.w));
        if (dot(receiverNormal, probePosition - position) < -bias) continue;
        const float3 delta = position + receiverNormal * bias - probePosition;
        const float distance = length(delta);
        const float3 direction = delta / max(distance, 0.0001);
        const float visibility = adaptiveProbeVisibility(probe, direction, distance, bias);
        if (visibility <= 0) continue;
        const float3 w = lerp(1 - cell.fraction, cell.fraction, float3(corner));
        const float weight = w.x * w.y * w.z * max(0.05, dot(receiverNormal, -direction)) * visibility;
        const float4 c0 = adaptiveProbeTexel(probe, 0), c1 = adaptiveProbeTexel(probe, 1);
        const float4 c2 = adaptiveProbeTexel(probe, 2), c3 = adaptiveProbeTexel(probe, 3), c4 = adaptiveProbeTexel(probe, 4);
        float3 light = c0.rgb * 0.282095;
        light += c1.rgb * (0.488603 * normal.y);
        light += c2.rgb * (0.488603 * normal.z);
        light += c3.rgb * (0.488603 * normal.x);
        light += c4.rgb * (1.092548 * normal.x * normal.y);
        light += c5.rgb * (1.092548 * normal.y * normal.z);
        light += c6.rgb * (0.315392 * (3 * normal.z * normal.z - 1));
        light += c7.rgb * (1.092548 * normal.x * normal.z);
        light += c8.rgb * (0.546274 * (normal.x * normal.x - normal.y * normal.y));
        irradiance += max(light, 0.0) * weight;
        skyVisibility += float4(c1.w, c2.w, c3.w, c0.w) * weight;
        sum += weight;
    }
    DiffuseGridSample sample;
    sample.irradiance = irradiance / max(sum, 0.00001);
    skyVisibility /= max(sum, 0.00001);
    const float liveSky = adaptiveProbe[2].z;
    if (liveSky > 0.0) sample.irradiance += liveSky * evaluateSkyVisibility(skyVisibility, normal) * liveSkyRadiance(normal, position);
    sample.irradiance *= 1.0 / 3.14159265358979;
    sample.skyVisibility = lerp(float4(0, 0, 0, 1), skyVisibility, adaptiveProbe[2].w);
    sample.coverage = 1;
    return sample;
}

// The probe debug view (render/AmbientProbeDebug.h): one probe's own irradiance toward `normal`, the live sky included
// as surfaces receive it, as cosine-weighted mean radiance.
float3 adaptiveProbeDebugIrradiance(uint probe, float3 normal, float3 position)
{
    const int2 address = adaptiveProbeAddress(probe);
    const float4 c0 = adaptiveProbeTexel(address, 0), c1 = adaptiveProbeTexel(address, 1);
    const float4 c2 = adaptiveProbeTexel(address, 2), c3 = adaptiveProbeTexel(address, 3);
    float3 light = c0.rgb * 0.282095;
    light += c1.rgb * (0.488603 * normal.y);
    light += c2.rgb * (0.488603 * normal.z);
    light += c3.rgb * (0.488603 * normal.x);
    light += adaptiveProbeTexel(address, 4).rgb * (1.092548 * normal.x * normal.y);
    light += adaptiveProbeTexel(address, 5).rgb * (1.092548 * normal.y * normal.z);
    light += adaptiveProbeTexel(address, 6).rgb * (0.315392 * (3 * normal.z * normal.z - 1));
    light += adaptiveProbeTexel(address, 7).rgb * (1.092548 * normal.x * normal.z);
    light += adaptiveProbeTexel(address, 8).rgb * (0.546274 * (normal.x * normal.x - normal.y * normal.y));
    float3 irradiance = max(light, 0.0);
    const float liveSky = adaptiveProbe[2].z;
    if (liveSky > 0.0)
        irradiance += liveSky * evaluateSkyVisibility(float4(c1.w, c2.w, c3.w, c0.w), normal) * liveSkyRadiance(normal, position);
    return irradiance / 3.14159265358979;
}

// probeSunVisibility for the adaptive volume: plain trilinear over the probes in front of the receiver. 1 where no
// brick holds the position.
float adaptiveProbeSunVisibility(float3 position, float3 receiverNormal)
{
    const AdaptiveProbeCell cell = findAdaptiveProbeCell(position);
    if (cell.record == AdaptiveProbeNone) return 1.0;
    float share = 0, sum = 0;
    [loop] for (int neighbour = 0; neighbour < 8; ++neighbour) {
        const int3 corner = int3(neighbour & 1, (neighbour >> 1) & 1, neighbour >> 2);
        const int2 probe = adaptiveProbeAddress(adaptiveCellProbe(cell, corner));
        if (adaptiveProbeTexel(probe, 8).w < 0.5) continue;
        const float3 offset = float3(adaptiveProbeTexel(probe, 5).w, adaptiveProbeTexel(probe, 6).w, adaptiveProbeTexel(probe, 7).w);
        if (dot(receiverNormal, adaptiveProbePosition(cell, corner, offset) - position) < -0.05) continue;
        const float3 w = lerp(1.0 - cell.fraction, cell.fraction, float3(corner));
        share += saturate(adaptiveProbeTexel(probe, 4).w) * w.x * w.y * w.z;
        sum += w.x * w.y * w.z;
    }
    return sum > 0 ? share / sum : 1.0;
}
#endif
