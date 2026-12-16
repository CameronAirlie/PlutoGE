#include "LocalLightPacking.h"

#include <cmath>
#include <vector>

namespace PlutoGE::render
{
    FrameLocalLights SelectFrameLocalLights(const BasicLighting &lighting)
    {
        FrameLocalLights frame;
        const auto total = PackLocalLightCounts(lighting).Total();
        if (total <= PLUTO_FRAME_LOCAL_LIGHTS)
        {
            for (std::size_t id = 0; id < total; ++id)
                frame.ids[id] = static_cast<std::uint32_t>(id);
            frame.count = total;
            return frame;
        }
        struct Candidate
        {
            float score = 0.0f;
            std::uint32_t id = 0;
        };
        std::vector<Candidate> candidates;
        candidates.reserve(total);
        ForEachPackedLocalLight(lighting, [&](const BasicPointLight &light, std::uint32_t id, PackedLocalLightType, std::size_t)
        {
            const glm::vec3 offset = light.position - lighting.cameraPosition;
            const float distanceSquared = glm::dot(offset, offset);
            float score = std::isfinite(light.intensity) ? std::max(light.intensity, 0.0f) / (1.0f + distanceSquared) : 0.0f;
            // A light around the camera lights the fog and particles in front of it, whatever its brightness.
            if (distanceSquared < light.range * light.range)
                score += 1.0e6f;
            candidates.push_back({std::isfinite(score) ? score : 0.0f, id});
        });
        std::partial_sort(candidates.begin(), candidates.begin() + PLUTO_FRAME_LOCAL_LIGHTS, candidates.end(),
                          [](const Candidate &a, const Candidate &b) { return a.score != b.score ? a.score > b.score : a.id < b.id; });
        for (std::size_t slot = 0; slot < PLUTO_FRAME_LOCAL_LIGHTS; ++slot)
            frame.ids[slot] = candidates[slot].id;
        std::sort(frame.ids.begin(), frame.ids.end());
        frame.count = PLUTO_FRAME_LOCAL_LIGHTS;
        return frame;
    }
}
