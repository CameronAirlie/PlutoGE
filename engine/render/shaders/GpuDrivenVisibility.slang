// Sets each GPU-driven multi-draw command's instance count from GPU occlusion culling (GpuDrivenOpaque). Commands
// are indexed draws of five words: index count, instance count, first index, vertex offset, first instance.
// With compaction on, visible commands are also appended to their bucket's range of `compacted`, counted in
// `bucketCounts` (cleared beforehand), so count-buffer multi-draws skip culled commands.

struct VisibilityParameters
{
    uint4 counts; // commands, occlusion results present, compaction on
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

[shader("compute")]
[numthreads(64, 1, 1)]
void visibilityMain(uint3 id : SV_DispatchThreadID)
{
    const uint command = id.x;
    if (command >= parameters.counts.x) return;
    const uint draw = occlusionDraws[command];
    const bool tested = parameters.counts.y != 0 && draw != 0xffffffffu;
    const uint instances = tested ? occlusionCommands[draw * 5 + 1] : 1u;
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
