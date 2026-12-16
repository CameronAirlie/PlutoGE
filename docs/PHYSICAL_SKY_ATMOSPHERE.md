# Physical sky atmosphere models

The Physical Sky component offers two ways to compute the daylight atmosphere. You choose one with
**Atmosphere Model** in the inspector's Atmosphere section.

| | Analytic | Physically Based |
| --- | --- | --- |
| Method | Closed-form single scattering (`PhysicalSkyModel.slang`) | Look-up tables with multiple scattering (Hillaire 2020) |
| Sunsets and twilight | Approximate, with an authored afterglow | From the air the light passes through, including the planet's shadow |
| Camera altitude | No effect | The sky darkens and the horizon drops as the camera climbs |
| Aerial perspective | None (use Height Fog) | Haze and blue tint over distant opaque surfaces |
| Cost on the Vega 8 at 1280 x 720 | 0.40 ms (sky pass) | 0.45 ms sky pass + 0.24 ms tables |
| Default | Skies saved before the setting existed | New skies |

Both models share the sun disc shape, the moon, stars, airglow, light pollution and the ground colour below the
horizon. The night sky is the same under either model (see [NIGHT_SKY.md](NIGHT_SKY.md)).

## Settings

- **Atmosphere Model.** Analytic or Physically Based.
- **Aerial Perspective** (Physically Based only). The haze between the camera and opaque surfaces, in kilometres
  of air per kilometre of world: 1 treats a world unit as a metre. Raise it to make a small world read as larger;
  0 turns it off. The table covers 32 km of air, so the effect stops growing past 32 km divided by the scale; the
  inspector shows that distance.
- **Rayleigh, Mie, Mie Anisotropy, Ozone.** These scale Earth's air (Rayleigh), haze (Mie) and ozone under both
  models. The Physically Based model uses Earth's measured coefficients times these strengths.
- **Ground Color.** The sky below the horizon where no geometry covers it.

**Graphics quality > Physically based sky** (`GraphicsQuality::physicallyBasedSky`, `PhysicallyBasedSky` in C#) is a
player ceiling: off (the Low tier), Physically Based skies draw with the Analytic model and no aerial perspective.

Switching models keeps a scene's exposure. `PLUTO_ATMOSPHERE_LUMINANCE_SCALE` (`AtmosphereConfig.h`) makes the zenith
of a 40 degree sun about as bright under both models. The Physically Based horizon is brighter and whiter than the
analytic one, as real skies are.

## How it renders

`AtmosphereLuts` (`src/atmosphere/AtmosphereLuts.h`) draws four tables with `AtmosphereLuts.slang` before the sky's
lighting atlas:

1. **Transmittance**, 256 x 64. Light reaching the top of the atmosphere, by altitude and zenith angle.
2. **Multiple scattering**, 32 x 32. Higher-order scattering as an isotropic source, by altitude and sun angle.
3. **Sky view**, 192 x 108. The sky from the camera's altitude, by view zenith and azimuth from the sun.
4. **Aerial perspective**, 32 slices of 32 x 32, side by side. In-scattering and transmittance from the camera to
   each slice's distance, along the camera's rays.

The transmittance and multiple scattering tables redraw only when Rayleigh, Mie, Mie Anisotropy or Ozone change. The
sky view and aerial perspective tables redraw every frame.

The sky pass (`PhysicalSky.slang atmosphereMain`) reads the sky view table for the sky. It reads the transmittance
table for the sun disc and the aerial perspective table for opaque pixels. The sky lighting atlas
(`SkyQuadrature.slang`) reads the same sky view table, so surface ambient light, reflections, fog sky light and the
horizon haze follow the Physically Based sky. The atlas refilters when the camera moves 25 m up or down.

The planet is centred below the world origin: y = 0 is sea level, and altitude is the camera's world height in
metres. The aerial perspective march does not stop at the planet's surface. Scenes often place geometry below y = 0,
so samples there are held at ground level.

## Limits

- Some paths still use the analytic sky, which the inspector tooltip notes:
  - light probe, lightmap and probe bakes (CPU, `PhysicalSkyModel.cpp`);
  - DDGI and ray-traced reflection misses;
  - the ocean's sky reflection;
  - volumetric clouds' lighting.

  Their zenith matches the Physically Based sky. Near the horizon the Physically Based sky is brighter.
- Mirror-like surface reflections (roughness below 0.045) normally evaluate the analytic sky exactly. Under the
  Physically Based model they read the lighting atlas's sharpest level (64 x 64 per face) instead.
- The aerial perspective applies to opaque surfaces only. Transparent surfaces take the haze of whatever is behind
  them.
- One set of tables serves each renderer. A frame that renders several views with different camera heights uses the
  last view's sky view table for all of them.

## Tests

`PlutoGEVulkanAtmosphereTests` (`tests/AtmosphereChecks.h`, `PlutoGEVulkanRhiTests --atmosphere`) checks:

- a blue zenith;
- a brighter, paler horizon;
- zenith brightness matched to the analytic model;
- a red sunset horizon;
- a sky that darkens at 25 km;
- aerial perspective that hazes a dark wall and grows with distance;
- a sky-lit panel that dims at altitude, through the lighting atlas.

It also reports the GPU cost. `ComponentRegistryTests` checks that old skies load as Analytic and that
single-property loads leave the model unchanged.
