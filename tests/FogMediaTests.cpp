// The renderer's fog policy (docs/FOG.md), render-only: height fog settings and packing, which fog a view draws when
// the scene and the camera both have one, fog volume shapes and selection, and the fog media block.
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/FogVolume.h"
#include "PlutoGE/render/HeightFog.h"
#include "../engine/render/src/atmosphere/FogMedia.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace PlutoGE;

namespace
{
    void Check(bool value, const std::string &message)
    {
        if (!value)
            throw std::runtime_error(message);
    }

    bool Near(float a, float b, float tolerance = 1e-4f) { return std::abs(a - b) <= tolerance; }

    std::size_t CountFog(const std::vector<render::BasicPostProcessEffect> &effects)
    {
        return static_cast<std::size_t>(std::count_if(effects.begin(), effects.end(), [](const auto &effect)
                                                      { return effect.type == render::BasicPostProcessEffectType::VolumetricFog; }));
    }

    void HeightFogSettingsAndPacking()
    {
        render::HeightFogSettings wild;
        wild.density = -1.0f;
        wild.anisotropy = 4.0f;
        wild.stepCount = 1000;
        wild.color = {2.0f, NAN, 0.5f};
        wild.noiseScale = 0.0f;
        const auto sane = wild.Sanitized();
        Check(sane.density == 0.0f && Near(sane.anisotropy, 0.85f) && sane.stepCount == render::HeightFogSettings::kMaxStepCount,
              "Height fog settings clamp to the renderer's ranges");
        Check(sane.color == glm::vec3(1.0f, 1.0f, 0.5f) && sane.noiseScale == 1.0f, "Non-finite colours take defaults");

        render::HeightFogSettings settings;
        settings.density = 0.02f;
        settings.baseHeight = 12.0f;
        settings.volumetricDistance = 120.0f;
        settings.localLightContribution = 2.0f;
        settings.noiseWind = {3.0f, -2.0f};
        settings.halfResolution = false;
        const auto packet = render::PackHeightFogEffect(settings);
        Check(packet.type == render::BasicPostProcessEffectType::VolumetricFog, "The packet is a fog packet");
        Check(Near(packet.parameters[0].w, 0.02f) && Near(packet.parameters[1].y, 12.0f) && Near(packet.parameters[1].z, 120.0f),
              "Density, base height and volumetric distance reach lanes 0.w, 1.y and 1.z");
        Check(Near(packet.parameters[6].x, 3.0f) && Near(packet.parameters[6].y, 2.0f) && Near(packet.parameters[6].z, -2.0f),
              "Noise wind and the local light contribution reach lane 6");
        Check(packet.volumetricResolutionDivisor == 1u, "Half Resolution off traces at full resolution");
        Check(Near(packet.parameters[7].x, 1.0f) && packet.parameters[7].y == 0.0f,
              "Sky Occlusion (on by default) and Shadow Sky Occlusion (off) reach lane 7.xy");
        auto occlusion = settings;
        occlusion.skyOcclusion = 3.0f;
        occlusion.shadowSkyOcclusion = -1.0f;
        const auto clamped = occlusion.Sanitized();
        Check(clamped.skyOcclusion == 1.0f && clamped.shadowSkyOcclusion == 0.0f, "Sky occlusion settings clamp to 0-1");

        const auto mediaOnly = render::PackHeightFogEffect(render::HeightFogSettings::MediaOnly());
        Check(mediaOnly.parameters[0].w == 0.0f && mediaOnly.parameters[3].y == 0.0f,
              "The media-only fog draws no height fog and no haze");
    }

    void FogPrecedence()
    {
        using render::BasicPostProcessEffect;
        using render::BasicPostProcessEffectType;
        auto sceneFog = render::PackHeightFogEffect({});
        sceneFog.parameters[0].w = 0.5f;
        auto cameraFog = render::PackHeightFogEffect({});
        cameraFog.parameters[0].w = 0.25f;
        const BasicPostProcessEffect tone{BasicPostProcessEffectType::ToneMapping};

        std::vector<BasicPostProcessEffect> both{sceneFog, tone, cameraFog};
        render::ResolveFogEffects(both, false);
        Check(CountFog(both) == 1 && both.size() == 2 && Near(both[0].parameters[0].w, 0.5f),
              "The scene's fog overrides the camera's");

        std::vector<BasicPostProcessEffect> cameraOnly{tone, cameraFog};
        render::ResolveFogEffects(cameraOnly, false);
        Check(CountFog(cameraOnly) == 1 && Near(cameraOnly[1].parameters[0].w, 0.25f), "Camera fog draws without scene fog");

        std::vector<BasicPostProcessEffect> none{tone};
        render::ResolveFogEffects(none, false);
        Check(CountFog(none) == 0, "No fog medium, no fog pass");
        render::ResolveFogEffects(none, true);
        Check(CountFog(none) == 1 && none.back().parameters[0].w == 0.0f, "Fog volumes alone get a media-only fog pass");
    }
}

namespace
{
    render::FogVolume BoxAt(glm::vec3 centre, glm::vec3 size, render::FogVolumeSettings settings = {})
    {
        return render::FogVolume::Placed(settings, glm::translate(glm::mat4(1.0f), centre) * glm::scale(glm::mat4(1.0f), size));
    }

    void FogVolumeShapes()
    {
        render::FogVolumeSettings wild;
        wild.density = 1000.0f;
        wild.albedo = {2.0f, -1.0f, NAN};
        wild.edgeFade = 3.0f;
        const auto sane = wild.Sanitized();
        Check(sane.density == render::FogVolumeSettings::kMaxDensity && sane.albedo == glm::vec3(1.0f, 0.0f, 1.0f) &&
                  sane.edgeFade == 1.0f, "Fog volume settings clamp");
        auto multiply = wild;
        multiply.blend = render::FogVolumeBlend::Multiply;
        Check(multiply.Sanitized().density == render::FogVolumeSettings::kMaxMultiplier, "Multipliers clamp lower");

        render::FogVolumeSettings hard;
        hard.edgeFade = 0.0f;
        const auto box = BoxAt({0, 0, 0}, {4, 2, 4}, hard);
        Check(Near(render::FogVolumeShapeWeight(box, {1.9f, 0.9f, -1.9f}), 1.0f), "A hard box is full up to its faces");
        Check(render::FogVolumeShapeWeight(box, {2.1f, 0, 0}) == 0.0f, "Outside a box is empty");
        render::FogVolumeSettings soft;
        soft.edgeFade = 0.5f;
        soft.shape = render::FogVolumeShape::Ellipsoid;
        const auto ellipsoid = BoxAt({0, 0, 0}, {4, 4, 4}, soft);
        Check(Near(render::FogVolumeShapeWeight(ellipsoid, {0, 0, 0}), 1.0f), "An ellipsoid's core is full");
        Check(Near(render::FogVolumeShapeWeight(ellipsoid, {1.5f, 0, 0}), 0.5f), "An ellipsoid fades over its edge fade");
        Check(render::FogVolumeShapeWeight(ellipsoid, {1.9f, 1.9f, 0}) == 0.0f, "An ellipsoid's box corners are empty");
        Check(Near(ellipsoid.BoundingRadius(), std::sqrt(12.0f)) && Near(box.Height(), 2.0f), "Volume bounds");

        Check(!render::FogVolume::Placed({}, glm::scale(glm::mat4(1.0f), glm::vec3(0.0f))).Visible(),
              "A zero-sized volume draws nothing");
        render::FogVolumeSettings neutral;
        neutral.blend = render::FogVolumeBlend::Multiply;
        neutral.density = 1.0f;
        Check(!BoxAt({}, glm::vec3(1.0f), neutral).Visible(), "A Multiply 1 volume changes nothing");
        render::FogVolumeSettings glow;
        glow.density = 0.0f;
        glow.emission = {0.1f, 0, 0};
        Check(BoxAt({}, glm::vec3(1.0f), glow).Visible(), "A glowing volume of no density still draws");
    }

    void FogVolumeSelection()
    {
        // Looking down -Z from the origin with a 90 degree field of view.
        const glm::mat4 viewProjection = glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 1000.0f);
        const std::vector<render::FogVolume> volumes{
            BoxAt({0, 0, -50}, glm::vec3(4.0f)),  // ahead, 48 m
            BoxAt({0, 0, -10}, glm::vec3(4.0f)),  // ahead, 8 m
            BoxAt({0, 0, 30}, glm::vec3(4.0f)),   // behind
            BoxAt({0, 0, -500}, glm::vec3(4.0f)), // beyond the range
            BoxAt({0, 0, 1}, glm::vec3(4.0f)),    // around the camera
        };
        const auto selected = render::SelectFogVolumes(volumes, {0, 0, 0}, viewProjection, 100.0f, 16);
        Check(selected.size() == 3, "Volumes behind the view or beyond the range are skipped");
        Check(Near(selected[0].Centre().z, 1.0f) && Near(selected[1].Centre().z, -10.0f) && Near(selected[2].Centre().z, -50.0f),
              "Volumes are nearest first, a volume around the camera first of all");
        Check(render::SelectFogVolumes(volumes, {0, 0, 0}, viewProjection, 100.0f, 2).size() == 2, "Selection keeps at most the cap");
    }

    void FogMediaPacking()
    {
        render::BasicLighting lighting;
        render::BasicPointLight lamp;
        lamp.intensity = 10.0f;
        lamp.volumetricScattering = 2.0f;
        lighting.pointLights = {lamp, lamp};
        lighting.pointLights[1].volumetricScattering = 0.0f;
        render::BasicLighting::SpotLight spot;
        spot.light = lamp;
        spot.light.volumetricScattering = 0.5f;
        lighting.spotLights = {spot};

        lighting.pointLights[0].position = {0, 0, -20};
        lighting.pointLights[0].range = 5.0f;
        lighting.pointLights[1].position = {0, 0, -100}; // does not glow: no reach
        lighting.spotLights[0].light.position = {0, 0, -8};
        lighting.spotLights[0].light.range = 2.0f;
        auto media = render::PackFogMedia({}, lighting, 0.0f, {}, 1000.0f);
        Check(!media.Active() && media.lightScattering[0].x == 0.0f, "Without a light contribution nothing glows");
        media = render::PackFogMedia({}, lighting, 1.5f, {}, 1000.0f);
        Check(media.Active() && media.LightCount() == 3 && Near(media.header.y, 1.5f), "Glowing lights make the media active");
        Check(Near(media.froxels.y, 6.0f) && Near(media.froxels.z, 25.0f),
              "The media span the distances their glowing lights reach");
        Check(media.lightScattering[0].x == 2.0f && media.lightScattering[0].y == 0.0f && media.lightScattering[0].z == 0.5f,
              "Each light's scattering sits at its packed id: points, then spots");

        render::FogVolumeSettings clearing;
        clearing.blend = render::FogVolumeBlend::Multiply;
        clearing.density = 0.0f;
        clearing.shape = render::FogVolumeShape::Ellipsoid;
        const std::vector<render::FogVolume> volumes{BoxAt({1, 2, 3}, {2, 4, 6}, clearing)};
        media = render::PackFogMedia(volumes, render::BasicLighting{}, 1.0f, {1, 2, 3}, 1000.0f);
        Check(media.froxels.y == 0.0f && Near(media.froxels.z, glm::length(glm::vec3(1, 2, 3))),
              "A volume around the camera spans from it");
        Check(media.Active() && media.VolumeCount() == 1, "A volume makes the media active");
        const auto &packed = media.volumes[0];
        Check(packed.shape.x == 1.0f && packed.shape.y == 1.0f && packed.shape.w == 0.0f, "Shape, blend and multiplier pack");
        const glm::vec4 world(1, 4, 3, 1); // the top face's centre
        Check(Near(glm::dot(packed.worldToVolume[1], world), 0.5f) && Near(packed.noise.z, 4.0f),
              "The world-to-volume rows and the volume's height pack");

        // Media beyond the volumetric distance draw through the analytic tail only: the froxels' span is empty.
        const std::vector<render::FogVolume> far{BoxAt({0, 0, -500}, glm::vec3(4.0f))};
        media = render::PackFogMedia(far, render::BasicLighting{}, 1.0f, {}, 80.0f);
        Check(media.Active() && media.froxels.y > media.froxels.z, "Distant media leave the froxels' span empty");
        const std::vector<render::FogVolume> straddling{BoxAt({0, 0, -78}, glm::vec3(8.0f))};
        media = render::PackFogMedia(straddling, render::BasicLighting{}, 1.0f, {}, 80.0f);
        Check(media.froxels.z == 80.0f, "The froxels' span stops at the volumetric distance");
    }

    void FogMediaMotionTracking()
    {
        render::BasicLighting lighting;
        render::BasicPointLight torch;
        torch.position = {0, 1, 0};
        torch.range = 6.0f;
        lighting.pointLights = {torch};
        const std::vector<render::FogVolume> volumes{BoxAt({10, 0, 0}, glm::vec3(4.0f))};
        const auto before = render::FogMediaFootprints(volumes, lighting, 1.0f);
        Check(before.size() == 2, "Each volume and glowing light leaves a footprint");
        Check(render::FogMediaFootprints(volumes, lighting, 0.0f).size() == 1, "Lights that do not glow leave none");

        auto still = render::CompareFogMediaFootprints(before, before);
        Check(still.spheres.empty() && !still.overflow, "Unchanged media did not move");

        lighting.pointLights[0].position = {1, 1, 0};
        const auto after = render::FogMediaFootprints(volumes, lighting, 1.0f);
        const auto moved = render::CompareFogMediaFootprints(before, after);
        Check(moved.spheres.size() == 2 && !moved.overflow, "A carried torch marks where it is and where it was");
        Check(Near(moved.spheres[0].x, 1.0f) && Near(moved.spheres[0].w, 6.0f) && Near(moved.spheres[1].x, 0.0f),
              "Motion spheres are the light's range around both positions");

        render::FogMediaParameters parameters;
        render::ApplyFogMediaMotion(parameters, moved);
        Check(parameters.froxels.w == 2.0f && parameters.motion[1] == moved.spheres[1], "Motion reaches the block");

        std::vector<render::FogVolume> many;
        for (int index = 0; index < 9; ++index)
            many.push_back(BoxAt({float(index) * 10.0f, 0, 0}, glm::vec3(2.0f)));
        const auto overflow = render::CompareFogMediaFootprints({}, render::FogMediaFootprints(many, {}, 1.0f));
        Check(overflow.overflow && overflow.spheres.empty(), "Too many changes at once start the whole volume over");
    }

    // Forest haze (ForestHaze.h): settings ranges, and the media block it joins near the canopy layer.
    void ForestHaze()
    {
        render::ForestHazeSettings wild;
        wild.strength = 9.0f;
        wild.fade = -3.0f;
        const auto sane = wild.Sanitized();
        Check(sane.strength == render::ForestHazeSettings::MaxStrength && sane.fade == render::ForestHazeSettings::MinFade,
              "Forest haze clamps to its ranges");
        wild.strength = std::nanf("");
        Check(!wild.Sanitized().Active(), "A broken strength turns the haze off");
        Check(!render::ForestHazeSettings{}.Active() && render::HeightFogSettings{}.forestHaze == render::ForestHazeSettings{},
              "Height fog has no forest haze by default");
        render::HeightFogSettings fog;
        fog.forestHaze.strength = 2.0f;
        Check(fog.Sanitized().forestHaze.strength == 1.0f, "Height fog sanitizes its haze");

        const render::SunOcclusionGrid canopy{{1000.0f, 1000.0f}, 500.0f, 64};
        render::ForestHazeSettings haze;
        haze.strength = 0.1f;
        haze.fade = 6.0f;
        render::FogMediaParameters none;
        none.froxels = {0.0f, 1.0f, 0.0f, 0.0f};
        auto media = none;
        render::ApplyForestHaze(media, haze, &canopy, {1200.0f, 50.0f, 1200.0f}, 80.0f);
        Check(media.Active() && media.forestHaze == glm::vec4(0.1f, 6.0f, 80.0f, 0.0f) &&
                  media.canopyGrid == glm::vec4(1000.0f, 1000.0f, 500.0f, 0.0f),
              "Inside the canopy layer the haze joins the media");
        Check(media.froxels.y == 0.0f && media.froxels.z == 80.0f, "The haze spans the whole volumetric distance");

        auto nearby = none;
        render::ApplyForestHaze(nearby, haze, &canopy, {950.0f, 50.0f, 1200.0f}, 80.0f);
        Check(nearby.Active(), "Within the volumetric distance of the layer's edge the haze draws");
        auto far = none;
        render::ApplyForestHaze(far, haze, &canopy, {800.0f, 50.0f, 1200.0f}, 80.0f);
        Check(!far.Active() && far.forestHaze == glm::vec4(0.0f), "Far from the layer there is no haze");

        auto off = none;
        render::ApplyForestHaze(off, {}, &canopy, {1200.0f, 50.0f, 1200.0f}, 80.0f);
        render::ApplyForestHaze(off, haze, nullptr, {1200.0f, 50.0f, 1200.0f}, 80.0f);
        Check(!off.Active(), "No haze without strength or a canopy layer");

        auto withVolumes = none;
        withVolumes.header.w = 1.0f;
        withVolumes.froxels = {0.0f, 20.0f, 140.0f, 0.0f};
        render::ApplyForestHaze(withVolumes, haze, &canopy, {1200.0f, 50.0f, 1200.0f}, 80.0f);
        Check(withVolumes.froxels.y == 0.0f && withVolumes.froxels.z == 140.0f, "The span keeps the volumes' farther reach");
    }
}

int main()
try
{
    HeightFogSettingsAndPacking();
    FogPrecedence();
    FogVolumeShapes();
    FogVolumeSelection();
    FogMediaPacking();
    FogMediaMotionTracking();
    ForestHaze();
    std::cout << "FogMediaTests passed\n";
    return 0;
}
catch (const std::exception &exception)
{
    std::cerr << "FogMediaTests failed: " << exception.what() << '\n';
    return 1;
}
