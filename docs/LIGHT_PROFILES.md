# Light profiles (IES)

A real lamp does not shine equally in every direction. A downlight throws a cone onto the floor, a wall washer grazes
one side, and a street lamp spreads light along the road. Manufacturers publish this distribution as an IES photometric
file (ANSI/IESNA LM-63). A light profile applies such a file to a point or spot light, so that light falls the way the
real fixture's would: scalloped light on a wall, a bright pool under a downlight, a dark ceiling above it.

Unreal ("IES Texture") and Flax ("IES Profile") support the same files.

## Using a profile

Put the `.ies` file in the project's assets and set it on a **Point Light** or **Spot Light**:

| Property | Default | Effect |
| --- | --- | --- |
| IES Profile | empty | The `.ies` asset (a `project://` reference). Empty: the light shines equally in every direction. |
| Use Profile Intensity | off | On: the light's peak intensity is the file's candela, and Intensity is ignored. Off: Intensity is the peak, and the file supplies only the shape. |

The profile is oriented by the light's transform. Its nadir (vertical angle 0, straight down for a ceiling fixture)
points along the light's forward axis, which for a spot is its beam. Horizontal angle 0 points along the light's x
(right) axis, and 90 degrees lies a quarter turn around the forward axis. So a point light used as a downlight points
its forward axis at the floor. A spot light multiplies its cone by the profile.

Lights sharing a file share one loaded profile. A reference that cannot be loaded is kept, so the scene still saves it.
The light then shines without a profile, and the reason is printed.

In C++ these are `scene::Light::profileReference`, `profile` and `useProfileIntensity`, set with
`LightComponent::SetProfile` and `SetUseProfileIntensity`. `Light::EffectiveIntensity()` is the peak intensity the
light renders with, and it also sets the light's range. For render-only use, `render::BasicPointLight::profile` takes
a `render::LightProfileBinding`: the profile, its nadir axis and its horizontal-zero axis.

## Supported files

`render::ParseIesProfile` (`render/LightProfile.h`) reads LM-63 1986, 1991, 1995 and 2002 files.

- **Photometry:** type C only, the near-universal kind for architectural and street lighting. Type A and B
  (automotive and floodlight conventions) are rejected with a message.
- **Tilt:** `TILT=NONE` and `TILT=INCLUDE`. The tilt table is read past, since it only matters for lamps mounted at an
  angle to their rating.
- **Symmetry:** horizontal angles may cover a single plane (axially symmetric), 0–90 (quadrants), 0–180 or 90–270
  (bilateral), or 0–360 (none). The rest of the sphere is mirrored from them.
- **Candela:** the file's candela multiplier, ballast factor and ballast-lamp factor all scale the values.

Malformed files are rejected with a message. That covers a missing `TILT` line, truncated tables, descending angles,
angles outside 0–180 / 0–360, and a file with no light.

## How it renders

1. **Table.** Each profile is resampled once, when loaded, into a 128 x 33 table normalised to a peak of 1
   (`BuildLightProfileTable`). Columns run from vertical angle 0 to 180 degrees, and rows from horizontal angle 0 to
   360 degrees, both ends included, so filtering wraps without a seam. The table also stores the profile's
   solid-angle mean, `meanScale`.
2. **Atlas.** Each frame the renderer gives every profiled point and spot light's profile a layer of one RGBA16F
   texture, which stacks up to 16 tables (`render/src/lighting/LightProfileAtlas.h`). A profile keeps its layer while
   it stays in use, so the texture is re-uploaded only when the set of profiles changes. A 17th distinct profile in
   one frame shines without its profile.
3. **Frame parameters.** `pointProfileAxis` and `pointProfileRight` (`SceneLightingParameters.slang`) give each local
   light's nadir, atlas layer (-1 for none) and horizontal-zero direction.
4. **Shading.** `sampleLightProfile` (`LightProfileSampling.slang`, which has no bindings) looks up the table in the
   direction from the light's centre to the receiver. BasicLit's local-light loop scales each light's attenuation by
   it. That loop serves forward, deferred and transparent surfaces, including light passing through thin surfaces.

### Passes without the table

These passes light with the light's intensity times the profile's mean. That keeps the total light they receive right,
though not its direction:

- DDGI hit shading (voxel and hardware ray-traced) and voxel cone tracing. Bounce light is diffuse and spread, so
  this is a close approximation.
- Smoke particles.
- Baked lightmaps and ambient volumes. A Mixed or Baked light's indirect light, and a Baked light's direct light, come
  from the bake.

Volumetric fog and fog volumes do not see the profile at all. Their light glow uses the light's peak intensity in
every direction. Fog reads only a fixed prefix of the frame parameters, so giving it the profile is a follow-up.

## Cost

Lights without a profile cost one uniform read per light per fragment. A profiled light costs one filtered fetch and
an `acos`/`atan2` per lit fragment. The atlas uses 540 KB of GPU memory once any profile has been used.

## Limits

- Point and spot lights only. Rectangle lights ignore profiles.
- Up to 16 distinct profiles per frame.
- Vertical resolution is 1.4 degrees and horizontal 11.25 degrees. That is enough for real fixtures, whose
  measurements are rarely finer than 2.5 and 22.5 degrees.
- `.ies` files are untyped project assets, like lightmaps. Type the `project://` reference into IES Profile; there is
  no asset picker, thumbnail or drag-and-drop for them yet.

## Tests

- `PlutoGELightProfileTests` (`tests/LightProfileTests.cpp`) checks:
  - parsing: formats, tilt, multipliers, rejected files;
  - symmetry folding for every kind;
  - the resampled table and its mean;
  - atlas layer reuse and capacity.
- `PlutoGEVulkanLightProfileTests` (`tests/LightProfileRenderingChecks.h`) checks:
  - LightComponent settings: save and load, shared loads, missing files, and the profile-intensity range;
  - a point light beside a wall, which must be:
    - even above and below with no profile;
    - dark above and half-lit below under a downlight profile;
    - lit or dark under a one-sided profile, depending on which way the light's right axis faces.
