#pragma once
// Shared C++/Slang layout: packed cubemap roughness levels, followed by the
// fourteen diffuse quadrature samples in the last row.
#define PLUTO_SKY_FACE_SIZE 64
#define PLUTO_SKY_MAX_LEVEL 6
// Each face of each level is stored with a one-texel gutter holding the
// neighbouring faces' texels, so one hardware bilinear read per level filters
// across cube edges. Levels pack left to right; faces stack top to bottom.
#define PLUTO_SKY_GUTTER 1
#define PLUTO_SKY_LEVEL_SIZE(level) (PLUTO_SKY_FACE_SIZE >> (level))
#define PLUTO_SKY_TILE_SIZE(level) (PLUTO_SKY_LEVEL_SIZE(level) + 2 * PLUTO_SKY_GUTTER)
#define PLUTO_SKY_LEVEL_X(level) (2 * PLUTO_SKY_FACE_SIZE - 2 * PLUTO_SKY_LEVEL_SIZE(level) + 2 * PLUTO_SKY_GUTTER * (level))
#define PLUTO_SKY_ENVIRONMENT_WIDTH (PLUTO_SKY_LEVEL_X(PLUTO_SKY_MAX_LEVEL) + PLUTO_SKY_TILE_SIZE(PLUTO_SKY_MAX_LEVEL))
#define PLUTO_SKY_DIFFUSE_ROW (6 * PLUTO_SKY_TILE_SIZE(0))
// The cloud shadow map (CloudShadow.slang) follows the sky rows: a square of
// sun transmittance through the cloud volumes, rewritten every frame. Sharing
// the atlas keeps surface shaders within OpenGL's fragment sampler limit.
#define PLUTO_SKY_CLOUD_SHADOW_Y (PLUTO_SKY_DIFFUSE_ROW + 1)
#define PLUTO_SKY_CLOUD_SHADOW_SIZE 256
#define PLUTO_SKY_ATLAS_WIDTH (PLUTO_SKY_ENVIRONMENT_WIDTH > PLUTO_SKY_CLOUD_SHADOW_SIZE ? PLUTO_SKY_ENVIRONMENT_WIDTH : PLUTO_SKY_CLOUD_SHADOW_SIZE)
#define PLUTO_SKY_ATLAS_HEIGHT (PLUTO_SKY_CLOUD_SHADOW_Y + PLUTO_SKY_CLOUD_SHADOW_SIZE)
// The rest of the diffuse row caches the sky the horizon haze reads (PhysicalSkyEnvironment.slang
// samplePhysicalSkyHorizon), refreshed with the sky rows: the daylight sun's radiance at one texel, and the sky just
// above the horizon at PLUTO_SKY_HORIZON_SAMPLES evenly spaced azimuths from +x toward +z, plus a last texel repeating
// the first so one bilinear read wraps around.
#define PLUTO_SKY_HORIZON_SUN_X 14
// The sky's mean radiance over the whole sphere (PhysicalSkyEnvironment.slang samplePhysicalSkyMeanRadiance): the
// light fog scatters from every direction (FogEnvironment.slang fogEnvironmentLighting), one texel between the sun and
// the ring. Without it every fog sample, particle and translucent pixel evaluated the sky model fourteen times.
#define PLUTO_SKY_MEAN_RADIANCE_X 15
#define PLUTO_SKY_HORIZON_X 16
#define PLUTO_SKY_HORIZON_SAMPLES 128
// BasicRenderer.cpp checks that the ring fits the row (Slang's preprocessor cannot evaluate the width's conditional).
