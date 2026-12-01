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
