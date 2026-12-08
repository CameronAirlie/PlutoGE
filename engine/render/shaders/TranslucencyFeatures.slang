// Translucency paths a transparent pipeline can compile out (render/src/TranslucencyFeatures.h). They work like the
// surface features (SurfaceFeatures.slang): the defaults (every path present) are the general shader, which OpenGL and
// unspecialised pipelines use, and a Vulkan transparent pipeline specialises them to its draw so that the driver
// removes absent paths and the registers they hold. A constant may only be false where the draw's own data would skip
// the path anyway, so a specialised pipeline draws the same image.
//
// Constant ids share BasicLit's namespace with SurfaceFeatures.slang (0 to 11 and 13) and take 12 and 14 upwards.
#ifndef PLUTO_TRANSLUCENCY_FEATURES_SLANG
#define PLUTO_TRANSLUCENCY_FEATURES_SLANG

// Refractive glass (MaterialConfig surface type Glass, glassParameters.x): the refracted and blurred scene behind the
// pane, its screen-space reflection trace and capture blend, absorption and the glass fog composite. Plain lit
// translucency (smoke, nets, tinted shells) never takes it, yet sized the general shader's registers for it: on GCN
// that left every blended pixel at one wave per SIMD with scratch spills.
[vk::constant_id(12)] const bool kTranslucencyRefraction = true;

// Dynamic diffuse GI (DDGIForward.slang): the frame has a probe volume that lights transparent surfaces. Without one its
// parameter block is zero and the lookup returns at once, but the general shader still holds the lookup's registers.
[vk::constant_id(14)] const bool kTranslucencyGlobalIllumination = true;

#endif
