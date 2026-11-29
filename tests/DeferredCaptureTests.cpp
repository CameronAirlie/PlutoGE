// Deferred capture reflections (src/DeferredSurfaceLighting.h): the CPU contracts. Which frames defer
// (DeferredCapturePolicy), which draws can (DeferredCaptureEligible), the screen tiles the pass covers, the luminance
// relighting is encoded against, and which receivers the exact shadow mask speaks for (Shadowmask.h). The images are
// compared with the forward path by PlutoGEVulkanDeferredCaptureTests (DeferredCaptureChecks.h).
#include "DeferredSurfaceLighting.h"
#include "Shadowmask.h"

#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace PlutoGE::render;

namespace
{
    void Require(bool condition, const std::string &message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    void CheckPolicy()
    {
        const DeferredCapturePolicy::Frame ready{.deviceSupported = true, .specialised = true, .diagnosticOutput = false,
                                                 .captures = true, .lightmapSkyVisibility = true,
                                                 .exactDirectionalShadow = true, .surfaceTargets = true};
        DeferredCapturePolicy policy;
        Require(policy.Active(ready), "A frame meeting every condition should defer captures");
        const auto without = [&](auto change) { auto frame = ready; change(frame); return policy.Active(frame); };
        Require(!without([](auto &frame) { frame.deviceSupported = false; }), "No pass, no deferral");
        Require(!without([](auto &frame) { frame.specialised = false; }),
                "Without specialisation constants every pipeline blends captures itself");
        Require(!without([](auto &frame) { frame.diagnosticOutput = true; }), "Diagnostics need the forward outputs");
        Require(!without([](auto &frame) { frame.captures = false; }), "Nothing to defer without captures");
        Require(!without([](auto &frame) { frame.lightmapSkyVisibility = false; }),
                "Without sky visibility lightmapped surfaces still read the volumes, which the G-buffer does not hold");
        Require(!without([](auto &frame) { frame.exactDirectionalShadow = false; }),
                "By default captures defer only where the shadow filter leaves the shader too");
        Require(without([](auto &frame) { frame.surfaceTargets = false; }),
                "The pass may add the surface targets it reads by default");
        policy.requireExactDirectionalShadow = false;
        Require(without([](auto &frame) { frame.exactDirectionalShadow = false; }),
                "Without the pairing, captures defer whatever the shadow");
        policy.addSurfaceTargets = false;
        Require(!without([](auto &frame) { frame.surfaceTargets = false; }),
                "Without leave to add them, the pass needs the surface targets already present");
        policy.enabled = false;
        Require(!policy.Active(ready), "A disabled policy never defers");
        std::cout << "PASS deferred capture policy\n";
    }

    BasicDraw Lightmapped(const BasicMesh &mesh)
    {
        BasicDraw draw;
        draw.mesh = &mesh;
        draw.lightmap.scale = {1.0f, 1.0f};
        draw.staticGeometry = true;
        return draw;
    }

    void CheckEligibility()
    {
        BasicMesh mesh;
        const auto draw = Lightmapped(mesh);
        Require(DeferredCaptureEligible(draw), "A lightmapped standard surface should defer");
        auto masked = draw;
        masked.alphaMode = 1;
        Require(DeferredCaptureEligible(masked), "Alpha-tested surfaces write the G-buffer like opaque ones");
        const auto ineligible = [&](auto change, const char *why) {
            auto candidate = draw;
            change(candidate);
            Require(!DeferredCaptureEligible(candidate), why);
        };
        ineligible([](BasicDraw &d) { d.lightmap = {}; }, "Without texels the diffuse light under captures is theirs");
        ineligible([](BasicDraw &d) { d.alphaMode = 2; }, "Blended surfaces write no G-buffer");
        ineligible([](BasicDraw &d) { d.clearCoat = 0.5f; }, "The G-buffer holds no clear coat");
        ineligible([](BasicDraw &d) { d.sheenColor = glm::vec3(0.2f); }, "The G-buffer holds no sheen");
        ineligible([](BasicDraw &d) { d.diffuseTransmission = 0.4f; }, "Thin transmission reads captures for its far side");
        ineligible([](BasicDraw &d) { d.shaderGraphProgram = std::make_shared<ShaderGraphProgram>(); },
                   "Graph lighting is not the standard model");
        ineligible([](BasicDraw &d) { d.outlinePass = true; }, "Outlines are not surfaces");
        std::cout << "PASS deferred capture eligibility\n";
    }

    constexpr std::uint32_t kWidth = 640, kHeight = 360;

    glm::mat4 ViewProjection()
    {
        return glm::perspective(glm::radians(60.0f), float(kWidth) / float(kHeight), 0.1f, 200.0f) *
               glm::lookAt(glm::vec3(0.0f, 4.0f, 12.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    }

    BasicDraw Bounded(const BasicMesh &mesh, glm::vec3 center, float radius)
    {
        auto draw = Lightmapped(mesh);
        draw.shadowBoundsCenter = center;
        draw.shadowBoundsRadius = radius;
        draw.model = glm::translate(glm::mat4(1.0f), center);
        return draw;
    }

    BasicIblCapture Capture(glm::vec3 origin, glm::vec3 size)
    {
        BasicIblCapture capture;
        capture.atlas = PlutoGE::render::rhi::TextureHandle{1};
        capture.origin = origin;
        capture.size = size;
        capture.intensity = 1.0f;
        return capture;
    }

    void CheckRegion()
    {
        BasicMesh mesh;
        const std::vector<BasicDraw> draws{Bounded(mesh, {-3.0f, 0.5f, 0.0f}, 0.5f), Bounded(mesh, {3.0f, 0.5f, 0.0f}, 0.5f)};
        std::array<BasicIblCapture, 4> captures{};
        Require(DeferredCapturePixelRegion(draws, captures, ViewProjection(), kWidth, kHeight, false).Empty(),
                "Without an active capture nothing defers");
        // A capture around the left draw only.
        captures[0] = Capture({-5.0f, -1.0f, -2.0f}, {4.0f, 4.0f, 4.0f});
        const auto left = DeferredCapturePixelRegion(draws, captures, ViewProjection(), kWidth, kHeight, false);
        const std::vector<BasicDraw> leftOnly{draws[0]};
        const auto leftAlone = DeferredCapturePixelRegion(leftOnly, captures, ViewProjection(), kWidth, kHeight, false);
        Require(!left.Empty() && left.PixelCount() == leftAlone.PixelCount(),
                "A draw outside every capture box must add no pixels");
        // A floor slab only partly inside the box covers less than its whole bounds would.
        captures[0] = Capture({-2.0f, -1.0f, -2.0f}, {4.0f, 3.0f, 4.0f});
        const std::vector<BasicDraw> slab{Bounded(mesh, {0.0f, 0.0f, 0.0f}, 20.0f)};
        const auto clipped = DeferredCapturePixelRegion(slab, captures, ViewProjection(), kWidth, kHeight, false);
        Require(!clipped.Empty() && clipped.PixelCount() < std::uint64_t(kWidth) * kHeight / 2,
                "A large draw should cover only the part inside the capture, not " + std::to_string(clipped.PixelCount()));
        // Ineligible draws never mark.
        auto coated = slab;
        coated[0].clearCoat = 1.0f;
        Require(DeferredCapturePixelRegion(coated, captures, ViewProjection(), kWidth, kHeight, false).Empty(),
                "Ineligible draws defer nothing");
        auto unknown = slab;
        unknown[0].shadowBoundsRadius = -1.0f;
        Require(DeferredCapturePixelRegion(unknown, captures, ViewProjection(), kWidth, kHeight, false).PixelCount() ==
                    std::uint64_t(kWidth) * kHeight,
                "An eligible draw of unknown extent must cover the whole view");
        std::cout << "PASS deferred capture region\n";
    }

    void CheckRelightReference()
    {
        std::array<BasicIblCapture, 4> captures{};
        Require(CaptureRelightReference(captures) == 0.0f, "No captures: no reference");
        captures[0] = Capture({}, glm::vec3(1.0f));
        captures[0].irradiance[0] = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
        Require(CaptureRelightReference(captures) == 0.0f, "A capture that does not relight sets no reference");
        captures[0].relightFromAmbient = true;
        captures[1] = Capture({}, glm::vec3(1.0f));
        captures[1].relightFromAmbient = true;
        captures[1].irradiance[0] = glm::vec4(2.0f, 2.0f, 2.0f, 0.0f);
        captures[1].intensity = 1.5f;
        // The brightest relighting capture's mean radiance: 0.282095 * c0 * intensity / pi.
        const float expected = 0.282095f * 2.0f * 1.5f / 3.14159265f;
        Require(std::abs(CaptureRelightReference(captures) - expected) < 1.0e-5f,
                "The reference should be the brightest relighting capture's mean radiance");
        captures[1].atlas = {};
        Require(std::abs(CaptureRelightReference(captures) - 0.282095f / 3.14159265f) < 1.0e-5f,
                "Inactive captures do not count");
        std::cout << "PASS capture relight reference\n";
    }

    void CheckExactShadowMask()
    {
        BasicMesh mesh;
        BasicLighting lighting;
        Require(!DirectionalShadowMaskExact(lighting), "Without shadowmask static receivers are in the realtime maps");
        lighting.bakedLighting.shadowmask = true;
        Require(!DirectionalShadowMaskExact(lighting), "Static casters kept in the maps can shadow themselves");
        lighting.bakedLighting.excludeStaticCasters = true;
        Require(DirectionalShadowMaskExact(lighting), "Once static casters leave the maps the mask is exact for them");
        auto receiver = Lightmapped(mesh);
        Require(DirectionalShadowMaskExactFor(receiver), "A static receiver is out of the maps");
        receiver.staticGeometry = false;
        Require(!DirectionalShadowMaskExactFor(receiver), "A moving receiver still casts into the maps");
        receiver.staticGeometry = true;
        receiver.diffuseTransmission = 0.3f;
        Require(!DirectionalShadowMaskExactFor(receiver), "Thin transmission's far side needs the in-shader lookup");
        std::cout << "PASS exact shadow mask\n";
    }
}

int main()
{
    try
    {
        CheckPolicy();
        CheckEligibility();
        CheckRegion();
        CheckRelightReference();
        CheckExactShadowMask();
        std::cout << "PASS deferred captures\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
