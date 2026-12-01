using System.Numerics;

namespace PlutoGE.ScriptCore;

/// <summary>How a <see cref="FogVolumeComponent"/> combines with the fog around it.</summary>
public enum FogVolumeBlend
{
    /// <summary>Adds medium: density, colour and glow.</summary>
    Add = 0,
    /// <summary>Multiplies the density of every fog inside it by <see cref="FogVolumeComponent.Density"/>: 0 clears it.</summary>
    Multiply = 1,
}

/// <summary>The shape of a <see cref="FogVolumeComponent"/>.</summary>
public enum FogVolumeShape
{
    Box = 0,
    Ellipsoid = 1,
}

/// <summary>
/// A local fog volume (docs/FOG.md): a box or ellipsoid of <see cref="Size"/>, placed by its entity, that adds fog or
/// clears it. Every enabled volume draws, with noise and light shadows within the height fog's
/// <see cref="HeightFogComponent.VolumetricDistance"/> and smooth beyond it.
/// A Multiply volume of density 0 on a torch's entity clears the murk around whoever carries it; ease
/// <see cref="Density"/> to make a fog bank roll in or burn off.
/// </summary>
[NativeComponent("FogVolumeComponent")]
public sealed class FogVolumeComponent : RegisteredComponent
{
    internal FogVolumeComponent(uint entityId) : base(entityId)
    {
    }

    public FogVolumeShape Shape { get => GetEnum<FogVolumeShape>("Shape"); set => SetEnum("Shape", value); }

    public FogVolumeBlend Blend { get => GetEnum<FogVolumeBlend>("Blend"); set => SetEnum("Blend", value); }

    /// <summary>Unscaled size in metres; the entity's scale multiplies it.</summary>
    public Vector3 Size { get => GetVector3("Size"); set => SetVector3("Size", value); }

    /// <summary>Add: fog per metre at the core (extinction), 0 to 10. Multiply: the factor on fog density, 0 to 8.</summary>
    public float Density { get => GetFloat("Density"); set => SetFloat("Density", value); }

    /// <summary>Add: the colour of the light the fog scatters (RGB, 0 to 1).</summary>
    public Vector3 Albedo
    {
        get { var color = GetVector4("Albedo"); return new Vector3(color.X, color.Y, color.Z); }
        set => SetVector4("Albedo", new Vector4(value, 1.0f));
    }

    /// <summary>Add: forward scattering, -0.85 to 0.85.</summary>
    public float Anisotropy { get => GetFloat("Anisotropy"); set => SetFloat("Anisotropy", value); }

    /// <summary>Add: light the fog gives off by itself per metre (linear RGB times intensity).</summary>
    public Vector3 Emission { get => GetVector3("Emission"); set => SetVector3("Emission", value); }

    /// <summary>Share of the half extent over which the volume fades in from its surface, 0 to 1.</summary>
    public float EdgeFade { get => GetFloat("Edge Fade"); set => SetFloat("Edge Fade", value); }

    /// <summary>Add: density divides by e every 1/falloff metres above the volume's bottom; 0 is even.</summary>
    public float HeightFalloff { get => GetFloat("Height Falloff"); set => SetFloat("Height Falloff", value); }

    /// <summary>Add: patchiness of the density, 0 to 1.</summary>
    public float NoiseStrength { get => GetFloat("Noise Strength"); set => SetFloat("Noise Strength", value); }

    /// <summary>Add: size of the patches in metres.</summary>
    public float NoiseScale { get => GetFloat("Noise Scale"); set => SetFloat("Noise Scale", value); }
}
