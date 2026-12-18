// The adaptive probe volume's lookup (docs/ADAPTIVE_PROBE_VOLUMES.md; scene/AdaptiveProbeVolume.h owns the layout): its
// textures, the brick cell holding a position, and the box. AdaptiveProbeSampling.slang lights surfaces from it;
// FogAmbientVolumes.slang reads the sky visibility for fog. The lanes (SceneLightingParameters.slang adaptiveProbe, whose
// comment in AdaptiveProbeSampling.slang states them) are PLUTO_ADAPTIVE_PROBE_LANES: fog names its copy of them.
#ifndef PLUTO_ADAPTIVE_PROBE_LOOKUP
#define PLUTO_ADAPTIVE_PROBE_LOOKUP
#ifndef PLUTO_ADAPTIVE_PROBE_LANES
#define PLUTO_ADAPTIVE_PROBE_LANES adaptiveProbe
#endif

// The lookup stream, 4096 words a row (BuildAdaptiveProbeIndex), and 25 RGBA16F texels a probe.
[[vk::binding(28, 0)]] Sampler2D<uint> adaptiveProbeIndex : register(t28, space0);
[[vk::binding(29, 0)]] Sampler2D adaptiveProbeData : register(t29, space0);

static const uint AdaptiveProbeNone = 0xFFFFFFFFu;
static const int AdaptiveProbeTexels = 25;
static const uint AdaptiveProbeBrickRecord = 68;

bool adaptiveProbePresent() { return PLUTO_ADAPTIVE_PROBE_LANES[1].w > 0.5; }

uint adaptiveIndexWord(uint word) { return adaptiveProbeIndex.Load(int3(int(word & 4095u), int(word >> 12), 0)); }

// A probe's column in the data texture and its first row: computed once a probe, not once a texel.
int2 adaptiveProbeAddress(uint probe)
{
    const uint width = asuint(PLUTO_ADAPTIVE_PROBE_LANES[2].x);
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
    const float topLattice = PLUTO_ADAPTIVE_PROBE_LANES[1].w;
    const int3 topResolution = int3(PLUTO_ADAPTIVE_PROBE_LANES[1].xyz);
    const float3 units = float3(topResolution) * topLattice;
    float3 local = (position - PLUTO_ADAPTIVE_PROBE_LANES[0].xyz) / PLUTO_ADAPTIVE_PROBE_LANES[0].w;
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
    const uint record = asuint(PLUTO_ADAPTIVE_PROBE_LANES[2].y) + (word & 0x3FFFFFFFu) * AdaptiveProbeBrickRecord;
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
    return PLUTO_ADAPTIVE_PROBE_LANES[0].xyz + (cell.lattice + float3(cell.cell + corner) * cell.cellSize) * PLUTO_ADAPTIVE_PROBE_LANES[0].w + offset;
}

// The authored box's coordinates (0..1 inside).
float3 adaptiveVolumeCoordinates(float3 position)
{
    return (position - PLUTO_ADAPTIVE_PROBE_LANES[0].xyz) / max(PLUTO_ADAPTIVE_PROBE_LANES[3].xyz, 0.0001);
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
    const float3 edge = min(uvw, 1 - uvw) * PLUTO_ADAPTIVE_PROBE_LANES[3].xyz;
    const float distance = min(edge.x, min(edge.y, edge.z));
    const float blend = PLUTO_ADAPTIVE_PROBE_LANES[3].w;
    return blend > 0 ? saturate(distance / blend) : 1;
}

#endif
