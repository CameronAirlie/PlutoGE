#include "PlutoGE/render/VctProbeCache.h"

#include <iostream>

// The VCT probe refresh schedule: how many probes a frame updates, when the blend starts, and what Refresh/Reset do.
// It is CPU-only. The GPU maths checks of the VCT shaders (probe update, stationary cone-trace lighting, emission
// energy conservation) drove the shaders through raw OpenGL and were retired with the OpenGL backend; see
// docs/dev/opengl-removal.md for porting them to the Vulkan RHI.
namespace
{
    bool CheckVctProbeSchedule()
    {
        using namespace PlutoGE::render;
        VctProbeSchedule schedule;
        schedule.Refresh();
        for (unsigned frame = 0; frame < 63; ++frame) schedule.Advance(schedule.Budget(64));
        if (schedule.blend != 0.0f || schedule.initialized != 4032) return false;
        schedule.Advance(schedule.Budget(64));
        if (schedule.blend <= 0.0f || schedule.cursor != 0) return false;
        while (schedule.remaining) schedule.Advance(schedule.Budget(255));
        if (schedule.Budget(64) != 0 || schedule.blend != 1.0f) return false;
        schedule.Refresh();
        if (schedule.blend != 1.0f || schedule.initialized != 4096) return false;
        schedule.Reset();
        return schedule.clear && schedule.blend == 0.0f && schedule.initialized == 0;
    }
}

int main()
{
    if (!CheckVctProbeSchedule())
    {
        std::cerr << "VCT probe schedule check failed.\n";
        return 1;
    }
    std::cout << "VCT probe schedule checks passed\n";
    return 0;
}
