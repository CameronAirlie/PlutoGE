#pragma once
// Clustered local-light grid shared by LightClusterGrid and the lighting shaders. Tiles split the view's NDC
// rectangle; slices split view depth logarithmically between the nearest and farthest light reach.
#define PLUTO_LIGHT_CLUSTER_X 16
#define PLUTO_LIGHT_CLUSTER_Y 9
#define PLUTO_LIGHT_CLUSTER_Z 24
#define PLUTO_LIGHT_CLUSTER_COUNT (PLUTO_LIGHT_CLUSTER_X * PLUTO_LIGHT_CLUSTER_Y * PLUTO_LIGHT_CLUSTER_Z)
// Local lights surfaces shade in one view (points, then spots, then rectangles), read from the local light records
// (LocalLightRecords.slang); one cluster mask bit each. Past it, the least important lights are left out and the
// frame stats count them (FrameStats::droppedLocalLights).
#define PLUTO_MAX_LOCAL_LIGHTS 256
// The subset of them the frame parameters also carry, for passes that loop over lights without clusters (fog, glass
// fog, particles) and for the per-light-id tables (traced/contact light visibility): the brightest at the camera.
#define PLUTO_FRAME_LOCAL_LIGHTS 32
// The local light records' storage buffer: lit pipelines' set 0 binding and the renderer's storage slot.
#define PLUTO_LOCAL_LIGHT_RECORD_BINDING 51
#define PLUTO_LOCAL_LIGHT_RECORD_SLOT 40
#define PLUTO_LIGHT_CLUSTER_WORDS ((PLUTO_MAX_LOCAL_LIGHTS + 31) / 32)
#define PLUTO_LIGHT_CLUSTER_GROUP_SIZE 64
