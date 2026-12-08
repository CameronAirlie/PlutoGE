#include "Fullscreen.slang"
#include "PostProcessParameters.slang"
#include "ScreenSpaceCommon.slang"
#include "OceanLighting.slang"
[[vk::binding(0, 0)]] cbuffer Parameters : register(b0, space0) { PostProcessParameterBlock pass; };
[[vk::binding(1, 0)]] Sampler2D sceneTexture : register(t1, space0);
[[vk::binding(2, 0)]] Sampler2D depthTexture : register(t2, space0);
[[vk::binding(3, 0)]] Sampler2D normalTexture : register(t3, space0);
[[vk::binding(15, 0)]] cbuffer Ocean : register(b15, space0)
{
    column_major float4x4 localToWorld;
    float4 shallowOpacity, deepSmoothness, foamVisibility, waves;
    float4 underwater, surface, sunDirectionTime, crestTintStyle;
    int4 mask;
    int4 areaCounts[8];
    float4 points[256];
    float4 waveShape[8], waveMotion[8];
    float4 crestFoam, detail, flow;
    float4 reflections, contact;
    float4 ripples[32];
    float4 rippleShape;
    int4 rippleCount;
};
#include "OceanWaves.slang"
#include "OceanRipples.slang"
#include "OceanSceneEffects.slang"
[shader("vertex")]
FullscreenVertexOutput vertexMain(uint id : SV_VertexID) { return fullscreenVertex(id); }

bool waterAt(float2 p)
{
    if (mask.y == 0) return true;
    bool covered = false;
    for (int area = 0; area < min(mask.y, 8); ++area)
    {
        int count = min(areaCounts[area].x, 32);
        if (count < 3) continue;
        bool inside = false;
        int previous = count - 1;
        for (int current = 0; current < count; ++current)
        {
            float2 a = points[area * 32 + current].xy, b = points[area * 32 + previous].xy;
            if ((a.y > p.y) != (b.y > p.y))
                if (p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) inside = !inside;
            previous = current;
        }
        covered = covered || inside;
    }
    // Default polygons exclude water; inversion limits water to their union.
    return mask.x != 0 ? covered : !covered;
}
// Both views measure only the distance travelled through water, in world units.
// Visibility depth is a hard upper bound even when turbidity or opacity is zero.
float3 waterTransmission(float path)
{
    float ratio = max(path,0.0) / max(foamVisibility.w,.01);
    float fadeStart = clamp(underwater.x,0.0,.99);
    float fadeEnd = min(1.0,fadeStart+max(underwater.y,.01));
    float cutoff = 1.0-smoothstep(fadeStart,fadeEnd,ratio);
    return exp(-float3(2.2,1.4,.8)*ratio*max(surface.w,0.0)*max(underwater.z,0.0))*cutoff;
}
// Fade displacement below its useful screen-space scale at grazing distances.
// Keep the full wave normals for reflection detail; CPU gameplay sampling stays camera-independent.
float oceanDisplacementLod(float distance)
{
    return 1.0-smoothstep(max(waves.y*3.0,60.0),max(waves.y*12.0,240.0),distance);
}
// The camera's water state, the same for every pixel: computed once a frame by cameraMain into a 1 x 1 target
// (OceanCameraSlot) rather than per pixel. rgb the light reaching the water column above the camera, a the water's
// height above the camera, or -OCEAN_DRY when the camera is not underwater.
#define OCEAN_DRY 3.0e38
[[vk::binding(45, 0)]] Sampler2D oceanCameraState : register(t45, space0);

float4 evaluateOceanCamera()
{
    float3 origin = mul(pass.worldToLocal, float4(pass.cameraPosition.xyz, 1)).xyz;
    float cameraHeight = sampleWaves(origin.xz).height;
    if (!(origin.y < cameraHeight && waterAt(origin.xz)))
        return float4(0, 0, 0, -OCEAN_DRY);
    float3 surfaceWorld = mul(localToWorld, float4(origin.x, cameraHeight, origin.z, 1)).xyz;
    float3 up = normalize(mul(float3(0,1,0), (float3x3)pass.worldToLocal));
    float3 illumination = oceanAmbient(up) + max(directionalColor.rgb, 0.0) *
        max(directionalDirectionIntensity.w, 0.0) * saturate(dot(up, normalize(-directionalDirectionIntensity.xyz))) *
        oceanVisibility(surfaceWorld, up) / PI;
    return float4(illumination, cameraHeight);
}

[shader("fragment")]
float4 cameraMain(FullscreenVertexOutput input) : SV_Target
{
    return evaluateOceanCamera();
}

[shader("fragment")]
float4 fragmentMain(FullscreenVertexOutput input) : SV_Target
{
    float2 uv = orientFullscreenUv(input.uv, pass.flipY);
    float4 original = sceneTexture.Sample(uv);
    float depth = depthTexture.Sample(uv).r;
    float3 origin = mul(pass.worldToLocal, float4(pass.cameraPosition.xyz, 1)).xyz;
    float3 worldRay = reconstructWorldRay(uv, pass.view, pass.projection, pass.flipY);
    float3 ray = mul(pass.worldToLocal, float4(worldRay, 0)).xyz;
    float3 scenePosition = reconstructWorldPosition(uv, max(depth, 0.0000001), pass.inverseViewProjection, pass.flipY, pass.zeroToOneDepth);
    float sceneDistance = depth <= 0.0000001 ? 100000.0 : max(dot(scenePosition - pass.cameraPosition.xyz, worldRay), 0.0);
    // Fog-only distance data uses R32Float, independently of HDR colour targets.
    // Half precision quantizes the reconstructed water height at high altitude.
    // Zero denotes sky; one stops atmospheric fog at the camera.
    bool fogDepthPass = pass.parameters[4].x > .5;
    if (fogDepthPass)
        original = float4(max(pass.parameters[4].y > .5 ? original.r : 0.0,
                              depth > .0000001 ? 1.0/(1.0+sceneDistance) : 0.0), 0, 0, 1);
    float visibility = max(foamVisibility.w, .01);
    // The camera's state from cameraMain (written this frame before this pass).
    float4 camera = oceanCameraState.SampleLevel(float2(0.5, 0.5), 0.0);
    float cameraHeight = camera.a;
    if (cameraHeight > -OCEAN_DRY * 0.5)
    {
        if (fogDepthPass) return float4(1, 0, 0, 1);
        float path = sceneDistance;
        if (ray.y > .000001) path = min(path, (cameraHeight-origin.y) / ray.y);
        float ratio = path / visibility;
        float available = exp(-max(cameraHeight-origin.y, 0.0) / visibility * max(underwater.w, 0.0));
        float3 transmission = waterTransmission(path);
        float3 illumination = camera.rgb;
        float3 tint = lerp(shallowOpacity.xyz, deepSmoothness.xyz, saturate(max(ratio, 1.0 - available))) * available * illumination;
        return float4(original.rgb * transmission + tint * (1.0-transmission), original.a);
    }
    // Pixels that miss the water keep running, with a flat normal, until the normal's screen derivatives below: ddx and
    // ddy are undefined in a quad whose neighbours have returned, which made shorelines and the horizon flicker. A
    // wave whose pixels all miss leaves at once.
    bool miss = ray.y >= -0.0000001;
    if (WaveActiveAllTrue(miss)) return original;
    // Bracket the height field inside its conservative wave envelope. Safeguarded Newton
    // steps avoid the old flat-plane division instability on steep waves and near the horizon.
    float bound = max(crestFoam.w, .0001);
    float lower = max(0.0, (bound-origin.y)/ray.y);
    float upper = min(sceneDistance, (-bound-origin.y)/ray.y);
    // A flat sea's tiny wave envelope can collapse to one representable distance
    // at high altitude. That is a valid plane hit, not missing water coverage.
    miss = miss || upper < lower;
    if (WaveActiveAllTrue(miss)) return original;
    float distance = clamp(-origin.y/ray.y, lower, upper);
    float3 flatWorld = pass.cameraPosition.xyz+worldRay*distance;
    float wallContact = oceanWallContact(flatWorld);
    float damping = 1.0-wallContact*contact.y*.9;
    OceanWaveSample wave;
    for (int iteration = 0; iteration < 10; ++iteration)
    {
        float3 hit = origin + ray * distance;
        wave = sampleWaves(hit.xz);
        float displacementLod = oceanDisplacementLod(distance)*damping;
        float residual = hit.y-wave.height*displacementLod;
        if (abs(residual) < .0005) break;
        if (residual > 0) lower = distance; else upper = distance;
        float derivative = ray.y-dot(wave.gradient,ray.xz)*displacementLod;
        float candidate = distance-residual/(abs(derivative)>.00001 ? derivative : -.00001);
        distance = candidate > lower && candidate < upper ? candidate : (lower+upper)*.5;
    }
    miss = miss || distance <= 0 || distance >= sceneDistance;
    if (WaveActiveAllTrue(miss)) return original;
    float3 localHit = origin + ray * distance;
    // The pixel's footprint on the water, in local units: one pixel's width across the view, stretched
    // along it by the grazing angle. Shading normals keep only the waves this footprint can resolve;
    // heights are unfiltered, so the same sample validates the hit.
    float rayLength = max(length(ray), .000001);
    float across = distance * rayLength * 2.0 * pass.inverseResolution.y / max(abs(pass.projection[1][1]), .0001);
    float along = across / max(abs(ray.y) / rayLength, .01);
    float2 viewHorizontal = dot(ray.xz, ray.xz) > .0000001 ? normalize(ray.xz) : float2(1, 0);
    float4 footprint = float4(float2(-viewHorizontal.y, viewHorizontal.x) * across, viewHorizontal * along);
    wave = sampleWaves(localHit.xz, footprint);
    miss = miss || abs(localHit.y-wave.height*oceanDisplacementLod(distance)*damping) > .02 || !waterAt(localHit.xz);
    if (WaveActiveAllTrue(miss)) return original;
    // The fog distance pass is uniform and takes no derivatives.
    if (fogDepthPass) return miss ? original : float4(max(original.r, 1.0/(1.0+distance)), 0, 0, 1);
    float dx = wave.gradient.x*damping, dz = wave.gradient.y*damping;
    float slopeVariance = wave.slopeVariance*damping*damping;
    // Small wind ripples enrich close reflections; like the waves they fade once a pixel cannot resolve them.
    float rippleScale = saturate(abs(waves.x)*5.0) * detail.x * sqrt(damping);
    float2 ripplePhase = float2(dot(localHit.xz,float2(2.8,1.7)), dot(localHit.xz,float2(-1.9,3.4)))
        + sunDirectionTime.w * waves.z * float2(-2.1,2.7);
    float2 rippleBand = float2(oceanWaveBand(float2(2.8,1.7)/3.276, 3.276, footprint),
                               oceanWaveBand(float2(-1.9,3.4)/3.895, 3.895, footprint));
    float2 rippleSlope = (float2(2.8,1.7)*cos(ripplePhase.x)*rippleBand.x + float2(-1.9,3.4)*cos(ripplePhase.y)*rippleBand.y) * rippleScale;
    slopeVariance += .5*rippleScale*rippleScale*((1.0-rippleBand.x*rippleBand.x)*10.73 + (1.0-rippleBand.y*rippleBand.y)*15.17);
    dx += rippleSlope.x;
    dz += rippleSlope.y;
    // Rings from bodies touching the water (WaterEffectsComponent); they fade before turning into subpixel noise.
    float interactionFade = 1.0-smoothstep(60.0, 160.0, distance);
    OceanRippleSample interaction = sampleRipples(localHit.xz);
    dx += interaction.gradient.x*interactionFade;
    dz += interaction.gradient.y*interactionFade;
    float3 normal = normalize(mul(float3(-dx,1,-dz), (float3x3)pass.worldToLocal));
    float thickness = max(sceneDistance - distance, 0.0);
    float factor = saturate(thickness / visibility);
    float3 worldHit = pass.cameraPosition.xyz + worldRay * distance;
    float shadow = oceanVisibility(worldHit, normal);
    float3 lightDirection = normalize(-directionalDirectionIntensity.xyz);
    float3 sunlight = max(directionalColor.rgb, 0.0) * max(directionalDirectionIntensity.w, 0.0) * shadow;
    float3 ambient = oceanAmbient(normal);
    float3 irradiance = ambient + sunlight * saturate(dot(normal, lightDirection)) / PI;
    float3 tint = lerp(shallowOpacity.xyz, deepSmoothness.xyz, factor) * irradiance;
    // Art-directed crest/trough separation keeps rolling swells legible even over deep water.
    float swellHeight = wave.height / max(waves.x,.001);
    float crestBand = smoothstep(-.08,.42,swellHeight);
    float facing = saturate(dot(normal,lightDirection)*.5+.5);
    float3 seaColor = lerp(deepSmoothness.rgb*.65,shallowOpacity.rgb,smoothstep(-.4,.18,swellHeight));
    seaColor = lerp(seaColor,crestTintStyle.rgb,crestBand*(.35+.45*facing));
    float3 stylizedTint = seaColor * (ambient + sunlight*(.2+.8*facing)/PI);
    tint = lerp(tint,stylizedTint,saturate(crestTintStyle.w));
    // Forward scattering makes illuminated wave crests glow without emitting light at night.
    float crest = saturate(localHit.y / max(abs(waves.x), .001)) * (1.0-factor*.5);
    tint += shallowOpacity.rgb * sunlight * crest * pow(saturate(dot(worldRay, lightDirection)), 4.0) * .35;
    float3 up = normalize(mul(float3(0,1,0), (float3x3)pass.worldToLocal));
    // Only the waves' tilt bends the view: a flat surface leaves the bottom where it is. Offsetting by the whole
    // normal shifted the image by a constant 2% of the screen, which drew a copy of the shore inside the water.
    float2 refractionBend = mul((float3x3)pass.view, normal).xy - mul((float3x3)pass.view, up).xy;
    float2 refractedUv = saturate(uv + refractionBend * surface.x * saturate(thickness));
    // Explicit level 0: this runs after early returns, so neighbouring pixels may have left and the implicit
    // derivatives of refractedUv are undefined along silhouettes such as the shoreline.
    float refractedDepth = depthTexture.SampleLevel(refractedUv, 0.0).r;
    float3 refractedPosition = reconstructWorldPosition(refractedUv, max(refractedDepth, .0000001), pass.inverseViewProjection, pass.flipY, pass.zeroToOneDepth);
    // Only what lies under this water can be seen through it: not foreground geometry, nor the bank or the
    // sky beyond the shoreline.
    if ((refractedDepth > .0000001 && (dot(refractedPosition - pass.cameraPosition.xyz, worldRay) < distance ||
                                       mul(pass.worldToLocal, float4(refractedPosition, 1)).y > localHit.y)) ||
        (refractedDepth <= .0000001 && depth > .0000001))
    {
        refractedUv = uv;
        refractedDepth = depth;
        refractedPosition = scenePosition;
    }
    float refractedPath = refractedDepth > .0000001 ? length(refractedPosition-worldHit) : 100000.0;
    float3 transmission = waterTransmission(refractedPath);
    float3 bottomLocal = mul(pass.worldToLocal, float4(scenePosition,1)).xyz;
    float caustics = depth > .0000001 && bottomLocal.y < wave.height
        ? waterCaustics(bottomLocal, sunDirectionTime.w) : 0.0;
    float3 bottomLighting = sceneTexture.SampleLevel(refractedUv, 0.0).rgb * (1.0 + sunlight * caustics);
    float3 refracted = bottomLighting * transmission + tint * (1.0-transmission);
    // Slope variance the footprint filtered out widens the GGX lobe (alpha^2 grows by the variance),
    // so distant water becomes a soft sky reflection with a broad glitter path instead of speckle.
    // Remaining screen-space normal variance still broadens what the filter kept.
    float3 quadNormal = miss ? up : normal;
    float variance = dot(ddx(quadNormal), ddx(quadNormal)) + dot(ddy(quadNormal), ddy(quadNormal));
    float baseAlpha = pow(1.0-saturate(deepSmoothness.w), 2.0);
    float roughness = clamp(sqrt(sqrt(baseAlpha*baseAlpha + slopeVariance) + variance), .06, 1.0);
    // Rough water reflects less at grazing angles than a mirror would.
    float fresnel = .0204 + (max(1.0-roughness, .0204) - .0204) * pow(1.0 - saturate(dot(-worldRay,normal)), 5.0);
    // A reflection that would leave below the horizon hits the next wave, not the ground under the sky
    // model. Keep it just above the horizon, as the filtered surface it stands in for would.
    float3 reflectedDirection = reflect(worldRay, normal);
    reflectedDirection = normalize(reflectedDirection + up * max(.02 - dot(reflectedDirection, up), 0.0));
    float3 reflection = oceanEnvironment(reflectedDirection, roughness, ambient);
    float4 sceneReflection = oceanSceneReflection(worldHit,normal,reflectedDirection,roughness,distance*rayLength);
    reflection = lerp(reflection,sceneReflection.rgb,sceneReflection.a);
    float3 specular = sunlight * oceanSunSpecular(normal, -worldRay, lightDirection, roughness) * (1.0+.5*crestTintStyle.w);
    float3 color = refracted * (1.0-fresnel) + reflection * fresnel + specular;
    float shoreDepth = depth > .0000001 ? max(wave.height-bottomLocal.y, 0.0) : foamVisibility.w*100.0;
    float shore = (1.0-smoothstep(0.0,max(surface.y,.001),shoreDepth)) * max(surface.z,0.0);
    float pattern = waterFoamPattern(localHit.xz, sunDirectionTime.w);
    float wash = .65 + .35*sin(shoreDepth*6.0 - sunDirectionTime.w*waves.z*2.0 + pattern*3.0);
    float whitecaps = smoothstep(crestFoam.x,crestFoam.x+.15,wave.crest) * crestFoam.y;
    float contactFoam = pow(wallContact,2.0)*contact.w*(.3+.7*pattern);
    float foam = saturate(shore*wash*(.35+.65*pattern) + whitecaps*pattern*damping + contactFoam +
                          interaction.foam*interactionFade*(.4+.6*pattern));
    color *= 1.0-wallContact*contact.z;
    color = lerp(color,foamVisibility.xyz * irradiance,saturate(foam));
    return miss ? original : float4(lerp(refracted,color,saturate(shallowOpacity.w)),original.a);
}
