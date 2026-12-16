// Sets each GPU-driven multi-draw command's instance count from GPU occlusion culling (GpuDrivenOpaque). Commands
// are indexed draws of five words: index count, instance count, first index, vertex offset, first instance.
// With compaction on, visible commands are also appended to their bucket's range of `compacted`, counted in
// `bucketCounts` (cleared beforehand), so count-buffer multi-draws skip culled commands.
// Cluster commands (a draw split into BasicMesh draw clusters) carry an object-space box: with cluster tests on, a
// box outside the view or behind this frame's depth hierarchy gets no instances.

struct VisibilityParameters
{
    uint4 counts; // commands, occlusion results present, compaction on, cluster tests on
    column_major float4x4 hierarchyViewProjection; // the view the hierarchy's depth was drawn from
    uint4 hierarchySource;                         // depth width, height, level count, flags
    uint4 hierarchyLevels[16];                     // width, height, offset in `hierarchy`
};

[[vk::binding(0, 0)]] cbuffer Parameters : register(b0, space0) { VisibilityParameters parameters; };
// Per command: the draw's OcclusionCulling command index, or ~0 when it was not tested.
[[vk::binding(1, 0)]] StructuredBuffer<uint> occlusionDraws : register(t1, space0);
[[vk::binding(2, 0)]] StructuredBuffer<uint> occlusionCommands : register(t2, space0);
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> commands : register(u3, space0);
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> compacted : register(u4, space0);
[[vk::binding(5, 0)]] RWStructuredBuffer<uint> bucketCounts : register(u5, space0);
// Per command: its bucket, and the bucket's first command.
[[vk::binding(6, 0)]] StructuredBuffer<uint2> commandBuckets : register(t6, space0);
// OcclusionCulling's reverse-Z hierarchy: every level, the farthest depth per cell.
[[vk::binding(7, 0)]] StructuredBuffer<float> hierarchy : register(t7, space0);
// BindlessInstance records (BindlessMaterials.slang), eleven float4 each; the model's columns come first.
[[vk::binding(8, 0)]] StructuredBuffer<float4> instanceRecords : register(t8, space0);
// Per command: box centre (w 1 when testable), extents.
[[vk::binding(9, 0)]] StructuredBuffer<float4> clusterBounds : register(t9, space0);

static const uint InstanceFloat4s = 11;

// Whether the box (object space, `model` to world) can be seen: inside the hierarchy's view and not behind its
// depth (reverse Z, so the hierarchy keeps the farthest). Anything crossing the near plane or not finite is visible.
bool clusterVisible(float4x4 model, float3 center, float3 extents)
{
    const float4x4 viewProjection = mul(parameters.hierarchyViewProjection, model);
    const uint flags = parameters.hierarchySource.w;
    const bool zeroToOne = (flags & 1u) != 0u;
    float2 low = float2(1.0e30), high = float2(-1.0e30);
    float nearest = 0.0;
    uint4 outside = uint4(0u); // corners beyond the left, right, bottom and top planes
    bool projected = true;
    for (uint corner = 0; corner < 8; ++corner)
    {
        const float3 offset = float3((corner & 1u) != 0u ? 1.0 : -1.0, (corner & 2u) != 0u ? 1.0 : -1.0,
                                     (corner & 4u) != 0u ? 1.0 : -1.0) * extents;
        const float4 clip = mul(viewProjection, float4(center + offset, 1.0));
        if (!all(isfinite(clip)))
            return true;
        outside += uint4(clip.x < -clip.w ? 1u : 0u, clip.x > clip.w ? 1u : 0u,
                         clip.y < -clip.w ? 1u : 0u, clip.y > clip.w ? 1u : 0u);
        if (clip.w <= 0.00001 || clip.z >= clip.w || clip.z < (zeroToOne ? 0.0 : -clip.w))
        {
            projected = false;
            continue;
        }
        float3 ndc = clip.xyz / clip.w;
        if ((flags & 2u) != 0u) ndc.y = -ndc.y;
        low = min(low, ndc.xy);
        high = max(high, ndc.xy);
        nearest = max(nearest, zeroToOne ? ndc.z : ndc.z * 0.5 + 0.5);
    }
    // Every corner beyond one side plane: outside the view.
    if (any(outside == 8u))
        return false;
    if (!projected || parameters.hierarchySource.z == 0u)
        return true;
    low = max(low, -1.0);
    high = min(high, 1.0);
    const float2 size = float2(parameters.hierarchySource.xy);
    const float2 first = max(floor((low * 0.5 + 0.5) * size) - 1.0, 0.0);
    const float2 last = min(ceil((high * 0.5 + 0.5) * size) + 1.0, size - 1.0);
    // The level where the rectangle spans at most two cells: at most nine reads.
    uint level = 0;
    float divisor = 2.0;
    while (level + 1u < parameters.hierarchySource.z && any((last - first) / divisor > 2.0))
    {
        ++level;
        divisor *= 2.0;
    }
    const uint4 cells = parameters.hierarchyLevels[level];
    const uint2 a = min(uint2(first / divisor), cells.xy - 1u), b = min(uint2(last / divisor), cells.xy - 1u);
    float farthest = 1.0;
    for (uint y = a.y; y <= b.y; ++y)
        for (uint x = a.x; x <= b.x; ++x)
            farthest = min(farthest, hierarchy[cells.z + y * cells.x + x]);
    return !(nearest + 0.00001 < farthest);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void visibilityMain(uint3 id : SV_DispatchThreadID)
{
    const uint command = id.x;
    if (command >= parameters.counts.x) return;
    const uint draw = occlusionDraws[command];
    const bool tested = parameters.counts.y != 0 && draw != 0xffffffffu;
    uint instances = tested ? occlusionCommands[draw * 5 + 1] : 1u;
    if (instances != 0 && parameters.counts.w != 0)
    {
        const float4 center = clusterBounds[command * 2];
        if (center.w > 0.5)
        {
            const uint record = commands[command * 5 + 4] * InstanceFloat4s;
            const float4x4 model = float4x4(instanceRecords[record], instanceRecords[record + 1], instanceRecords[record + 2],
                                            instanceRecords[record + 3]);
            // float4x4(rows) built from columns: transpose to the model matrix.
            if (!clusterVisible(transpose(model), center.xyz, clusterBounds[command * 2 + 1].xyz))
                instances = 0;
        }
    }
    commands[command * 5 + 1] = instances;
    if (parameters.counts.z == 0 || instances == 0) return;
    const uint2 bucket = commandBuckets[command];
    uint slot;
    InterlockedAdd(bucketCounts[bucket.x], 1u, slot);
    const uint target = (bucket.y + slot) * 5;
    compacted[target] = commands[command * 5];
    compacted[target + 1] = instances;
    compacted[target + 2] = commands[command * 5 + 2];
    compacted[target + 3] = commands[command * 5 + 3];
    compacted[target + 4] = commands[command * 5 + 4];
}
