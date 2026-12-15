#pragma once
// Shared C++/Slang layout of hardware ray-traced scenes (RayTracingScene, RayQueryDdgiRaySource,
// DDGIRayQueryTrace.slang).

// Local lights a ray-traced hit is lit by (unshadowed), besides the directional light (shadowed by a ray).
#define PLUTO_RT_MAX_LOCAL_LIGHTS 16
// How far probe rays look for surfaces; rays that reach it see the sky.
#define PLUTO_RT_MAX_DISTANCE 2000.0
// Top-level instance masks. Foliage is non-opaque (docs/FOLIAGE_TRANSMISSION.md); rays that place probes skip it.
// Moving rigid geometry (not marked Static) is traced only by local light shadows (docs/LIGHT_OCCLUSION.md): GI
// and reflections trace the static scene, which moving objects would make flicker or ghost.
#define PLUTO_RT_MASK_SOLID 1
#define PLUTO_RT_MASK_FOLIAGE 2
#define PLUTO_RT_MASK_MOVING 4
#define PLUTO_RT_MASK_STATIC (PLUTO_RT_MASK_SOLID | PLUTO_RT_MASK_FOLIAGE)

// Textured hits (RayTracedInstance's geometry and surface members; DDGIRayQueryTrace.slang with
// PLUTO_RT_TEXTURED_HITS): where a hit triangle's texture coordinates lie in BasicVertex, in bytes, checked against
// the C++ layout in RayTracedSurface.cpp.
#define PLUTO_RT_VERTEX_STRIDE 72
#define PLUTO_RT_VERTEX_UV_OFFSET 24
#define PLUTO_RT_VERTEX_UV2_OFFSET 64
// A record's texture index when the hit uses the surface's mean instead.
#define PLUTO_RT_NO_TEXTURE 0xFFFFFFFFu
// RayTracedInstance::surface.w flags. The emission texture reads the second texture coordinates.
#define PLUTO_RT_SURFACE_EMISSION_UV2 1u
