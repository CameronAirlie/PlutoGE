#pragma once

#include "PlutoGE/render/BasicRenderer.h"
#include <array>
#include <algorithm>
#include <stdexcept>
#include <string>
#include <iostream>
#include <glm/gtc/matrix_transform.hpp>

// Magnify a deliberately coarse shadow map. A nearest-comparison 3x3 PCF
// can produce only ten levels; interpolated coverage must preserve a smooth
// edge even without temporal AA or a screen-space blur.
template <class ReadPixels>
void CheckShadowFiltering(PlutoGE::render::BasicRenderer &renderer, ReadPixels readPixels)
{
    using namespace PlutoGE::render;
    const auto width = renderer.GetWidth();
    const auto height = renderer.GetHeight();
    if (!renderer.Resize(256, 256))
        throw std::runtime_error("Shadow filter test resize failed");
    constexpr std::array<BasicVertex, 4> vertices = {{
        {{{-.9f,-.9f,0}}, {{0,0,1}}, {{0,0}}},
        {{{ .9f,-.9f,0}}, {{0,0,1}}, {{1,0}}},
        {{{ .9f, .9f,0}}, {{0,0,1}}, {{1,1}}},
        {{{-.9f, .9f,0}}, {{0,0,1}}, {{0,1}}}
    }};
    constexpr std::array<std::uint32_t, 6> indices{0,1,2,0,2,3};
    auto mesh = renderer.CreateMesh({vertices, indices});
    BasicDraw receiver;
    receiver.mesh = &mesh;
    receiver.twoSided = true;
    receiver.model[3].z = .8f;
    BasicDraw caster = receiver;
    caster.model = glm::translate(glm::mat4(1), glm::vec3(-.45f, 0, .2f)) *
                   glm::rotate(glm::mat4(1), .25f, glm::vec3(0,0,1)) *
                   glm::scale(glm::mat4(1), glm::vec3(.5f, 2, 1));
    BasicLighting lighting;
    lighting.shadowMethod = ShadowMethod::Cascaded; // Exercise legacy filtering before switching to VSM.
    lighting.shadowsEnabled = true;
    lighting.shadowCascadeCount = 1;
    lighting.shadowResolution = 256;
    lighting.shadowFilterEnabled = false;
    lighting.shadowSoftness = 1;
    lighting.shadowMatrices[0] = glm::scale(glm::mat4(1), glm::vec3(.1f,.1f,1));
    lighting.directionalDirection = {0,0,-1};
    renderer.Render(glm::mat4(1), lighting, std::span(&receiver, 1), {},
                    std::span(&caster, 1), PostProcessDebugView::DirectionalShadowMaskFiltered);
    const auto pixels = readPixels(renderer.GetColorTexture());
    if (pixels.size() != 256 * 256 * 4)
        throw std::runtime_error("Shadow filter readback size mismatch");
    std::array<bool, 256> levels{};
    // Ignore the receiver boundary and background.
    for (int y = 32; y < 224; ++y)
        for (int x = 32; x < 224; ++x)
            levels[static_cast<unsigned char>(pixels[(y * 256 + x) * 4])] = true;
    const auto intermediateLevels = std::count(levels.begin() + 1, levels.end() - 1, true);
    // The scene's screen-space blur radius must not change the RHI shadow
    // footprint. It previously overrode softness and spread taps four texels
    // apart even with shadow softness set to one.
    lighting.shadowFilterEnabled = true;
    lighting.shadowFilterRadius = 4;
    renderer.Render(glm::mat4(1), lighting, std::span(&receiver, 1), {},
                    std::span(&caster, 1), PostProcessDebugView::DirectionalShadowMaskFiltered);
    const auto filteredPixels = readPixels(renderer.GetColorTexture());
    if (filteredPixels != pixels)
    {
        std::size_t changed = 0;
        int maximum = 0;
        for (std::size_t i = 0; i < pixels.size(); ++i)
        {
            const int delta = std::abs(int(filteredPixels[i]) - int(pixels[i]));
            changed += delta != 0;
            maximum = std::max(maximum, delta);
        }
        std::cout << "Coverage draws: " << renderer.GetFrameStats().geometryDepthDraws << "\n";
        std::cout << "Shadow filter changed channels: " << changed << ", max delta " << maximum << '\n';
        throw std::runtime_error("Screen-space filter radius changed shadow-map coverage");
    }
    lighting.shadowFilterEnabled = false;

    // Keep the scalar implementation as an independent GPU reference for the
    // gather path. Exercise fractional footprints, slopes and map borders,
    // including all supported softness values on both graphics backends.
    const auto originalReceiverModel = receiver.model;
    const auto originalShadowMatrix = lighting.shadowMatrices[0];
    for (float softness : {0.0f, 0.5f, 1.0f, 2.0f, 4.0f})
        for (bool border : {false, true})
        {
            lighting.shadowSoftness = softness;
            lighting.shadowMatrices[0] = glm::scale(glm::mat4(1),
                glm::vec3(border ? 1.2f : .1f, border ? 1.2f : .1f, 1));
            receiver.model = originalReceiverModel * glm::rotate(glm::mat4(1), .12f, glm::vec3(0,1,0));
            lighting.geometryDiagnosticMode = GeometryDiagnosticMode::None;
            renderer.Render(glm::mat4(1), lighting, std::span(&receiver, 1), {},
                            std::span(&caster, 1), PostProcessDebugView::DirectionalShadowMaskFiltered);
            const auto gathered = readPixels(renderer.GetColorTexture());
            lighting.geometryDiagnosticMode = GeometryDiagnosticMode::ReferenceDirectionalShadows;
            renderer.Render(glm::mat4(1), lighting, std::span(&receiver, 1), {},
                            std::span(&caster, 1), PostProcessDebugView::DirectionalShadowMaskFiltered);
            const auto scalar = readPixels(renderer.GetColorTexture());
            if (gathered.size() != pixels.size() || scalar.size() != pixels.size())
                throw std::runtime_error("Shadow gather reference readback size mismatch");
            for (std::size_t i = 0; i < scalar.size(); ++i)
                if (std::abs(int(gathered[i]) - int(scalar[i])) > 1)
                    throw std::runtime_error("Gather shadow filtering differs from scalar reference");
        }
    receiver.model = originalReceiverModel;
    lighting.shadowMatrices[0] = originalShadowMatrix;
    lighting.geometryDiagnosticMode = GeometryDiagnosticMode::None;

    // A straight, magnified edge exposes plateaus hidden by counting unique
    // levels across a diagonal. Sparse bilinear taps at radius two create
    // several-pixel constant bands at intermediate visibility.
    caster.model = glm::translate(glm::mat4(1), glm::vec3(-.45f, 0, .2f)) *
                   glm::scale(glm::mat4(1), glm::vec3(.5f, 2, 1));
    lighting.shadowSoftness = 2;
    renderer.Render(glm::mat4(1), lighting, std::span(&receiver, 1), {},
                    std::span(&caster, 1), PostProcessDebugView::DirectionalShadowMaskFiltered);
    const auto edge = readPixels(renderer.GetColorTexture());
    if (edge.size() != 256 * 256 * 4)
        throw std::runtime_error("Shadow edge readback size mismatch");
    int longestPlateau = 0;
    int plateau = 0;
    int previous = -1;
    for (int x = 32; x < 224; ++x)
    {
        const int value = static_cast<unsigned char>(edge[(128 * 256 + x) * 4]);
        plateau = value > 20 && value < 235 && value == previous ? plateau + 1 : 1;
        longestPlateau = std::max(longestPlateau, plateau);
        previous = value;
    }
    std::cout << "Shadow edge: longest intermediate plateau " << longestPlateau << " pixels\n";
    if (longestPlateau > 2)
        throw std::runtime_error("Shadow filtering contains sparse-sample coverage plateaus");
    // GPU VSM uses light direction to construct world-stable clipmaps. The
    // synthetic cascade above supplies its matrix explicitly; match that
    // matrix's +Z shadow direction for the virtual path.
    lighting.directionalDirection = {0, 0, 1};
    lighting.shadowMethod = ShadowMethod::Virtual;
    caster.shadowBoundsCenter = glm::vec3(caster.model[3]);
    caster.shadowBoundsRadius = 2.0f;
    const auto renderVirtual = [&]
    {
        renderer.Render(glm::mat4(1), lighting, std::span(&receiver, 1), {},
                        std::span(&caster, 1), PostProcessDebugView::DirectionalShadowMaskFiltered);
        const auto &frame = renderer.GetFrameStats();
        if (frame.virtualShadowsActive && (frame.shadowCascadeTargets != 0 || frame.shadowCascadeUpdates != 0 ||
            frame.shadowCascadeCacheHits != 0 || frame.shadowObjectUploads != 0 || frame.shadowInstances != 0))
            throw std::runtime_error("VSM performed or retained cascade work");
        return readPixels(renderer.GetColorTexture());
    };
    for (int frame = 0; frame < 8; ++frame) renderVirtual();
    const auto virtualPixels = renderVirtual();
    auto virtualStats = renderer.GetFrameStats().virtualShadows;
    if (!renderer.GetFrameStats().virtualShadowsActive || !virtualStats.gpuCountersAvailable ||
        virtualStats.requested == 0 || virtualStats.cacheHits == 0 || virtualStats.dirty != 0)
        throw std::runtime_error("GPU virtual shadows did not allocate and retain visible pages (active " +
            std::to_string(renderer.GetFrameStats().virtualShadowsActive) + ", counters " +
            std::to_string(virtualStats.gpuCountersAvailable) + ", requested " + std::to_string(virtualStats.requested) +
            ", cache hits " + std::to_string(virtualStats.cacheHits) + ", dirty " + std::to_string(virtualStats.dirty) + ")");
    for (int y = 32; y < 224; ++y)
        if (static_cast<unsigned char>(virtualPixels[(y * 256 + 64) * 4]) > 10 ||
            static_cast<unsigned char>(virtualPixels[(y * 256 + 192) * 4]) < 245)
            throw std::runtime_error("GPU virtual shadow page boundaries lost coverage");
    if (renderVirtual() != virtualPixels)
        throw std::runtime_error("GPU virtual shadow static cache changed pixels");
    for (int frame = 0; frame < 16 && !renderer.GetFrameStats().virtualShadows.reusedFrame; ++frame) renderVirtual();
    const auto idleStats = renderer.GetFrameStats().virtualShadows;
    if (!idleStats.reusedFrame || idleStats.receiverDraws != 0 || idleStats.submittedIndirectCommands != 0)
        throw std::runtime_error("Unchanged clean VSM frame still recorded shadow draws");
    auto instanceModels = std::make_shared<std::vector<glm::mat4>>(65, caster.model);
    caster.instanceModels = instanceModels;
    for (int frame = 0; frame < 8; ++frame) renderVirtual();
    if (renderVirtual() != virtualPixels)
        throw std::runtime_error("Mixed rigid/64-instance shadow chunks changed coverage");
    instanceModels->back()[3].x += .4f;
    if (renderVirtual() == virtualPixels || renderer.GetFrameStats().virtualShadows.reusedFrame)
        throw std::runtime_error("Last instance edit reused stale shadow inputs");
    caster.instanceModels.reset();
    for (int frame = 0; frame < 8; ++frame) renderVirtual();
    // Moving the clipmap window by one page changes local addresses while
    // preserving the depth identity of still-visible absolute world pages.
    lighting.cameraPosition.x += VirtualShadowMaps::BuildClipmaps(lighting).metrics[1].z;
    for (int frame = 0; frame < 5; ++frame) renderVirtual();
    if (renderer.GetFrameStats().virtualShadows.cacheHits == 0)
        throw std::runtime_error("Clipmap scrolling discarded all world-stable cached pages");
    caster.model[3].x += 0.4f;
    caster.shadowBoundsCenter = glm::vec3(caster.model[3]);
    if (renderVirtual() == virtualPixels)
        throw std::runtime_error("GPU caster movement did not invalidate old/new pages");
    caster.castsShadow = false;
    auto removed = renderVirtual();
    if (static_cast<unsigned char>(removed[(128 * 256 + 64) * 4]) < 245)
        throw std::runtime_error("GPU removed caster retained stale depth");
    caster.castsShadow = true;
    caster.alphaMode = 1; caster.baseColor.a = 0;
    removed = renderVirtual();
    if (static_cast<unsigned char>(removed[(128 * 256 + 64) * 4]) < 245)
        throw std::runtime_error("GPU alpha mask did not discard transparent texels");
    caster.alphaMode = 0; caster.baseColor.a = 1;
    caster.model[3].x -= 0.4f;
    caster.shadowBoundsCenter = glm::vec3(caster.model[3]);
    lighting.virtualShadowPageBudget = 1;
    lighting.virtualShadowTriangleBudget = 1; // A two-triangle caster cannot fit.
    lighting.directionalDirection = {0.02f, 0, 1};
    for (int frame = 0; frame < 6; ++frame) renderVirtual();
    virtualStats = renderer.GetFrameStats().virtualShadows;
    if (virtualStats.updated > 1 || virtualStats.submittedTriangles > 1 || virtualStats.deferred == 0)
        throw std::runtime_error("GPU virtual shadow update budgets were exceeded or did not defer work");
    const auto fallbackPixels = renderVirtual();
    if (static_cast<unsigned char>(fallbackPixels[(128 * 256 + 64) * 4]) < 245)
        throw std::runtime_error("Budget-deferred VSM pages sampled stale or conventional shadow depth");
    lighting.shadowMethod = ShadowMethod::Cascaded;
    lighting.directionalDirection = {0, 0, -1};
    if (renderVirtual() != edge || renderer.GetFrameStats().virtualShadowsActive)
        throw std::runtime_error("Switching to cascades changed their original output");
    lighting.shadowMethod = ShadowMethod::Virtual;
    lighting.directionalDirection = {0, 0, 1};
    lighting.virtualShadowPageBudget = 64; lighting.virtualShadowTriangleBudget = 1000000;
    for (int frame = 0; frame < 6; ++frame) renderVirtual();
    lighting.shadowsEnabled = false;
    renderVirtual();
    if (renderer.GetFrameStats().virtualShadowsActive)
        throw std::runtime_error("Disabled shadows retained the GPU virtual path");
    std::cout << "GPU virtual shadows: depth requests, residency, scrolling, invalidation, masks, budgets and switching passed\n";
    // Spotlights must illuminate and allocate VSM pages without a directional light.
    lighting = BasicLighting{};
    lighting.shadowsEnabled = false;
    lighting.directionalIntensity = 0;
    lighting.ambientIntensity = 0;
    lighting.cameraPosition = {0,0,2};
    receiver.model = glm::translate(glm::mat4(1), glm::vec3(0,0,.2f));
    receiver.roughness = 1;
    caster = receiver;
    caster.model[3].z = .7f;
    const auto spotFrame = [&]() {
        renderer.Render(glm::mat4(1), lighting, {&receiver,1}, {}, {&caster,1});
        const auto image = readPixels(renderer.GetColorTexture());
        return static_cast<unsigned char>(image[(128 * 256 + 128) * 4]);
    };
    const int dark = spotFrame();
    lighting.spotLights = {{{{0,0,1.2f}, 4, {1,0,0}, 2, false}, {0,0,-1}}};
    const int lit = spotFrame();
    if (lit < dark + 40) throw std::runtime_error("Spotlight did not illuminate receiver");
    lighting.spotLights[0].light.position.x = .35f;
    lighting.spotLights[0].cone = {8, 10};
    if (spotFrame() > dark + 3) throw std::runtime_error("Narrowing the spotlight angle did not shrink its cone");
    lighting.spotLights[0].cone = {60, 80};
    if (spotFrame() < dark + 40) throw std::runtime_error("Widening the spotlight angle did not expand its cone");
    lighting.spotLights[0].cone = {};
    lighting.spotLights[0].light.position.x = 0;
    lighting.spotLights[0].direction = {1,0,0};
    if (spotFrame() > dark + 3) throw std::runtime_error("Spotlight illuminated outside its cone");
    lighting.spotLights[0].direction = {0,0,-1};
    lighting.spotLights[0].light.castsShadows = true;
    for (int frame = 0; frame < 8; ++frame) spotFrame();
    const int shadow = spotFrame();
    if (!renderer.GetFrameStats().virtualShadowsActive || shadow > lit - 30)
        throw std::runtime_error("Spotlight VSM did not shadow without directional shadows");
    for (const auto resolution : {512u, 1024u, 2048u})
    {
        lighting.virtualShadowSpotResolution = resolution;
        for (int frame = 0; frame < 12; ++frame) spotFrame();
        const auto stats = renderer.GetFrameStats().virtualShadows;
        if (spotFrame() > dark + 3 || stats.localFineRequested == 0 || stats.directionalFineRequested != 0 || stats.coarseRequested != 4)
            throw std::runtime_error("Spotlight resolution tier lost fine requests, coarse reservation, or shadow coverage");
    }
    lighting.spotLights[0].light.position.x = .6f;
    lighting.spotLights[0].cone = {80, 90};
    for (int frame = 0; frame < 8; ++frame) spotFrame();
    if (spotFrame() > dark + 3) throw std::runtime_error("VSM projection did not expand with spotlight angle");
    lighting.spotLights[0].light.castsShadows = false;
    if (spotFrame() < dark + 40) throw std::runtime_error("Wide spotlight did not illuminate the expanded shadow test region");
    lighting.spotLights[0].light.castsShadows = true;
    lighting.spotLights[0].light.position.x = 0;
    lighting.spotLights[0].cone = {};
    caster.model[3].x = 3;
    for (int frame = 0; frame < 8; ++frame) spotFrame();
    if (spotFrame() < lit - 3) throw std::runtime_error("Spotlight VSM retained a moved caster");
    caster.model[3].x = 0;
    for (int frame = 0; frame < 8; ++frame) spotFrame();
    if (spotFrame() > lit - 30) throw std::runtime_error("Spotlight VSM failed to restore a caster");
    lighting.spotLights[0].light.castsShadows = false;
    if (spotFrame() < lit - 3 || renderer.GetFrameStats().virtualShadowsActive)
        throw std::runtime_error("Disabling spotlight shadows retained stale occlusion");
    lighting.spotLights[0].light.castsShadows = true;
    caster = receiver;
    for (int frame = 0; frame < 8; ++frame) spotFrame();
    if (spotFrame() < lit - 3) throw std::runtime_error("Spotlight VSM self-shadow acne");
    caster.model[3].z = .7f;
    caster.alphaMode = 1;
    caster.baseColor.a = 0;
    for (int frame = 0; frame < 8; ++frame) spotFrame();
    if (spotFrame() < lit - 3) throw std::runtime_error("Spotlight VSM ignored alpha mask");
    caster.alphaMode = 0;
    caster.baseColor.a = 1;
    lighting.spotLights[0].light.intensity = .5f;
    lighting.spotLights.resize(4, lighting.spotLights[0]);
    for (const auto method : {ShadowMethod::Virtual, ShadowMethod::Cascaded})
    {
        lighting.shadowsEnabled = true;
        lighting.shadowMethod = method;
        for (int frame = 0; frame < 16; ++frame) spotFrame();
        if (spotFrame() > lit - 30 || !renderer.GetFrameStats().virtualShadowsActive)
            throw std::runtime_error("Four spotlight VSMs failed alongside directional shadows");
    }
    std::cout << "Spotlight lighting, cone, VSM shadows, caster motion and disabling passed\n";
    // Compare tilted, self-casting receivers against their unshadowed image.
    // Off-axis lights and wide cones expose PCF slope errors hidden by the
    // perpendicular, single-pixel case above.
    lighting.shadowsEnabled = false;
    lighting.spotLights.resize(1);
    lighting.spotLights[0].cone = {100, 120};
    lighting.spotLights[0].light.intensity = 10;
    const auto surfaceFrame = [&]() {
        renderer.Render(glm::mat4(1), lighting, {&receiver,1}, {}, {&caster,1});
        return readPixels(renderer.GetColorTexture());
    };
    for (float tilt : {-30.f, 0.f, 30.f})
        for (float side : {-1.f, 1.f})
        {
            receiver.model = glm::translate(glm::mat4(1), glm::vec3(0,0,.2f)) *
                glm::rotate(glm::mat4(1), glm::radians(tilt), glm::vec3(0,1,0));
            caster = receiver;
            auto &spot = lighting.spotLights[0];
            spot.light.position = {side * 1.4f, 0, 1.4f};
            spot.direction = glm::normalize(glm::vec3(0,0,.2f) - spot.light.position);
            spot.light.castsShadows = false;
            const auto reference = surfaceFrame();
            spot.light.castsShadows = true;
            for (int frame = 0; frame < 8; ++frame) surfaceFrame();
            const auto shadowed = surfaceFrame();
            int checked = 0, acne = 0;
            for (int y = 80; y < 176; ++y) for (int x = 80; x < 176; ++x)
            {
                const auto index = (y * 256 + x) * 4;
                const int expected = static_cast<unsigned char>(reference[index]);
                if (expected < 12) continue;
                ++checked;
                if (static_cast<unsigned char>(shadowed[index]) < expected - 3) ++acne;
            }
            std::cout << "Spot receiver tilt=" << tilt << ", side=" << side << ", acne=" << acne << "/" << checked << '\n';
            if (checked < 100 || acne > checked / 100)
                throw std::runtime_error("Sloped spotlight receiver has self-shadow acne");
            // A nearby parallel blocker must still cast a contact shadow.
            caster.model[3] += glm::vec4(glm::mat3(receiver.model) * glm::vec3(0,0,.01f), 0);
            for (int frame = 0; frame < 8; ++frame) surfaceFrame();
            const auto blocked = surfaceFrame();
            const auto center = (128 * 256 + 128) * 4;
            if (static_cast<unsigned char>(blocked[center]) > static_cast<unsigned char>(reference[center]) / 2)
                throw std::runtime_error("Spotlight bias detached a nearby blocker shadow");
        }
    // Spots past the virtual shadow maps' PLUTO_VSM_SPOT_COUNT take a face in the local shadow atlas
    // (LocalShadowConfig.h): four decoy spots out of reach hold the virtual shadow maps, and the fifth must still shadow
    // its receiver, without acne on tilted self-casting receivers.
    {
        BasicLighting::SpotLight decoy{{{6, 6, 6}, 4, {1, 0, 0}, 2, true}, {1, 0, 0}};
        lighting.spotLights.assign(4, decoy);
        lighting.spotLights.push_back({{{0, 0, 1.2f}, 4, {1, 0, 0}, 2, false}, {0, 0, -1}});
        receiver.model = glm::translate(glm::mat4(1), glm::vec3(0, 0, .2f));
        caster = receiver;
        caster.model[3].z = .7f;
        const int unshadowed = spotFrame();
        lighting.spotLights[4].light.castsShadows = true;
        for (int frame = 0; frame < 8; ++frame) spotFrame();
        const int shadowed = spotFrame();
        if (renderer.GetFrameStats().localShadowMaps != 1 || renderer.GetFrameStats().droppedLocalShadows != 0)
            throw std::runtime_error("The fifth shadowed spot did not take a local shadow atlas face");
        if (unshadowed < dark + 40 || shadowed > unshadowed - 30)
            throw std::runtime_error("An atlas-shadowed spot did not shadow its receiver (unshadowed " +
                                     std::to_string(unshadowed) + ", shadowed " + std::to_string(shadowed) + ")");
        caster.model[3].x = 3;
        for (int frame = 0; frame < 4; ++frame) spotFrame();
        if (spotFrame() < unshadowed - 3) throw std::runtime_error("An atlas spot shadow kept a moved caster");
        // An off-centre caster and an off-axis spot: the atlas face must land its shadow where the spot's virtual shadow
        // map does (a mirrored projection would move it).
        {
            caster.model = glm::translate(glm::mat4(1), glm::vec3(.35f, .5f, .7f)) * glm::scale(glm::mat4(1), glm::vec3(.4f));
            auto offAxis = lighting.spotLights[4];
            offAxis.light.position = {.3f, -.4f, 1.6f};
            offAxis.direction = glm::normalize(glm::vec3(0, 0, .2f) - offAxis.light.position);
            offAxis.cone = {60, 70};
            const auto atlasSpots = lighting.spotLights;
            lighting.spotLights[4] = offAxis;
            for (int frame = 0; frame < 4; ++frame) surfaceFrame();
            const auto atlasImage = surfaceFrame();
            lighting.spotLights = {offAxis};
            for (int frame = 0; frame < 12; ++frame) surfaceFrame();
            const auto virtualImage = surfaceFrame();
            int differing = 0;
            for (std::size_t index = 0; index < atlasImage.size(); index += 4)
            {
                const int a = static_cast<unsigned char>(atlasImage[index]), v = static_cast<unsigned char>(virtualImage[index]);
                differing += std::abs(a - v) > 40 ? 1 : 0;
            }
            lighting.spotLights[0].light.castsShadows = false;
            const auto unshadowedImage = surfaceFrame();
            lighting.spotLights[0].light.castsShadows = true;
            int shadowCoverage = 0;
            for (std::size_t index = 0; index < atlasImage.size(); index += 4)
                shadowCoverage += static_cast<unsigned char>(unshadowedImage[index]) >
                                  static_cast<unsigned char>(virtualImage[index]) + 40 ? 1 : 0;
            std::cout << "Atlas spot shadow vs virtual: " << differing << " pixels differ, shadow covers "
                      << shadowCoverage << " pixels\n";
            if (shadowCoverage < 500)
                throw std::runtime_error("The off-centre spot shadow fixture casts too small a shadow to compare");
            if (differing > 256 * 256 / 50)
                throw std::runtime_error("The atlas spot shadow landed away from the virtual one (" + std::to_string(differing) + " pixels)");
            lighting.spotLights = atlasSpots;
            caster = receiver;
            caster.model[3].z = .7f;
        }
        auto &spot = lighting.spotLights[4];
        spot.cone = {100, 120};
        spot.light.intensity = 10;
        for (float tilt : {-30.f, 0.f, 30.f})
            for (float side : {-1.f, 1.f})
            {
                receiver.model = glm::translate(glm::mat4(1), glm::vec3(0, 0, .2f)) *
                    glm::rotate(glm::mat4(1), glm::radians(tilt), glm::vec3(0, 1, 0));
                caster = receiver;
                spot.light.position = {side * 1.4f, 0, 1.4f};
                spot.direction = glm::normalize(glm::vec3(0, 0, .2f) - spot.light.position);
                spot.light.castsShadows = false;
                const auto reference = surfaceFrame();
                spot.light.castsShadows = true;
                for (int frame = 0; frame < 4; ++frame) surfaceFrame();
                const auto selfShadowed = surfaceFrame();
                int checked = 0, acne = 0;
                for (int y = 80; y < 176; ++y) for (int x = 80; x < 176; ++x)
                {
                    const auto index = (y * 256 + x) * 4;
                    const int expected = static_cast<unsigned char>(reference[index]);
                    if (expected < 12) continue;
                    ++checked;
                    if (static_cast<unsigned char>(selfShadowed[index]) < expected - 3) ++acne;
                }
                std::cout << "Atlas spot receiver tilt=" << tilt << ", side=" << side << ", acne=" << acne << "/" << checked << '\n';
                if (checked < 100 || acne > checked / 100)
                    throw std::runtime_error("Atlas-shadowed spot receiver has self-shadow acne");
            }
        lighting.spotLights.resize(1);
        lighting.spotLights[0] = {{{0, 0, 1.2f}, 4, {1, 0, 0}, 10, true}, {0, 0, -1}};
        lighting.spotLights[0].cone = {100, 120};
    }
    // Point-only lighting must cache independently of directional/VSM state.
    lighting = BasicLighting{};
    lighting.shadowsEnabled = false;
    lighting.ambientIntensity = lighting.directionalIntensity = 0;
    lighting.cameraPosition = {0, 0, 2};
    lighting.pointLights.push_back({{0, 0, 1.2f}, 4, {1, 0, 0}, 4, true});
    receiver = BasicDraw{};
    receiver.mesh = &mesh;
    caster = receiver;
    receiver.model = glm::translate(glm::mat4(1), glm::vec3(0, 0, .2f));
    caster.model = glm::translate(glm::mat4(1), glm::vec3(0, 0, .7f));
    const auto pointFrame = [&] {
        renderer.Render(glm::mat4(1), lighting, std::span(&receiver, 1), {}, std::span(&caster, 1));
        return readPixels(renderer.GetColorTexture());
    };
    const auto pointPixels = pointFrame();
    if (renderer.GetFrameStats().pointShadowAtlasUpdates != 1 || !renderer.GetFrameStats().pointShadowDraws)
        throw std::runtime_error("Point shadow atlas did not initialize");
    if (pointFrame() != pointPixels || renderer.GetFrameStats().pointShadowAtlasCacheHits != 1 ||
        renderer.GetFrameStats().pointShadowDraws != 0)
        throw std::runtime_error("Stationary point shadow atlas was not reused exactly");
    caster.model[3].x += 2.0f;
    const auto movedPixels = pointFrame();
    if (renderer.GetFrameStats().pointShadowAtlasUpdates != 1)
        throw std::runtime_error("Point shadow caster movement was not invalidated");
    if (movedPixels == pointPixels)
    {
        std::cout << "Point movement diagnostic: center=" << int(pointPixels[(128 * 256 + 128) * 4])
                  << ", draws=" << renderer.GetFrameStats().pointShadowDraws << std::endl;
        throw std::runtime_error("Point shadow movement did not change the receiver image");
    }
    lighting.pointLights[0].position.x += .3f;
    pointFrame();
    if (renderer.GetFrameStats().pointShadowAtlasUpdates != 1)
        throw std::runtime_error("Point shadow light movement was not invalidated");
    auto deformed = vertices;
    deformed[0].position[0] += .1f;
    renderer.UpdateMeshVertices(mesh, deformed);
    pointFrame();
    if (renderer.GetFrameStats().pointShadowAtlasUpdates != 1)
        throw std::runtime_error("Point shadow mesh revision was not invalidated");
    caster.alphaMode = 1;
    caster.alphaCutoff = .4f;
    pointFrame();
    caster.alphaCutoff = .7f;
    pointFrame();
    if (renderer.GetFrameStats().pointShadowAtlasUpdates != 1)
        throw std::runtime_error("Point shadow alpha material edit was not invalidated");
    // Opaque graphs can displace vertices too; their material/view inputs
    // belong in the point cache key, not only those of alpha-masked graphs.
    caster.alphaMode = 0;
    auto pointGraph = std::make_shared<ShaderGraphProgram>();
    pointGraph->usesViewDirection = true;
    caster.shaderGraphProgram = pointGraph;
    pointFrame();
    caster.roughness = .13f;
    pointFrame();
    if (renderer.GetFrameStats().pointShadowAtlasUpdates != 1)
        throw std::runtime_error("Opaque point-shadow graph material edit was not invalidated");
    lighting.cameraPosition.x += .1f;
    pointFrame();
    if (renderer.GetFrameStats().pointShadowAtlasUpdates != 1)
        throw std::runtime_error("View-dependent point-shadow graph was not invalidated");
    caster.castsShadow = false;
    pointFrame();
    if (renderer.GetFrameStats().pointShadowAtlasUpdates != 1 || renderer.GetFrameStats().pointShadowDraws != 0)
        throw std::runtime_error("Removed point caster left stale atlas contents");
    pointFrame();
    if (renderer.GetFrameStats().pointShadowAtlasCacheHits != 1)
        throw std::runtime_error("Empty point atlas was not cached");
    // Face resolution (BasicLighting::pointShadowResolution, capped by GraphicsQuality::pointShadowResolution): a
    // change rebuilds the atlas at the new size, the shadow still falls, and returning to 512 restores the image.
    {
        const auto red = [](const auto &pixels)
        {
            std::uint64_t sum = 0;
            for (std::size_t i = 0; i < pixels.size(); i += 4) sum += static_cast<std::uint8_t>(pixels[i]);
            return sum;
        };
        // Back to the opening layout, the caster between the light and the receiver.
        caster.model = glm::translate(glm::mat4(1), glm::vec3(0, 0, .7f));
        caster.alphaMode = 0;
        caster.shaderGraphProgram = nullptr;
        lighting.pointLights[0].position = {0, 0, 1.2f};
        const auto unshadowed = red(pointFrame());
        caster.castsShadow = true;
        const auto fullResolution = pointFrame();
        lighting.pointShadowResolution = 256;
        const auto reduced = pointFrame();
        if (renderer.GetFrameStats().pointShadowAtlasUpdates != 1 || !renderer.GetFrameStats().pointShadowDraws)
            throw std::runtime_error("A point shadow resolution change did not rebuild the atlas (updates " +
                                     std::to_string(renderer.GetFrameStats().pointShadowAtlasUpdates) + ", draws " +
                                     std::to_string(renderer.GetFrameStats().pointShadowDraws) + ", static faces " +
                                     std::to_string(renderer.GetFrameStats().pointShadowStaticFaceUpdates) + ")");
        if (red(reduced) >= unshadowed || red(fullResolution) >= unshadowed)
            throw std::runtime_error("Point shadows at 256 texels per face did not darken the receiver (unshadowed " +
                                     std::to_string(unshadowed) + ", 512 " + std::to_string(red(fullResolution)) +
                                     ", 256 " + std::to_string(red(reduced)) + ")");
        lighting.pointShadowResolution = 512;
        if (pointFrame() != fullResolution)
            throw std::runtime_error("Returning to 512 texels per face did not restore the point shadow image");
        // Eight shadowed points share the local shadow atlas: the least important (listed last) gets half-size faces
        // and still shadows; past the quality limit it goes without, and is counted.
        const auto testLight = lighting.pointLights[0];
        lighting.pointLights.clear();
        for (int decoy = 0; decoy < 7; ++decoy)
            lighting.pointLights.push_back({{20.0f + 3.0f * float(decoy), 20, 20}, 4, {1, 0, 0}, 4, true});
        lighting.pointLights.push_back(testLight);
        caster.castsShadow = false;
        const auto manyUnshadowed = red(pointFrame());
        caster.castsShadow = true;
        const auto manyShadowed = red(pointFrame());
        if (renderer.GetFrameStats().localShadowMaps != 8 || renderer.GetFrameStats().droppedLocalShadows != 0)
            throw std::runtime_error("Eight shadowed point lights did not all take atlas cubes (" +
                                     std::to_string(renderer.GetFrameStats().localShadowMaps) + ")");
        if (manyShadowed >= manyUnshadowed)
            throw std::runtime_error("A half-size atlas point cube did not darken the receiver");
        lighting.localShadowMapLimit = 7;
        if (red(pointFrame()) != manyUnshadowed || renderer.GetFrameStats().droppedLocalShadows != 1)
            throw std::runtime_error("The point light past the local shadow limit kept its shadow or went uncounted");
        lighting.localShadowMapLimit = BasicLighting{}.localShadowMapLimit;
        lighting.pointLights = {testLight};
        std::cout << "Local shadow atlas: eight point cubes (half-size shadow " << manyShadowed << " of " << manyUnshadowed
                  << "), limit reported\n";
    }
    // Update one cube face while retaining an independently populated opposite
    // face. Compare both retained and updated content with a full refresh.
    lighting = BasicLighting{};
    lighting.ambientIntensity = lighting.directionalIntensity = 0;
    lighting.cameraPosition = {0, 0, 4};
    lighting.pointLights.push_back({{0, 0, 4}, 20, {1, 1, 1}, 16, true});
    receiver = BasicDraw{}; receiver.mesh = &mesh;
    receiver.twoSided = true; // This fixture observes both sides of the receiver.
    receiver.model[3].z = .2f;
    std::array<BasicDraw, 2> faceCasters{receiver, receiver};
    faceCasters[0].model[3].z = .7f; faceCasters[1].model[3].z = 7.3f;
    for (auto &draw : faceCasters)
    {
        draw.shadowBoundsCenter = glm::vec3(draw.model[3]);
        draw.shadowBoundsRadius = 1.3f;
    }
    const auto faceFrame = [&](glm::mat4 projection = glm::mat4(1)) {
        renderer.Render(projection, lighting, std::span(&receiver, 1), {}, faceCasters);
        return readPixels(renderer.GetColorTexture());
    };
    faceFrame(); faceFrame();
    std::swap(faceCasters[0], faceCasters[1]);
    faceFrame();
    if (renderer.GetFrameStats().pointShadowFaceUpdates != 0)
        throw std::runtime_error("Reordering point-shadow packets invalidated cached faces");
    std::swap(faceCasters[0], faceCasters[1]);
    faceCasters[0].model[3].x += .2f;
    faceCasters[0].shadowBoundsCenter.x += .2f;
    const auto partial = faceFrame();
    if (renderer.GetFrameStats().pointShadowFaceUpdates != 1 || renderer.GetFrameStats().pointShadowFaceHits != 5 ||
        renderer.GetFrameStats().pointShadowObjectUploads != 1 || renderer.GetFrameStats().pointShadowMaterialUploads != 0)
        throw std::runtime_error("Point face update invalidated unrelated faces or repeated uploads");
    lighting.pointLights[0].position.x += .1f; faceFrame();
    lighting.pointLights[0].position.x -= .1f;
    if (faceFrame() != partial || renderer.GetFrameStats().pointShadowFaceUpdates != 6)
        throw std::runtime_error("Partial point-face image differs from a complete refresh");
    // Update the first face once more, then inspect the opposite cached face.
    faceCasters[0].model[3].x += .1f; faceCasters[0].shadowBoundsCenter.x += .1f; faceFrame();
    receiver.model = glm::translate(glm::mat4(1), glm::vec3(0, 0, 7.8f)) *
        glm::rotate(glm::mat4(1), glm::radians(180.f), glm::vec3(0, 1, 0));
    lighting.cameraPosition = {0, 0, 6};
    const auto oppositeProjection = glm::translate(glm::mat4(1), glm::vec3(0, 0, .2f)) *
        glm::scale(glm::mat4(1), glm::vec3(1, 1, -1)) * glm::translate(glm::mat4(1), glm::vec3(0, 0, -7.8f));
    const auto retained = faceFrame(oppositeProjection);
    if (renderer.GetFrameStats().pointShadowFaceUpdates != 0)
        throw std::runtime_error("Camera-only movement invalidated rigid point shadows");
    lighting.pointLights[0].castsShadows = false;
    const auto unshadowedOpposite = faceFrame(oppositeProjection);
    lighting.pointLights[0].castsShadows = true;
    const auto oppositeCenter = (128 * 256 + 128) * 4;
    if (int(unshadowedOpposite[oppositeCenter]) < int(retained[oppositeCenter]) + 20)
    {
        std::cout << "Opposite face: retained=" << int(retained[oppositeCenter]) << ", unshadowed="
                  << int(unshadowedOpposite[oppositeCenter]) << std::endl;
        throw std::runtime_error("Opposite-face preservation fixture has no visible occlusion");
    }
    lighting.pointLights[0].position.x += .1f; faceFrame(oppositeProjection);
    lighting.pointLights[0].position.x -= .1f;
    if (faceFrame(oppositeProjection) != retained)
        throw std::runtime_error("Regional clear damaged the opposite cached point face");
    faceCasters[0].castsShadow = false;
    faceFrame(oppositeProjection);
    if (renderer.GetFrameStats().pointShadowFaceUpdates != 1 || renderer.GetFrameStats().pointShadowDraws != 0)
        throw std::runtime_error("Removing a caster did not clear only its previously occupied face");
    // Stationary casters settle into the static point atlas; a face holding a
    // moving caster is then a seed of that copy plus the moving caster alone.
    // Its image must match a full redraw of the same pose exactly.
    receiver = BasicDraw{}; receiver.mesh = &mesh;
    receiver.twoSided = true;
    receiver.model[3].z = .2f;
    lighting.cameraPosition = {0, 0, 4};
    std::vector<BasicDraw> layeredCasters;
    for (int i = 0; i < 20; ++i)
    {
        BasicDraw draw{}; draw.mesh = &mesh;
        draw.model = glm::translate(glm::mat4(1), glm::vec3(-.8f + (i % 5) * .4f, -.6f + (i / 5) * .4f, 1.5f)) *
                     glm::scale(glm::mat4(1), glm::vec3(.08f));
        draw.shadowBoundsCenter = glm::vec3(draw.model[3]);
        draw.shadowBoundsRadius = .2f;
        layeredCasters.push_back(draw);
    }
    layeredCasters.push_back(layeredCasters.front());
    auto &mover = layeredCasters.back();
    const auto placeMover = [&](float x)
    {
        mover.model = glm::translate(glm::mat4(1), glm::vec3(x, .1f, 2.2f)) * glm::scale(glm::mat4(1), glm::vec3(.2f));
        mover.shadowBoundsCenter = glm::vec3(mover.model[3]);
    };
    const auto layeredFrame = [&](float x)
    {
        placeMover(x);
        renderer.Render(glm::mat4(1), lighting, std::span(&receiver, 1), {}, layeredCasters);
        return readPixels(renderer.GetColorTexture());
    };
    layeredFrame(.3f);
    const auto fullRedraw = layeredFrame(-.3f); // No history yet: every caster drawn.
    const auto fullDraws = renderer.GetFrameStats().pointShadowDraws;
    std::size_t staticFaces = 0;
    for (int frame = 0; frame < 40; ++frame)
    {
        layeredFrame(frame % 2 ? .3f : -.3f); // Ends at .3, so the next frame moves it.
        staticFaces += renderer.GetFrameStats().pointShadowStaticFaceUpdates;
    }
    const auto layered = layeredFrame(-.3f);
    const auto &layeredStats = renderer.GetFrameStats();
    if (staticFaces == 0 || layeredStats.pointShadowStaticFaceUpdates != 0 || layeredStats.pointShadowFaceUpdates == 0 ||
        layeredStats.pointShadowDraws != 1 || fullDraws < layeredCasters.size())
    {
        std::cout << "Static point layer: static faces=" << staticFaces << ", last frame faces="
                  << layeredStats.pointShadowFaceUpdates << ", draws=" << layeredStats.pointShadowDraws
                  << " (full redraw " << fullDraws << ")" << std::endl;
        throw std::runtime_error("Stationary point casters were not served from the static layer");
    }
    if (layered != fullRedraw)
        throw std::runtime_error("Static point layer image differs from a full redraw");
    lighting.pointLights[0].castsShadows = false;
    const auto layeredUnshadowed = layeredFrame(-.3f);
    lighting.pointLights[0].castsShadows = true;
    if (layeredUnshadowed == fullRedraw)
        throw std::runtime_error("Static point layer fixture casts no visible shadow");
    // Place a magnified receiver inside the outer tenth of the finest
    // clipmap. Both probes still select level zero: the level diagnostic must
    // advance only because resident neighbouring levels are blended. This
    // catches a hard switch independently of the scene's shadow edge shape.
    if (!renderer.Resize(1024, 1024))
        throw std::runtime_error("VSM transition test resize failed");
    lighting = BasicLighting{};
    lighting.shadowMethod = ShadowMethod::Virtual;
    lighting.shadowsEnabled = true;
    lighting.shadowDistance = 8;
    lighting.cameraPosition = {0,0,0};
    lighting.directionalDirection = {0,0,1};
    lighting.virtualShadowPoolPages = 1024;
    lighting.virtualShadowPageBudget = 512;
    receiver.model = glm::translate(glm::mat4(1), glm::vec3(.9f,0,.8f)) *
                     glm::scale(glm::mat4(1), glm::vec3(1.f/9.f,1.f/9.f,1));
    caster = receiver;
    caster.model[3].z = .2f;
    caster.shadowBoundsCenter = glm::vec3(caster.model[3]);
    caster.shadowBoundsRadius = .2f;
    const auto transitionProjection = glm::scale(glm::mat4(1), glm::vec3(10,10,1)) *
                                      glm::translate(glm::mat4(1), glm::vec3(-.9f,0,0));
    for (int frame = 0; frame < 12; ++frame)
        renderer.Render(transitionProjection, lighting, {&receiver,1}, {}, {&caster,1},
                        PostProcessDebugView::ShadowCascades);
    const auto transition = readPixels(renderer.GetColorTexture());
    if (transition.size() != 1024 * 1024 * 4)
        throw std::runtime_error("VSM transition readback size mismatch");
    const auto inner = (512 * 1024 + 102) * 4;
    const auto outer = (512 * 1024 + 768) * 4;
    std::cout << "VSM transition: inner=" << int(transition[inner]) << ',' << int(transition[inner+1])
              << " outer=" << int(transition[outer]) << ',' << int(transition[outer+1]) << '\n';
    if (int(transition[inner]) < 200 || int(transition[inner+1]) > 100 ||
        int(transition[outer]) > 100 || int(transition[outer+1]) < 200)
        throw std::runtime_error("VSM clipmap edge did not blend resident neighbouring levels");
    if (!renderer.Resize(width, height))
        throw std::runtime_error("Shadow filter test restore failed");
    std::cout << "Shadow filter: " << intermediateLevels << " intermediate coverage levels\n";
    if (!levels[0] || !levels[255] || intermediateLevels < 16)
        throw std::runtime_error("Shadow edge lacks smooth sub-texel comparison coverage");
}
