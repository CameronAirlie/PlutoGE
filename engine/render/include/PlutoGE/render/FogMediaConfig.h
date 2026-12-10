#pragma once
// Fog media limits shared by FogMediaParameters (render/src/atmosphere/FogMedia.h) and FogMedia.slang.
// Fog volumes drawn in one view; SelectFogVolumes keeps the nearest beyond this.
#define PLUTO_FOG_MAX_VOLUMES 16
// float4 rows of per-light volumetric scattering, one float per local light (PLUTO_MAX_LOCAL_LIGHTS / 4).
#define PLUTO_FOG_LIGHT_SCATTERING_ROWS 8
// The fog pass's uniform block with the view's fog media (FogMedia.slang).
#define PLUTO_FOG_MEDIA_SLOT 18
// Moved media (bounding spheres) the froxel injection re-evaluates without history; more drop the medium's history.
#define PLUTO_FOG_MAX_MOTION 8
// The glass pipeline's binding for the same block (its slot 18 is taken).
#define PLUTO_FOG_MEDIA_GLASS_SLOT 6
// The fog pass's binding for the point light shadow atlas (FogLightShadows.slang).
#define PLUTO_FOG_POINT_SHADOW_SLOT 21
// The fog pass's bindings for the DDGI probes' light (FogProbeLighting.slang): its parameter block (FogDdgiGpuParameters),
// the probe ambient texture and the probe occlusion volume.
#define PLUTO_FOG_PROBE_PARAMETERS_SLOT 20
#define PLUTO_FOG_PROBE_AMBIENT_SLOT 22
#define PLUTO_FOG_PROBE_OCCLUSION_SLOT 23
// The froxel injection's binding for the probe light volume (FogFroxels.slang fogProbeLightVolume).
#define PLUTO_FOG_PROBE_LIGHT_SLOT 24
// The horizon haze's sky share on the probe light volume's grid (FogFroxels.slang): per cell, read by the pass that
// averages it from the camera, and averaged, read by the froxel march.
#define PLUTO_FOG_HAZE_SHARE_CELLS_SLOT 25
#define PLUTO_FOG_HAZE_SHARE_SLOT 26
