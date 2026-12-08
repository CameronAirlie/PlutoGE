#pragma once

// Photometric light profiles (docs/LIGHT_PROFILES.md): a LightComponent's profile settings, and how a profiled point
// light lights a wall (BasicLit.slang localLightProfile, LightProfileSampling.slang).
#include "PlutoGE/render/BasicRenderer.h"
#include "PlutoGE/render/LightProfile.h"
#include "PlutoGE/scene/LightProfileFile.h"
#include "PlutoGE/scene/components/LightComponent.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace LightProfileChecks
{
    inline void Require(bool condition, const std::string &message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    // 1000 cd straight down (vertical 0), falling linearly to nothing at the horizon; the same in every plane.
    inline const char *Downlight = "IESNA:LM-63-2002\nTILT=NONE\n1 -1 1 3 1 1 2 0 0 0\n1 1 50\n0 45 90\n0\n1000 500 0\n";

    // 200 cd towards horizontal angle 0 at every vertical angle, nothing towards 180.
    inline const char *OneSided =
        "IESNA:LM-63-2002\nTILT=NONE\n1 -1 1 3 5 1 2 0 0 0\n1 1 50\n0 90 180\n0 90 180 270 360\n"
        "200 200 200\n100 100 100\n0 0 0\n100 100 100\n200 200 200\n";

    inline PlutoGE::render::LightProfileHandle Profile(const char *text, const char *reference)
    {
        const auto profile = PlutoGE::render::ParseIesProfile(text);
        Require(profile.has_value(), std::string("test profile parses: ") + reference);
        return PlutoGE::render::MakeLightProfileAsset(reference, *profile);
    }
}

inline void CheckLightProfileSettings()
{
    using namespace LightProfileChecks;
    using namespace PlutoGE;
    // Profile intensity: the file's peak replaces Intensity, and so sets the range.
    scene::LightComponent light;
    light.SetLightType(scene::LightType::Spot);
    light.SetIntensity(10.0f);
    const float plainRange = light.GetLight().GetRange();
    light.SetProfile("project://Lights/Down.ies", Profile(Downlight, "project://Lights/Down.ies"));
    Require(light.GetLight().EffectiveIntensity() == 10.0f, "a profile alone keeps the light's intensity as its peak");
    Require(std::abs(light.GetLight().UnshapedIntensity() - 10.0f * light.GetLight().profile->table.meanScale) < 1e-4f,
            "passes without the profile's directions see its mean");
    light.SetUseProfileIntensity(true);
    Require(light.GetLight().EffectiveIntensity() == 1000.0f && light.GetLight().GetRange() > plainRange,
            "Use Profile Intensity takes the file's candela");

    // Saved and loaded: the reference and flag round-trip; the file loads through LoadLightProfile (a file path here).
    const auto file = std::filesystem::temp_directory_path() / "PlutoGELightProfileCheck.ies";
    {
        std::ofstream out(file, std::ios::binary);
        out << Downlight;
    }
    auto saved = light.Serialize();
    for (auto &property : saved)
        if (property.name == "IES Profile")
            property.value = file.string();
    Require(std::ranges::count_if(saved, [](const scene::Property &p) { return p.name == "IES Profile" || p.name == "Use Profile Intensity"; }) == 2,
            "spot lights save their profile settings");
    scene::LightComponent loaded;
    loaded.SetLightType(scene::LightType::Spot);
    loaded.Deserialize(saved);
    Require(loaded.GetLight().profile && loaded.GetLight().profileReference == file.string() &&
                loaded.GetLight().useProfileIntensity && loaded.GetLight().EffectiveIntensity() == 1000.0f,
            "a saved profile loads from its file");
    scene::LightComponent shared;
    shared.SetProfile(file.string());
    Require(shared.GetLight().profile == loaded.GetLight().profile, "lights using one file share its profile");

    // Missing files keep their reference (the scene saves it) and shade without a profile.
    scene::LightComponent missing;
    missing.SetProfile("C:/does/not/exist.ies");
    Require(!missing.GetLight().profile && missing.GetLight().profileReference == "C:/does/not/exist.ies",
            "a missing profile keeps its reference");
    std::filesystem::remove(file);

    scene::LightComponent directional;
    directional.SetLightType(scene::LightType::Directional);
    Require(std::ranges::none_of(directional.Serialize(), [](const scene::Property &p) { return p.name == "IES Profile"; }),
            "directional lights have no profile");
    std::cout << "Light profile settings passed\n";
}

// A point light 1 m in front of a wall, level with the view's centre. Rows a quarter above and below the centre see the
// wall 1 m above and below the light: unshaped, they match; under a downlight profile only the lower is lit (at half
// its unshaped intensity: 45 degrees from the nadir); under a profile lit only towards horizontal angle 0, the wall is
// lit when the light's right axis faces it and dark when it faces away.
template <class ReadPixels>
void CheckLightProfileRendering(PlutoGE::render::BasicRenderer &renderer, ReadPixels readPixels)
{
    using namespace LightProfileChecks;
    using namespace PlutoGE::render;
    constexpr std::uint32_t Size = 128;
    const auto previousWidth = renderer.GetWidth(), previousHeight = renderer.GetHeight();
    Require(renderer.Resize(Size, Size), "Light profile viewport resize failed");
    // The wall: the plane x = 1, facing -x.
    constexpr std::array<BasicVertex, 4> wallVertices{{
        {{{1, -4, -3}}, {{-1, 0, 0}}, {{0, 0}}},
        {{{1, 4, -3}}, {{-1, 0, 0}}, {{1, 0}}},
        {{{1, 4, 5}}, {{-1, 0, 0}}, {{1, 1}}},
        {{{1, -4, 5}}, {{-1, 0, 0}}, {{0, 1}}},
    }};
    constexpr std::array<std::uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
    auto wallMesh = renderer.CreateMesh({wallVertices, indices});
    BasicDraw wall{.mesh = &wallMesh, .baseColor = {0.8f, 0.8f, 0.8f, 1}, .metallic = 0.0f, .roughness = 1.0f};
    wall.twoSided = true;

    BasicLighting lighting;
    lighting.ambientIntensity = lighting.directionalIntensity = 0;
    lighting.shadowsEnabled = false;
    lighting.cameraPosition = {-1.0f, 0.0f, 1.0f};
    lighting.view = glm::lookAtRH(lighting.cameraPosition, glm::vec3(1.0f, 0.0f, 1.0f), glm::vec3(0, 0, 1));
    // 2 m to the wall, 90 degrees: rows Size/4 and 3 Size/4 see it 1 m above and below; the light sits halfway.
    const auto projection = glm::perspectiveRH_ZO(glm::radians(90.0f), 1.0f, 100.0f, 0.1f);
    const auto render = [&](const LightProfileBinding &profile)
    {
        BasicPointLight light{.position = {0.0f, 0.0f, 1.0f}, .range = 20.0f, .color = {1, 1, 1}, .intensity = 6.0f};
        light.tracedShadows = false;
        light.profile = profile;
        lighting.pointLights = {light};
        std::vector<int> pixels;
        for (int frame = 0; frame < 2; ++frame)
        {
            renderer.Render(projection * lighting.view, lighting, std::span(&wall, 1));
            const auto read = readPixels(renderer.GetColorTexture());
            pixels.resize(read.size());
            std::transform(read.begin(), read.end(), pixels.begin(), [](auto value) { return static_cast<int>(value); });
        }
        Require(pixels.size() == Size * Size * 4, "Light profile readback size mismatch");
        // Mean green over a few pixels around the column's centre on each row; which row is up depends on the readback.
        const auto row = [&](std::uint32_t y)
        {
            int sum = 0;
            for (std::uint32_t x = Size / 2 - 4; x < Size / 2 + 4; ++x)
                sum += pixels[(y * Size + x) * 4 + 1];
            return sum / 8;
        };
        // Rows the same distance from the image's centre line, between rows Size / 2 - 1 and Size / 2.
        return std::array<int, 2>{row(Size / 4), row(3 * Size / 4 - 1)};
    };
    const auto plain = render({});
    const auto down = render({Profile(Downlight, "down"), {0, 0, -1}, {1, 0, 0}});
    const auto towards = render({Profile(OneSided, "one-sided"), {0, 0, -1}, {1, 0, 0}});
    const auto away = render({Profile(OneSided, "one-sided"), {0, 0, -1}, {-1, 0, 0}});
    std::cout << "Light profiles: wall above / below the light " << plain[0] << " / " << plain[1] << " plain, " << down[0]
              << " / " << down[1] << " downlight, " << towards[0] << " / " << towards[1] << " facing, " << away[0] << " / "
              << away[1] << " facing away\n";
    Require(plain[0] > 40 && std::abs(plain[0] - plain[1]) <= 3, "the unshaped light lights the wall evenly above and below");
    const int downLit = std::max(down[0], down[1]), downDark = std::min(down[0], down[1]);
    Require(downDark <= 2, "a downlight profile lit the wall above the light");
    Require(downLit > 8 && downLit < plain[0], "a downlight profile does not dim the wall below the light partly");
    Require(std::abs(towards[0] - plain[0]) <= 4 && std::abs(towards[1] - plain[1]) <= 4,
            "a profile lit towards horizontal 0 is not full strength along the light's right axis");
    // Pixels beside the centre column sit a few degrees off 180, where the profile starts to rise towards 90 degrees.
    Require(away[0] <= 4 && away[1] <= 4, "a profile lit towards horizontal 0 lit the wall behind it");
    Require(renderer.Resize(previousWidth, previousHeight), "Light profile viewport restore failed");
    std::cout << "Light profile rendering passed\n";
}
