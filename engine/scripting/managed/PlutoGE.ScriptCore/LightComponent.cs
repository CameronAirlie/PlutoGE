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
    /// Point, spot and rect lights: the most distance the light reaches, in metres; 0 is automatic (where it falls to
    /// 0.01 lux). Shortening it cuts what the light costs to shade; it never extends the automatic range
    /// (docs/physical-local-lights.md).
    /// </summary>
    public float Range
    {
        get => ComponentProperties.GetFloat(EntityId, "LightComponent", "Range (0 = Auto)", 0.0f);
        set => ComponentProperties.SetFloat(EntityId, "LightComponent", "Range (0 = Auto)", value);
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
