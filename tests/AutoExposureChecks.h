#pragma once
// Histogram auto exposure (AutoExposureHistogram.slang, AutoExposureEffect "Metering"). A grey scene with a bright
// emissive strip along its right edge: the average meter darkens the grey because of the strip; the histogram, set to
// ignore the brightest quarter, keeps the grey where a scene without the strip puts it. With nothing ignored, Centre
// Weight 1 counts the edge strip less than Centre Weight 0, so the grey comes out brighter.
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/RhiPostProcessAdapter.h"
#include "PlutoGE/render/postprocess/AutoExposureEffect.h"

#include <array>
#include <iostream>
#include <stdexcept>
#include <string>

template <class Reader>
void CheckAutoExposureHistogram(PlutoGE::render::BasicRenderer &renderer, Reader readTexture)
{
    using namespace PlutoGE::render;
    const auto require = [](bool condition, const std::string &message) {
        if (!condition) throw std::runtime_error(message);
    };
    const auto quad = [&](float left, float right) {
        const std::array<BasicVertex, 4> vertices{{{{{left, -1, .5f}}, {{0, 0, 1}}, {{0, 0}}},
                                                   {{{right, -1, .5f}}, {{0, 0, 1}}, {{1, 0}}},
                                                   {{{right, 1, .5f}}, {{0, 0, 1}}, {{1, 1}}},
                                                   {{{left, 1, .5f}}, {{0, 0, 1}}, {{0, 1}}}}};
        const std::array<std::uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
        return renderer.CreateMesh({vertices, indices});
    };
    // The strip covers the right fifth of the image.
    auto greyMesh = quad(-1.0f, 0.6f), stripMesh = quad(0.6f, 1.0f);
    std::array<BasicDraw, 2> draws{};
    draws[0].mesh = &greyMesh;
    draws[1].mesh = &stripMesh;
    for (auto &draw : draws)
    {
        draw.twoSided = true;
        draw.baseColor = {0.5f, 0.5f, 0.5f, 1.0f};
    }
    BasicLighting lighting;
    lighting.shadowsEnabled = false;
    lighting.directionalIntensity = 0.0f;
    lighting.ambientIntensity = 0.5f;

    const auto exposureEffect = [](AutoExposureMetering metering, float ignoreBright, float centreWeight) {
        AutoExposureSettings settings;
        settings.keyValue = 0.4f;
        settings.minExposure = 0.0001f;
        settings.maxExposure = 1000.0f;
        settings.adaptationSpeedUp = 1.0f;
        settings.adaptationSpeedDown = 1.0f;
        settings.metering = metering;
        settings.ignoreDarkPercent = 0.0f;
        settings.ignoreBrightPercent = ignoreBright;
        settings.centreWeight = centreWeight;
        const auto adapted = AdaptPostProcessEffect(AutoExposureEffect(settings));
        if (!adapted) throw std::runtime_error("Auto exposure did not adapt to a renderer effect");
        return *adapted;
    };
    // The grey's red channel left of centre, after two frames (the second adapts fully to the first's target).
    const auto grey = [&](const BasicPostProcessEffect &effect, bool strip) {
        draws[1].emission = strip ? glm::vec3(60.0f) : glm::vec3(0.0f);
        int value = 0;
        for (int frame = 0; frame < 2; ++frame)
        {
            renderer.Render(glm::mat4(1), lighting, draws, std::span(&effect, 1));
            const auto image = readTexture(renderer.GetColorTexture());
            const auto x = renderer.GetWidth() * 3 / 10, y = renderer.GetHeight() / 2;
            value = int(std::to_integer<unsigned char>(image[(std::size_t(y) * renderer.GetWidth() + x) * 4]));
        }
        return value;
    };
    const auto histogram = exposureEffect(AutoExposureMetering::Histogram, 25.0f, 0.0f);
    const int reference = grey(histogram, false);
    const int histogramStrip = grey(histogram, true);
    require(renderer.GetFrameStats().exposureHistograms > 0, "Histogram metering did not run");
    const int averageReference = grey(exposureEffect(AutoExposureMetering::Average, 0.0f, 0.0f), false);
    const int averageStrip = grey(exposureEffect(AutoExposureMetering::Average, 0.0f, 0.0f), true);
    const int evenStrip = grey(exposureEffect(AutoExposureMetering::Histogram, 0.0f, 0.0f), true);
    const int centredStrip = grey(exposureEffect(AutoExposureMetering::Histogram, 0.0f, 1.0f), true);
    std::cout << "Auto exposure: grey " << reference << ", with a bright strip: histogram " << histogramStrip
              << ", average " << averageReference << " -> " << averageStrip << ", histogram without clipping "
              << evenStrip << " (centre weight 0) / " << centredStrip << " (centre weight 1)\n";
    require(reference > 40 && reference < 230, "Auto exposure reference grey is out of range");
    require(averageStrip < averageReference * 3 / 4, "The average meter ignored a bright strip (the check sees nothing)");
    require(std::abs(histogramStrip - reference) <= reference / 10,
            "Histogram metering let the ignored brightest pixels change exposure");
    require(evenStrip < reference * 3 / 4, "Histogram metering without clipping ignored the bright strip");
    require(centredStrip > evenStrip + 4, "Centre Weight did not count the edge strip less");
}
