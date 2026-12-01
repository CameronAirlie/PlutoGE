#pragma once
// Fog media limits shared by FogMediaParameters (render/src/atmosphere/FogMedia.h) and FogMedia.slang.
// Fog volumes drawn in one view; SelectFogVolumes keeps the nearest beyond this.
#define PLUTO_FOG_MAX_VOLUMES 16
// float4 rows of per-light volumetric scattering, one float per local light (PLUTO_MAX_LOCAL_LIGHTS / 4).
#define PLUTO_FOG_LIGHT_SCATTERING_ROWS 8
// The fog pass's uniform block with the view's fog media (FogMedia.slang).
#define PLUTO_FOG_MEDIA_SLOT 18
