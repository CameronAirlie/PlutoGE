#pragma once
// The Physically Based atmosphere (PhysicalSkySettings::atmosphereModel), shared by C++ and Slang. Its look-up tables
// follow Hillaire, "A Scalable and Production Ready Sky and Atmosphere Rendering Technique" (2020):
//   transmittance     sun/view transmittance to the top of the atmosphere, by altitude and zenith angle;
//   multiple scattering  the isotropic higher-order scattering a point receives, by altitude and sun zenith;
//   sky view          the sky the camera sees, by view zenith and azimuth from the sun (one per frame);
//   aerial perspective   in-scattering and transmittance between the camera and opaque surfaces, a froxel
//                     volume stored as PLUTO_ATMOSPHERE_AP_SLICES slices side by side.
// AtmosphereLuts.slang draws them (AtmosphereLuts.h records it), AtmosphereCommon.slang holds the medium, and
// PhysicalSky.slang atmosphereMain composes the sky and applies the aerial perspective.
//
// Lengths are kilometres. The camera's altitude is its world height in metres above y = 0; aerial perspective
// distances are world distances times the sky's "Aerial Perspective" scale, in km per metre.

#define PLUTO_ATMOSPHERE_BOTTOM_RADIUS 6360.0
#define PLUTO_ATMOSPHERE_TOP_RADIUS 6460.0

// The LUTs hold luminance for a sun of unit illuminance; the sky multiplies it by its sun colour, intensity and this.
// The analytic sky's betas are about 0.45 of Earth's, so this keeps the zenith of a 40 degree sun as bright under
// either model: switching models keeps a scene's exposure (AtmosphereChecks.h measures both).
#define PLUTO_ATMOSPHERE_LUMINANCE_SCALE 0.45

#define PLUTO_ATMOSPHERE_TRANSMITTANCE_WIDTH 256
#define PLUTO_ATMOSPHERE_TRANSMITTANCE_HEIGHT 64
#define PLUTO_ATMOSPHERE_MULTI_SCATTERING_SIZE 32
#define PLUTO_ATMOSPHERE_SKY_VIEW_WIDTH 192
#define PLUTO_ATMOSPHERE_SKY_VIEW_HEIGHT 108
#define PLUTO_ATMOSPHERE_AP_SIZE 32   // each slice is AP_SIZE x AP_SIZE
#define PLUTO_ATMOSPHERE_AP_SLICES 32
#define PLUTO_ATMOSPHERE_AP_DISTANCE 32.0 // km covered by the volume; slices are spaced quadratically

// Texture bindings (set 0), equal to their command slots. 0 is the post-process parameter block, 1 the scene and
// 2 the depth in the sky pass.
#define PLUTO_ATMOSPHERE_TRANSMITTANCE_SLOT 3
#define PLUTO_ATMOSPHERE_MULTI_SCATTERING_SLOT 4
#define PLUTO_ATMOSPHERE_SKY_VIEW_SLOT 5
#define PLUTO_ATMOSPHERE_AP_SLOT 6
// SkyQuadrature.slang reads the sky view at binding 1.
#define PLUTO_ATMOSPHERE_QUADRATURE_SKY_VIEW_SLOT 1
