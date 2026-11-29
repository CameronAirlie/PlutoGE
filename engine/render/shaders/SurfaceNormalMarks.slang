// The G-buffer normal's alpha: what deferred passes add to a pixel. Written by BasicLit.slang, read by the probe grid's
// screen-space resolve (DiffuseProbeResolve.slang) and the deferred surface lighting pass
// (DeferredSurfaceLighting.slang), which adds local lights and reflection captures.
#ifndef PLUTO_SURFACE_NORMAL_MARKS
#define PLUTO_SURFACE_NORMAL_MARKS

// What a pixel leaves to the probe grid's screen-space resolve (DiffuseProbeResolve.slang).
static const int SurfaceProbeNone = 0;
// The grid's irradiance and its reflection terms (sky occlusion, capture relighting).
static const int SurfaceProbeIrradiance = 1;
// Its reflection terms only: lightmapped surfaces, whose diffuse light comes from their texels.
static const int SurfaceProbeReflections = 2;

// The G-buffer normal's alpha marks what deferred passes add to a pixel: the probe grid (above), local lights where the
// deferred pass adds them, and reflection captures where it adds those (both DeferredSurfaceLighting.slang). Codes in
// eighths, rounded on decode, so RGBA8 keeps them:
//
//   code  alpha   probe grid     local lights   captures
//   0     0       irradiance
//   2     0.25    irradiance     deferred
//   3     0.375   reflections    deferred
//   4     0.5     reflections
//   5     0.625   none                          deferred
//   6     0.75    none           deferred
//   7     0.875   none           deferred       deferred
//   8     1       none
//
// Captures defer only on surfaces the grid leaves alone (lightmapped with sky visibility:
// render/src/DeferredSurfaceLighting.h DeferredCaptureEligible), so they never combine with a probe mark. Writers that
// know nothing of the marks write 1: nothing deferred. Code 1 is the last free one; a new deferred term beyond it needs
// a wider encoding.
float encodeSurfaceNormalMarks(int probe, bool deferredLocalLights, bool deferredCaptures = false)
{
    if (probe == SurfaceProbeIrradiance)
        return deferredLocalLights ? 0.25 : 0.0;
    if (probe == SurfaceProbeReflections)
        return deferredLocalLights ? 0.375 : 0.5;
    if (deferredCaptures)
        return deferredLocalLights ? 0.875 : 0.625;
    return deferredLocalLights ? 0.75 : 1.0;
}

int surfaceNormalMarkCode(float normalAlpha)
{
    return int(round(saturate(normalAlpha) * 8.0));
}

int surfaceProbeMark(float normalAlpha)
{
    const int code = surfaceNormalMarkCode(normalAlpha);
    return code <= 2 ? SurfaceProbeIrradiance : code <= 4 ? SurfaceProbeReflections : SurfaceProbeNone;
}

bool surfaceDefersLocalLights(float normalAlpha)
{
    const int code = surfaceNormalMarkCode(normalAlpha);
    return code == 2 || code == 3 || code == 6 || code == 7;
}

bool surfaceDefersCaptures(float normalAlpha)
{
    const int code = surfaceNormalMarkCode(normalAlpha);
    return code == 5 || code == 7;
}
#endif
