// The view's local lights as surfaces shade them (BasicRenderer LocalLightRecord; render/src/lighting/LocalLightRecord.h):
// up to PLUTO_MAX_LOCAL_LIGHTS, indexed by packed light id (points, then spots, then rectangles), which LightClusters.slang
// visits per cluster. The frame parameters keep a PLUTO_FRAME_LOCAL_LIGHTS subset for passes without clusters.
#ifndef PLUTO_LOCAL_LIGHT_RECORDS
#define PLUTO_LOCAL_LIGHT_RECORDS
#include "../include/PlutoGE/render/LightClusterConfig.h"

struct LocalLightRecord
{
    float4 positionRange;   // world position, range
    float4 colorIntensity;  // linear colour, candela
    // x local shadow atlas tile code (LocalShadowConfig.h; -1 none): a point's cube or a spot's face; y spot VSM level
    // (-1 none), or for points the cube depth scale; zw spot cone cosines (outer, inner), or for points the cube depth
    // offset.
    float4 settings;
    float4 directionSpot;   // xyz spot or rectangle forward; w type (LocalLightPoint, LocalLightSpot, LocalLightRect)
    float4 shape;           // x source radius (rectangles: half height); yzw tube axis times length (rectangles: right
                            // axis times half width; spots with a cookie: the cookie's unit right axis)
    float4 profileAxis;     // photometric profile nadir, w atlas layer (-1 none)
    float4 profileRight;    // the profile's horizontal angle 0 direction
    // x light visibility mask slot plus one (0 none); y light channel mask (receivers sharing a bit are lit);
    // z cookie atlas layer plus one (0 none; spots only); w reserved.
    float4 extra;
};

[[vk::binding(PLUTO_LOCAL_LIGHT_RECORD_BINDING, 0)]] StructuredBuffer<LocalLightRecord> localLightRecords;

#ifndef PLUTO_LOCAL_LIGHT_TYPES
#define PLUTO_LOCAL_LIGHT_TYPES
static const uint LocalLightPoint = 0;
static const uint LocalLightSpot = 1;
static const uint LocalLightRect = 2;
#endif
uint localLightType(uint light) { return uint(localLightRecords[light].directionSpot.w + 0.5); }
#endif
