// The renderer's fog policy (docs/FOG.md), render-only: height fog settings and packing, and which fog a view draws
// when the scene and the camera both have one.
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/HeightFog.h"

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

int main()
try
{
    HeightFogSettingsAndPacking();
    FogPrecedence();
    std::cout << "FogMediaTests passed\n";
    return 0;
}
catch (const std::exception &exception)
{
    std::cerr << "FogMediaTests failed: " << exception.what() << '\n';
    return 1;
}
