// Transparent pipeline specialisation (engine/render/src/TranslucencyFeatures.h): which translucency paths a draw keeps,
// and the constants a pipeline receives for them. The rendering itself is covered by the transparency suites
// (GlassRenderingChecks.h draws refractive and plain blended panes on Vulkan and OpenGL).
#include "SurfaceFeatures.h"
#include "TranslucencyFeatures.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace
{
    using namespace PlutoGE::render;

    int failures = 0;

    void Check(bool condition, const char *message)
    {
        if (condition) return;
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    }

    bool HasConstant(const rhi::GraphicsPipelineDescriptor &descriptor, std::uint32_t id, std::uint32_t value)
    {
        return std::ranges::any_of(descriptor.specializationConstants,
                                   [&](const auto &constant) { return constant.id == id && constant.value == value; });
    }

    void CheckDrawFeatures()
    {
        BasicDraw blended;
        blended.alphaMode = 2;
        Check(DrawTranslucencyFeatures(blended) == 0, "Plain blended translucency must not keep the refraction path");

        BasicDraw glass;
        glass.alphaMode = 2;
        glass.surfaceType = GlassSurfaceType;
        Check(DrawTranslucencyFeatures(glass) & TranslucencyRefraction, "Glass must keep the refraction path");
    }

    void CheckAppliedConstants()
    {
        rhi::GraphicsPipelineDescriptor general;
        ApplyTranslucencyFeatures(general, AllTranslucencyFeatures);
        Check(general.specializationConstants.empty(), "Every feature present is the general shader: no constants");

        rhi::GraphicsPipelineDescriptor plain;
        ApplyTranslucencyFeatures(plain, 0);
        Check(plain.specializationConstants.size() == TranslucencyFeatureCount,
              "A narrowed pipeline sets every translucency constant");
        Check(HasConstant(plain, TranslucencyFeatureConstantIds[0], 0), "Plain translucency compiles refraction out");
    }

    void CheckConstantIdsAreDisjoint()
    {
        // Both feature sets specialise the same BasicLit module, so their ids must never collide.
        for (const auto translucencyId : TranslucencyFeatureConstantIds)
        {
            Check(std::ranges::find(SurfaceFeatureConstantIds, translucencyId) == SurfaceFeatureConstantIds.end(),
                  "Translucency constant ids must not reuse a surface feature id");
            for (const auto reserved : {SurfaceShadowMaskConstant, SurfaceDeferredLocalLightsConstant,
                                        SurfacePrepassedCoverageConstant, SurfaceDeferredCapturesConstant,
                                        SurfaceShadowMaskOnlyConstant})
                Check(translucencyId != reserved, "Translucency constant ids must not reuse a surface constant id");
        }
    }
}

int main()
{
    CheckDrawFeatures();
    CheckAppliedConstants();
    CheckConstantIdsAreDisjoint();
    if (failures == 0) std::cout << "Translucency feature tests passed\n";
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
