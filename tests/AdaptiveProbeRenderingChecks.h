#pragma once
// The adaptive probe volume on the GPU (docs/ADAPTIVE_PROBE_VOLUMES.md, AdaptiveProbeSampling.slang), through the
// forward path and the deferred probe resolve. A grid volume holding the same linear lighting field is the reference:
// trilinear interpolation reproduces a linear field exactly, so any brick, cell or probe the shader looks up wrongly
// shows as a difference, including across the change of detail level the plan puts on the receiver.
#include "IblRenderingChecks.h"
#include "PlutoGE/scene/AdaptiveProbeVolume.h"
#include "PlutoGE/scene/components/AdaptiveProbeVolumeComponent.h"
#include "PlutoGE/scene/components/BakedLightingComponent.h"
#include "PlutoGE/core/Engine.h"
#include "PlutoGE/assets/AssetManager.h"

inline void CheckAdaptiveProbeRendering(PlutoGE::render::rhi::IRenderDevice &device,
                                        PlutoGE::render::BasicRendererShaderPackage shaders,
                                        const std::function<float(PlutoGE::render::rhi::TextureHandle)> &centerAlpha8)
{
    using namespace PlutoGE;
    using namespace render;
    const auto require = [](bool ok, const std::string &message) { if (!ok) throw std::runtime_error(message); };
    Material material({.castsShadow = false, .twoSided = true});
    material.SetMetallic(0);
    material.SetRoughness(1);
    // The receiver fills the view at z = 0.5 (clip space is world space).
    MeshConfig config;
    config.data.vertices = {{{-1, -1, .5f}, {0, 0, 1}, {0, 0}, {1, 0, 0, 1}},
                            {{3, -1, .5f}, {0, 0, 1}, {0, 0}, {1, 0, 0, 1}},
                            {{-1, 3, .5f}, {0, 0, 1}, {0, 0}, {1, 0, 0, 1}}};
    config.data.indices = {0, 1, 2};
    Mesh mesh(config);
    RenderCommand command;
    command.mesh = &mesh;
    command.material = &material;
    command.castsShadow = false;
    command.worldBounds = command.previousWorldBounds = mesh.GetBounds();
    shaders.virtualShadows = {};
    RhiSceneRenderer renderer;
    require(renderer.Initialize(device, shaders), "Cannot initialize the adaptive probe renderer");
    BasicLighting lighting;
    lighting.shadowsEnabled = false;
    lighting.directionalIntensity = 0;
    lighting.ambientIntensity = 0;
    CameraData camera{glm::mat4(1), glm::mat4(1)};
    std::vector<BasicPostProcessEffect> atmosphere;
    scene::Scene scene;
    constexpr int Size = 32;
    const auto image = [&] {
        require(renderer.Render(Size, Size, camera, lighting, std::span(&command, 1), {}, {}, atmosphere, {},
                                PostProcessDebugView::None, true, &scene, std::nullopt, {}, true),
                "Adaptive probe render failed");
        auto pixels = device.ReadTextureRgbaFloat(renderer.GetColorTexture());
        require(pixels.size() == Size * Size * 4, "Adaptive probe readback dimensions differ");
        return pixels;
    };
    const auto center = [](const std::vector<float> &pixels) {
        const auto at = (Size / 2 * Size + Size / 2) * 4;
        return glm::vec3(pixels[at], pixels[at + 1], pixels[at + 2]);
    };
    // Green rising with x and y, as SH band 0 (light = coefficient * 0.282095).
    const auto field = [](glm::vec3 position) { return glm::vec3(0, 1 + .4f * position.x + .2f * position.y, 0) / .282095f; };

    // The reference: a 2 x 2 x 2 grid over the same box, its probes at +-1.
    const glm::vec3 boxOrigin(-2), boxSize(4);
    scene::BakedProbeVolume grid;
    grid.origin = boxOrigin;
    grid.size = boxSize;
    grid.resolution = {2, 2, 2};
    grid.irradiance.assign(8, glm::vec3(0));
    grid.positions.resize(8);
    grid.sphericalHarmonics.resize(8);
    grid.visibility.resize(8);
    for (int i = 0; i < 8; ++i)
    {
        grid.positions[i] = glm::vec4(-1 + 2 * (i % 2), -1 + 2 * (i / 2 % 2), -1 + 2 * (i / 4), 1);
        grid.sphericalHarmonics[i].fill(glm::vec3(0));
        grid.sphericalHarmonics[i][0] = field(glm::vec3(grid.positions[i]));
        grid.visibility[i].fill(10);
    }

    // The adaptive volume: refined toward a small triangle at x < 0 only, so the receiver crosses from fine bricks
    // into coarse ones.
    scene::AdaptiveProbeLayoutSettings settings;
    settings.origin = boxOrigin;
    settings.size = boxSize;
    settings.spacing = .25f;
    settings.levels = 2;
    const std::vector<glm::vec3> corners = {{-1.6f, -.4f, .5f}, {-1.2f, -.4f, .5f}, {-1.6f, .2f, .5f}};
    std::string message;
    const auto plan = scene::PlanAdaptiveProbeVolume(settings, corners, &message);
    require(plan.has_value(), "Cannot plan the adaptive test volume: " + message);
    require(std::ranges::any_of(plan->bricks, [](const scene::AdaptiveProbeBrick &brick) { return brick.level == 0; }) &&
                std::ranges::any_of(plan->bricks, [](const scene::AdaptiveProbeBrick &brick) { return brick.level == 1; }),
            "The adaptive test volume does not mix detail levels");
    const auto filled = [&](const auto &probeAt) {
        auto volume = *plan;
        volume.probeTexels.assign(volume.ProbeCount() * scene::kAdaptiveProbeTexels * 4, 0);
        for (std::size_t index = 0; index < volume.ProbeCount(); ++index)
        {
            scene::AdaptiveProbe probe;
            probe.valid = true;
            probe.distances.fill(100.0f);
            probeAt(volume.ProbePosition(index), probe);
            volume.SetProbe(index, probe);
        }
        return volume;
    };
    const auto linear = filled([&](glm::vec3 position, scene::AdaptiveProbe &probe) { probe.sh[0] = field(position); });
    const auto constant = filled([&](glm::vec3, scene::AdaptiveProbe &probe) { probe.sh[0] = glm::vec3(0, 1, 0) / .282095f; });
    // The shader's interpolation on the CPU (AdaptiveProbeSampling.slang sampleAdaptiveVolume): the cell's probes in front
    // of the receiver, trilinear weights times the cosine toward the receiver. The camera sees the receiver's -z side.
    const auto index = scene::BuildAdaptiveProbeIndex(linear);
    const auto mirror = [&](glm::vec3 position, int &level) {
        const glm::vec3 normal(0, 0, -1);
        const auto cell = scene::FindAdaptiveProbeCell(linear, index, position);
        require(cell.brick >= 0, "A receiver point lies in no brick");
        level = linear.bricks[static_cast<std::size_t>(cell.brick)].level;
        const float bias = std::min(.002f, linear.spacing * std::pow(3.0f, static_cast<float>(level)) * .01f);
        float value = 0.0f, sum = 0.0f;
        for (int neighbour = 0; neighbour < 8; ++neighbour)
        {
            const glm::ivec3 corner(neighbour & 1, (neighbour >> 1) & 1, neighbour >> 2);
            const glm::ivec3 ijk = cell.cell + corner;
            const auto probe = linear.brickProbes[static_cast<std::size_t>(cell.brick) * 64 + ijk.x + 4 * (ijk.y + 4 * ijk.z)];
            const glm::vec3 probePosition = linear.ProbePosition(probe);
            if (glm::dot(normal, probePosition - position) < -bias) continue;
            const glm::vec3 direction = glm::normalize(position + normal * bias - probePosition);
            const glm::vec3 w = glm::mix(1.0f - cell.fraction, cell.fraction, glm::vec3(corner));
            const float weight = w.x * w.y * w.z * std::max(.05f, glm::dot(normal, -direction));
            value += field(probePosition).g * .282095f * weight;
            sum += weight;
        }
        return value / std::max(sum, 1e-5f);
    };
    auto entity = std::make_unique<scene::Entity>();
    entity->SetPosition(boxOrigin + boxSize * .5f);
    auto *adaptive = entity->CreateComponent<scene::AdaptiveProbeVolumeComponent>();
    adaptive->SetSize(boxSize);
    adaptive->SetBlendDistance(0);
    scene.AddEntity(std::move(entity));

    float columnSign = 1.0f, rowSign = 1.0f;
    const auto paths = {BasicPostProcessInput::None, BasicPostProcessInput::Indirect | BasicPostProcessInput::Albedo};
    for (const auto inputs : paths)
    {
        const std::string path = inputs == BasicPostProcessInput::None ? " (forward)" : " (deferred)";
        lighting.requiredGeometryInputs = inputs;
        adaptive->ClearBake();
        scene.SetBakedProbeVolume(grid);
        const auto reference = image();
        require(center(reference).g > .2f, "The grid reference is unlit" + path);
        // Which way the image's rows and columns run: the field rises with x and y.
        const auto green = [](const std::vector<float> &pixels, int x, int y) { return pixels[(y * Size + x) * 4 + 1]; };
        columnSign = green(reference, 1, Size / 2) > green(reference, Size - 2, Size / 2) ? -1.0f : 1.0f;
        rowSign = green(reference, Size / 2, 1) > green(reference, Size / 2, Size - 2) ? -1.0f : 1.0f;
        scene.ClearBakedProbeVolume();
        require(glm::length(center(image())) < .01f, "The scene is lit without a volume" + path);

        // Each pixel's response to unit light, then the field.
        adaptive->SetBakedVolume(constant);
        require(scene.GetActiveAdaptiveProbeVolume() == adaptive, "The adaptive bake is not usable");
        const auto unit = image();
        adaptive->SetBakedVolume(linear);
        const auto adaptiveImage = image();
        if (inputs != BasicPostProcessInput::None)
            require(centerAlpha8(renderer.GetNormalTexture()) < .5f, "The deferred probe resolve did not run" + path);
        float worst = 0.0f;
        int worstPixel = -1;
        float worstExpected = 0.0f;
        int fine = 0, coarse = 0;
        for (int y = 0; y < Size; ++y)
            for (int x = 0; x < Size; ++x)
            {
                const glm::vec3 position(columnSign * ((x + .5f) / Size * 2 - 1), rowSign * ((y + .5f) / Size * 2 - 1), .5f);
                int level = -1;
                const float light = mirror(position, level);
                (level == 0 ? fine : coarse) += 1;
                const float expected = green(unit, x, y) * light;
                // The deferred resolve reconstructs receivers from depth, which the image's border cannot do, and traces
                // at reduced resolution: it is held to the forward path's result less tightly.
                if (inputs != BasicPostProcessInput::None && (x < 2 || y < 2 || x >= Size - 2 || y >= Size - 2)) continue;
                const float difference = std::abs(green(adaptiveImage, x, y) - expected) / std::max(expected, .01f);
                if (difference > worst)
                {
                    worst = difference;
                    worstPixel = y * Size + x;
                    worstExpected = expected;
                }
            }
        require(fine > 0 && coarse > 0, "The receiver does not cross a change of detail level");
        if (worst > (inputs == BasicPostProcessInput::None ? .02f : .04f))
            throw std::runtime_error("The adaptive volume's lighting differs from the shader's reference at pixel " +
                                     std::to_string(worstPixel % Size) + "," + std::to_string(worstPixel / Size) +
                                     ": " + std::to_string(adaptiveImage[worstPixel * 4 + 1]) + " against " +
                                     std::to_string(worstExpected) + path);

        // Every probe sees a wall a centimetre away: nothing reaches the receiver.
        adaptive->SetBakedVolume(filled([&](glm::vec3 position, scene::AdaptiveProbe &probe) {
            probe.sh[0] = field(position);
            probe.distances.fill(.01f);
        }));
        require(glm::length(center(image())) < .01f, "Adaptive probes leak through their visibility walls" + path);
        // Beside an edge (a cornice, a window frame) most of a probe's rays stop close while the rest reach the wall:
        // here three rays in every four stop a centimetre away. Strict visibility can reject every probe there; the
        // receiver must still take light, not go black (AdaptiveProbeSampling.slang's relaxed pass).
        adaptive->SetBakedVolume(filled([&](glm::vec3 position, scene::AdaptiveProbe &probe) {
            probe.sh[0] = field(position);
            for (std::size_t ray = 0; ray < probe.distances.size(); ++ray)
                probe.distances[ray] = (ray % 8) % 2 == 1 && (ray / 8) % 2 == 1 ? 100.0f : .01f;
        }));
        require(center(image()).g > .5f * center(adaptiveImage).g, "Adaptive probes beside an edge leave the receiver black" + path);
        adaptive->SetBakedVolume(filled([&](glm::vec3 position, scene::AdaptiveProbe &probe) {
            probe.sh[0] = field(position);
            probe.valid = false;
        }));
        require(glm::length(center(image())) < .01f, "Invalid adaptive probes contribute light" + path);

        // A grid volume overrides the adaptive volume where it is.
        adaptive->SetBakedVolume(linear);
        auto red = grid;
        for (auto &sh : red.sphericalHarmonics) sh[0] = glm::vec3(1, 0, 0) / .282095f;
        red.blendDistance = 0;
        scene.SetBakedProbeVolume(red);
        const auto overridden = center(image());
        require(overridden.r > .1f && overridden.g < .01f, "A grid volume does not override the adaptive volume" + path);
        scene.ClearBakedProbeVolume();

        // The volume leaves when its component is disabled.
        adaptive->SetBakedVolume(linear);
        adaptive->SetEnabled(false);
        require(glm::length(center(image())) < .01f, "A disabled adaptive volume still lights the scene" + path);
        adaptive->SetEnabled(true);
    }
    lighting.requiredGeometryInputs = BasicPostProcessInput::None;

    // Streamed-section paging (AdaptiveProbeTextures): the same triangle as a streamed section's. Its bricks are drawn
    // only while the section is loaded, the fallback brick they refine while it is not. A curved field, which the two
    // states interpolate differently: each image must match the shader's interpolation over that state's bricks.
    {
        const std::vector<std::int32_t> owners = {0};
        const auto sectioned = scene::PlanAdaptiveProbeVolume(settings, corners, &message, owners);
        require(sectioned && sectioned->groups.size() == 1 &&
                    std::ranges::any_of(sectioned->bricks, [](const scene::AdaptiveProbeBrick &brick) { return brick.fallback; }),
                "The sectioned adaptive test volume has no section group or fallback brick");
        const auto curve = [](glm::vec3 p) { return glm::vec3(0, 1 + 2 * (p.x + 1.4f) * (p.x + 1.4f) + .2f * p.y, 0) / .282095f; };
        auto volume = *sectioned;
        const std::string reference = "Sections/AdaptivePagingTest.plutoscene";
        volume.sections = {reference};
        volume.probeTexels.assign(volume.ProbeCount() * scene::kAdaptiveProbeTexels * 4, 0);
        for (std::size_t index = 0; index < volume.ProbeCount(); ++index)
        {
            scene::AdaptiveProbe probe;
            probe.valid = true;
            probe.distances.fill(100.0f);
            probe.sh[0] = curve(volume.ProbePosition(index));
            volume.SetProbe(index, probe);
        }
        const auto loadedIndex = scene::BuildAdaptiveProbeIndex(volume);
        auto unloadedIndex = loadedIndex;
        for (std::size_t brick = 0; brick < volume.bricks.size(); ++brick)
            if (volume.bricks[brick].fallback)
                for (const auto entry : scene::AdaptiveProbeBrickEntries(volume, loadedIndex, brick))
                    unloadedIndex.words[entry] = scene::AdaptiveProbeEntryWord(volume, brick);
        // As `mirror` above, over the given state's index.
        const auto expected = [&](const scene::AdaptiveProbeIndex &index, glm::vec3 position) {
            const glm::vec3 normal(0, 0, -1);
            const auto cell = scene::FindAdaptiveProbeCell(volume, index, position);
            require(cell.brick >= 0, "A receiver point lies in no brick of the sectioned volume");
            const int level = volume.bricks[static_cast<std::size_t>(cell.brick)].level;
            const float bias = std::min(.002f, volume.spacing * std::pow(3.0f, static_cast<float>(level)) * .01f);
            float value = 0.0f, sum = 0.0f;
            for (int neighbour = 0; neighbour < 8; ++neighbour)
            {
                const glm::ivec3 corner(neighbour & 1, (neighbour >> 1) & 1, neighbour >> 2);
                const glm::ivec3 ijk = cell.cell + corner;
                const auto probe = volume.brickProbes[static_cast<std::size_t>(cell.brick) * 64 + ijk.x + 4 * (ijk.y + 4 * ijk.z)];
                const glm::vec3 probePosition = volume.ProbePosition(probe);
                if (glm::dot(normal, probePosition - position) < -bias) continue;
                const glm::vec3 direction = glm::normalize(position + normal * bias - probePosition);
                const glm::vec3 w = glm::mix(1.0f - cell.fraction, cell.fraction, glm::vec3(corner));
                const float weight = w.x * w.y * w.z * std::max(.05f, glm::dot(normal, -direction));
                value += curve(probePosition).g * .282095f * weight;
                sum += weight;
            }
            return value / std::max(sum, 1e-5f);
        };
        auto bakedEntity = std::make_unique<scene::Entity>();
        auto *baked = bakedEntity->CreateComponent<scene::BakedLightingComponent>();
        scene.AddEntity(std::move(bakedEntity));
        adaptive->SetBakedVolume(constant);
        const auto unit = image();
        const auto green = [](const std::vector<float> &pixels, int x, int y) { return pixels[(y * Size + x) * 4 + 1]; };
        float stateDifference = 0.0f;
        const auto check = [&](const std::vector<float> &pixels, const scene::AdaptiveProbeIndex &index, const std::string &state) {
            for (int y = 0; y < Size; ++y)
                for (int x = 0; x < Size; ++x)
                {
                    const glm::vec3 position(columnSign * ((x + .5f) / Size * 2 - 1), rowSign * ((y + .5f) / Size * 2 - 1), .5f);
                    const float want = green(unit, x, y) * expected(index, position);
                    const float other = green(unit, x, y) * expected(&index == &loadedIndex ? unloadedIndex : loadedIndex, position);
                    stateDifference = std::max(stateDifference, std::abs(want - other) / std::max(want, .01f));
                    if (std::abs(green(pixels, x, y) - want) / std::max(want, .01f) > .02f)
                        throw std::runtime_error("The " + state + " adaptive volume differs from the shader's reference at pixel " +
                                                 std::to_string(x) + "," + std::to_string(y) + ": " +
                                                 std::to_string(green(pixels, x, y)) + " against " + std::to_string(want));
                }
        };
        adaptive->SetBakedVolume(volume);
        const auto unloaded = image();
        const auto &textures = renderer.GetAdaptiveProbeTextures();
        const auto creations = textures.CreationCount();
        const auto residentPages = textures.UsedPages();
        check(unloaded, unloadedIndex, "section-unloaded");
        auto &assets = core::Engine::GetInstance().GetAssetManager();
        baked->NoteSectionLoaded(7, assets.ResolveAssetPath(reference));
        require(baked->IsStreamedSectionLoaded(reference), "The noted section does not read as loaded");
        const auto loaded = image();
        check(loaded, loadedIndex, "section-loaded");
        require(textures.UsedPages() > residentPages, "Loading the section paged in no probes");
        baked->DetachSection(7);
        const auto again = image();
        float drift = 0.0f;
        for (std::size_t i = 0; i < again.size(); ++i)
            drift = std::max(drift, std::abs(again[i] - unloaded[i]));
        require(drift < 1e-4f, "Unloading the section does not restore the fallback lighting");
        require(textures.UsedPages() == residentPages, "Unloading the section kept its pages");
        require(textures.CreationCount() == creations, "Paging re-created the adaptive probe textures");
        require(stateDifference > .05f, "The loaded and unloaded states light the receiver alike: the test proves nothing");
        std::cout << "PASS adaptive section paging: " << volume.ProbeCount() << " probes, " << residentPages << " resident page(s), "
                  << "states differ by up to " << stateDifference * 100 << "%\n";
    }
    renderer.Shutdown();
}
