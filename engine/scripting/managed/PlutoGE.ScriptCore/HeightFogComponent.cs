using System.Numerics;

namespace PlutoGE.ScriptCore;

/// <summary>
/// The scene's global height fog (docs/FOG.md). The first enabled height fog on an active entity draws the fog, and it
/// overrides fog on the camera's post-process preset. The entity's world height is the fog's base: move the entity to
/// raise or lower the fog, and change <see cref="Density"/> to thicken or clear it, for example from a day cycle or a
/// weather script. Changes reach the next frame. <see cref="FogVolumeComponent"/> shapes the fog locally.
/// </summary>
[NativeComponent("HeightFogComponent")]
public sealed class HeightFogComponent : RegisteredComponent
{
    internal HeightFogComponent(uint entityId) : base(entityId)
    {
    }

    /// <summary>Fog per metre at and below the entity's height (extinction). 0 leaves only the horizon haze.</summary>
    public float Density { get => GetFloat("Density"); set => SetFloat("Density", value); }

    /// <summary>How fast the fog thins with height: density divides by e every 1/falloff metres. 0 is even fog.</summary>
    public float HeightFalloff { get => GetFloat("Height Falloff"); set => SetFloat("Height Falloff", value); }

    /// <summary>Scales how much the fog hides the scene, 0 to 1. 1 is physical.</summary>
    public float MaxOpacity { get => GetFloat("Max Opacity"); set => SetFloat("Max Opacity", value); }

    /// <summary>Tint of the light the fog scatters, and of the horizon haze (RGB, 0 to 1).</summary>
    public Vector3 Color
    {
        get { var color = GetVector4("Color"); return new Vector3(color.X, color.Y, color.Z); }
        set => SetVector4("Color", new Vector4(value, 1.0f));
    }

    /// <summary>The fog's albedo: 0 is dark, absorbing smoke; 1 is bright mist.</summary>
    public float Scattering { get => GetFloat("Scattering"); set => SetFloat("Scattering", value); }

    /// <summary>Forward scattering, -0.85 to 0.85: above 0 the fog glows looking toward lights.</summary>
    public float Anisotropy { get => GetFloat("Anisotropy"); set => SetFloat("Anisotropy", value); }

    /// <summary>Sky light the fog scatters.</summary>
    public float AmbientContribution { get => GetFloat("Ambient Contribution"); set => SetFloat("Ambient Contribution", value); }

    /// <summary>
    /// With DDGI, 0 to 1: how far the probes' light (the sky they see and the light surfaces bounce) replaces the open
    /// sky's, so fog in shade and indoors is as dark as the place it fills. 0 lights all fog with the open sky.
    /// </summary>
    public float SkyOcclusion { get => GetFloat("Sky Occlusion"); set => SetFloat("Sky Occlusion", value); }

    /// <summary>
    /// Where no DDGI probe covers the fog, 0 to 1: the share of its sky light the sun's shadow takes away. 0 is off.
    /// </summary>
    public float ShadowSkyOcclusion
    {
        get => GetFloat("Shadow Sky Occlusion");
        set => SetFloat("Shadow Sky Occlusion", value);
    }

    /// <summary>Sunlight the fog scatters, light shafts included.</summary>
    public float DirectionalContribution
    {
        get => GetFloat("Directional Contribution");
        set => SetFloat("Directional Contribution", value);
    }

    /// <summary>Light from point, spot and area lights the fog scatters (each light's Volumetric Scattering scales its own).</summary>
    public float LocalLightContribution
    {
        get => GetFloat("Local Light Contribution");
        set => SetFloat("Local Light Contribution", value);
    }

    /// <summary>Strength of the distant aerial haze, 0 to 4, independent of <see cref="Density"/>.</summary>
    public float HorizonHaze { get => GetFloat("Horizon Haze"); set => SetFloat("Horizon Haze", value); }

    /// <summary>How high the haze reaches, in metres: it thins by e every this many metres above the base height.</summary>
    public float HazeHeight { get => GetFloat("Haze Height"); set => SetFloat("Haze Height", value); }

    /// <summary>How far you see through the haze at the base height, in metres: at a <see cref="HorizonHaze"/> of 1
    /// it hides 95% of what lies this far away.</summary>
    public float HazeDistance { get => GetFloat("Haze Distance"); set => SetFloat("Haze Distance", value); }

    /// <summary>Patchiness of the fog, 0 to 1; the average density stays the same.</summary>
    public float NoiseStrength { get => GetFloat("Noise Strength"); set => SetFloat("Noise Strength", value); }

    /// <summary>Size of the fog's patches, in metres.</summary>
    public float NoiseScale { get => GetFloat("Noise Scale"); set => SetFloat("Noise Scale", value); }

    /// <summary>Drift of the patches along X and Z, in metres per second.</summary>
    public Vector2 NoiseWind { get => GetVector2("Noise Wind"); set => SetVector2("Noise Wind", value); }

    /// <summary>Haze under forest canopies, 0 to 1: a share of the canopy's own density, so denser woods hold thicker haze.
    /// Needs the directional light's distant canopy shadows. 0 turns it off.</summary>
    public float ForestHaze { get => GetFloat("Forest Haze"); set => SetFloat("Forest Haze", value); }

    /// <summary>Metres below the canopy's top over which the forest haze thins to nothing.</summary>
    public float ForestHazeFade { get => GetFloat("Forest Haze Fade"); set => SetFloat("Forest Haze Fade", value); }

    /// <summary>Metres from the camera within which shadows, noise and shadowed light glow shape the fog; beyond it the fog,
    /// fog volumes and light glow continue smooth.</summary>
    public float VolumetricDistance { get => GetFloat("Volumetric Distance"); set => SetFloat("Volumetric Distance", value); }
}
