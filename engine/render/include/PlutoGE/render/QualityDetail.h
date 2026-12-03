#pragma once
// Per-view quality inputs that subsystems receive from GraphicsQuality (GraphicsQuality.h) without depending on it.

#include <cstdint>

namespace PlutoGE::render
{
    // What a view's quality allows its scene preparation (RenderSceneFrontend::PrepareVisibleRenderCommands), which
    // runs before the renderer sees the view's commands.
    struct ViewDetail
    {
        // Multiplies each mesh's projected size when its level of detail is chosen: below 1, coarser LODs from nearer.
        float lodScale = 1.0f;
        // Multiplies each draw's authored draw distance (RenderCommand::maxDrawDistance).
        float drawDistanceScale = 1.0f;
        bool operator==(const ViewDetail &) const = default;
    };

    // How the renderer samples material textures (BasicRenderer::SetMaterialSampling).
    struct MaterialSampling
    {
        // The finest mip level sampled (0 the largest uploaded). Texture detail drops levels at upload instead
        // (TextureResolutionPolicy), which also saves their memory.
        float minLod = 0.0f;
        float maxAnisotropy = 16.0f;
        bool operator==(const MaterialSampling &) const = default;
    };

    // Player quality ceilings on what a scene simulates rather than how it is drawn (scene::Scene::SetSimulationDetail).
    struct SimulationDetail
    {
        // Share of every particle system's emission, over time and in bursts: fewer particles to simulate and draw.
        float particleEmission = 1.0f;
        bool operator==(const SimulationDetail &) const = default;
    };
}
