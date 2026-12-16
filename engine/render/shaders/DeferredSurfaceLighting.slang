// Deferred surface lighting (render/src/DeferredSurfaceLighting.h): the lighting terms opaque surfaces' geometry
// pipelines leave out, evaluated once per pixel from the G-buffer and added to the scene colour in one pass. Each term
// is a specialisation constant below, so a frame's pipeline holds only the terms it defers, and the pixel's normal
// alpha (SurfaceNormalMarks.slang) says which of them apply to it:
//
//  - Local lights (kSurfaceDeferredLocalLights in the geometry pass): point, spot and rectangle lights through
//    BasicLit's own loop (accumulateLocalLights), so the lighting model, shadows, contact shadows and micro-shadowing
//    are the forward path's.
//  - Reflection captures (kSurfaceDeferredCaptures): the geometry pass weighed the captures and scaled the sky
//    reflection by the coverage they leave; this adds coverage * blended, relit capture reflection * specular
//    occlusion, completing BasicLit's lerp(sky, captures, coverage), to the scene colour and to the environment
//    reflection target when the frame has one (SSR and DDGI refine it). The luminance that relights them is in
//    material.z (BakedEnvironment.slang encodeCaptureRelight).
//
// Both serve surfaces the G-buffer describes completely (render/src/DeferredSurfaceLighting.h): standard materials
// without clear coat, sheen, transmission or graph lighting; captures also need a lightmap. Sharing the pass reads the
// depth and G-buffer and blends the scene colour once for both, which on a shared-memory GPU is most of each one's
// cost. New terms take the next constant id and a mark (SurfaceNormalMarks.slang).
#define PLUTO_STANDARD_MATERIAL 1
#include "BasicLit.slang"
#include "DepthReceiver.slang"

[[vk::binding(12, 0)]] Sampler2D deferredNormal : register(t12, space0);
[[vk::binding(13, 0)]] Sampler2D deferredAlbedo : register(t13, space0);
[[vk::binding(14, 0)]] Sampler2D deferredMaterial : register(t14, space0);

// The terms this pipeline adds (DeferredSurfaceTerm in DeferredSurfaceLighting.h); ids after BasicLit's own.
[vk::constant_id(20)] const bool kDeferredLocalLightTerm = false;
[vk::constant_id(21)] const bool kDeferredCaptureTerm = false;

[shader("vertex")]
ScreenTriangleVertex deferredSurfaceLightingVertex(uint id : SV_VertexID)
{
    return screenTriangleVertex(id);
}

// Reflection captures' share of the environment reflection at a pixel deferring them.
float3 deferredCaptureReflection(float3 position, float3 normal, float3 viewDirection, float4 material, float3 f0,
                                 float ndotv)
{
    const float roughness = material.g;
    const float3 direction = reflect(-viewDirection, normal);
    float relightLuminance;
    const bool relit = decodeCaptureRelight(material.b, lightmapLayers.w, relightLuminance);
    // Captures arrive most specific first; each claims only the coverage the earlier ones left (as BasicLit).
    float weightSum = 0.0;
    float3 captured = 0.0;
    for (int i = 0; i < 4; ++i)
    {
        const float weight = iblWeight(i, position) * (1.0 - weightSum);
        weightSum += weight;
        if (weight <= 0.0) continue;
        float3 radiance = iblRadiance(i, position, direction, roughness);
        // A grey irradiance of this luminance: iblRelightFactor reads only its luminance.
        if (relit) radiance *= iblRelightFactor(i, normal, float3(relightLuminance));
        captured += radiance * weight;
    }
    // BasicLit lerps the normalised blend in by the coverage; their product is the weighted sum itself below full
    // coverage, and the normalised sum at it.
    return captured / max(weightSum, 0.0001) * saturate(weightSum) * iblSpecularResponse(f0, roughness, ndotv) *
           specularOcclusion(material.a, ndotv, roughness);
}

struct DeferredSurfaceLight
{
    float3 color;      // everything added to the scene colour
    float3 reflection; // the part that is environment reflection (captures)
};

// The deferred terms at a pixel; false where it defers none, so the fragment is discarded before it blends.
bool deferredSurfaceLight(float4 screenPosition, out DeferredSurfaceLight light)
{
    light.color = 0.0;
    light.reflection = 0.0;
    const int2 pixel = int2(screenPosition.xy);
    // The local-light loop needs the fragment quad's derivatives, as the forward loop's fragments have them: taken
    // before any branch, while every pixel of the quad is active. A step to the sky or to another surface is replaced
    // by quadDepthReceiver. Without local lights nothing needs them, and the mark is read before the depth.
    float depth = 0.0, acrossX = 0.0, acrossY = 0.0;
    float3 world = 0.0, quadDx = 0.0, quadDy = 0.0;
    if (kDeferredLocalLightTerm)
    {
        depth = receiverDepth(pixel);
        world = receiverWorldPosition(pixel, depth);
        quadDx = ddx(world);
        quadDy = ddy(world);
        acrossX = QuadReadAcrossX(depth);
        acrossY = QuadReadAcrossY(depth);
    }
    // On a shared-memory GPU the pass is bound by what it reads, so each read waits for the test before it.
    const float4 encodedNormal = deferredNormal.Load(int3(pixel, 0));
    const bool lights = kDeferredLocalLightTerm && surfaceDefersLocalLights(encodedNormal.a);
    const bool captures = kDeferredCaptureTerm && surfaceDefersCaptures(encodedNormal.a);
    if (!lights && !captures)
        return false;
    if (!kDeferredLocalLightTerm)
    {
        depth = receiverDepth(pixel);
        world = receiverWorldPosition(pixel, depth);
    }
    if (depth <= 0.0)
        return false;
    const float3 normal = normalize(encodedNormal.xyz * 2.0 - 1.0);
    const float4 material = deferredMaterial.Load(int3(pixel, 0));
    const float metallic = material.r, roughness = material.g;
    // Captures alone need albedo only where metal tints the reflection.
    const float3 albedo = lights || metallic > 0.0 ? deferredAlbedo.Load(int3(pixel, 0)).rgb : float3(0.0);
    const float3 viewDirection = normalize(cameraPositionAmbient.xyz - world);
    const float3 f0 = lerp(float3(0.04), albedo, metallic);
    // BasicLit's BRDF inputs (SurfaceBrdf.slang), so both terms respond as the forward ones do.
    const BrdfSurface brdf = brdfSurface(normal, viewDirection, albedo, metallic, roughness, f0, 0.0);
    if (lights)
    {
        const DepthReceiver depthSurface = quadDepthReceiver(pixel, depth, world, quadDx, quadDy, acrossX, acrossY,
                                                             cameraPositionAmbient.xyz);
        LocalLightReceiver receiver;
        receiver.position = depthSurface.world;
        receiver.normal = normal;
        receiver.planeNormal = depthSurface.planeNormal;
        receiver.worldDx = depthSurface.worldDx;
        receiver.worldDy = depthSurface.worldDy;
        // The surface's own depth, as its fragment's SV_Position had it: contact shadow masks match pixels by depth.
        receiver.screenPosition = float4(screenPosition.xy, depth, 1.0);
        receiver.occlusion = material.a;
        receiver.diffuseTransmittance = 0.0;
        // Only draws on the default channel defer their local lights (DeferredLocalLightEligible).
        receiver.lightChannels = 1u;
        const SurfaceLayers layers = surfaceLayers(brdf, 0.0, 0.0, float3(0.0), 0.0);
        ShaderGraphState graphState = (ShaderGraphState)0;
        float3 lighting = 0.0, specular = 0.0;
        accumulateLocalLights(receiver, brdf, layers, false, false, graphState, lighting, specular);
        light.color += lighting;
    }
    if (captures)
    {
        light.reflection = deferredCaptureReflection(world, normal, viewDirection, material, f0, brdf.ndotv);
        light.color += light.reflection;
    }
    return true;
}

// Additively blended (premultiplied, zero alpha) into the scene colour.
[shader("fragment")]
float4 deferredSurfaceLightingFragment(ScreenTriangleVertex input) : SV_Target0
{
    DeferredSurfaceLight light;
    if (!deferredSurfaceLight(input.position, light))
        discard;
    return float4(light.color, 0.0);
}

struct DeferredSurfaceLightingReflectionsOutput
{
    float4 color : SV_Target0;
    // The environment reflection target (BasicLit FragmentOutput.environmentSpecular): its sky share in alpha stays.
    float4 environmentSpecular : SV_Target1;
};

// The same, adding the captures' share to the environment reflection target too.
[shader("fragment")]
DeferredSurfaceLightingReflectionsOutput deferredSurfaceLightingReflectionsFragment(ScreenTriangleVertex input)
{
    DeferredSurfaceLight light;
    if (!deferredSurfaceLight(input.position, light))
        discard;
    DeferredSurfaceLightingReflectionsOutput output;
    output.color = float4(light.color, 0.0);
    output.environmentSpecular = float4(light.reflection, 0.0);
    return output;
}
