using System.Numerics;
using PlutoGE.ScriptCore.Native;

namespace PlutoGE.ScriptCore;

public sealed class LightComponent : ComponentReference
{
    internal LightComponent(uint entityId)
        : base(entityId)
    {
    }

    internal override ScriptBridge.NativeComponentType ComponentType => ScriptBridge.NativeComponentType.Light;

    public float Intensity
    {
        get => ScriptBridge.GetLightIntensity(EntityId);
        set => ScriptBridge.SetLightIntensity(EntityId, value);
    }

    public Vector3 Color
    {
        get => ScriptBridge.GetLightColor(EntityId);
        set => ScriptBridge.SetLightColor(EntityId, value);
    }

    /// <summary>
    /// Point, spot and rect lights: how much the light glows in volumetric fog, 0 to 16, times the height fog's
    /// <see cref="HeightFogComponent.LocalLightContribution"/> (docs/FOG.md). 0 keeps the light out of the fog.
    /// </summary>
    public float VolumetricScattering
    {
        get => ComponentProperties.GetFloat(EntityId, "LightComponent", "Volumetric Scattering", 1.0f);
        set => ComponentProperties.SetFloat(EntityId, "LightComponent", "Volumetric Scattering", value);
    }
}
