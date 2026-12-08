// Bindless compute check (tests/RayTracingChecks.h, CheckBindlessCompute): one thread per listed bindless index samples
// that texture's centre at mip 0. Exercises compute pipelines that bind the device's bindless table
// (rhi::ComputePipelineDescriptor::bindlessTextures), as textured ray-traced hits do (DDGIRayQueryTraceTextured).
[[vk::binding(0, 0)]] StructuredBuffer<uint> textureIndices : register(t0, space0);
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> result : register(u1, space0);
[[vk::binding(0, 4)]] Sampler2D bindlessTextures[] : register(t0, space4);

[shader("compute")]
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    result[id.x] = bindlessTextures[NonUniformResourceIndex(textureIndices[id.x])].SampleLevel(float2(0.5, 0.5), 0.0);
}
