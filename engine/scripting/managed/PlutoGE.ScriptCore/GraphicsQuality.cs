using System.Collections.Immutable;
using System.Globalization;
using System.Reflection;
using System.Text;

namespace PlutoGE.ScriptCore;

public enum GraphicsPreset { Low, Medium, High, Ultra }

/// <summary>Marks a <see cref="GraphicsQuality"/> property as the engine setting with this stable id
/// (render/GraphicsQualitySettings.h).</summary>
[AttributeUsage(AttributeTargets.Property)]
internal sealed class QualitySettingAttribute(string id) : Attribute
{
    public string Id { get; } = id;
}

/// <summary>Runtime quality ceilings, independent of scene assets and display settings.
/// Start with <see cref="GraphicsSettings.TryGetPreset"/>, customise with a record <c>with</c> expression (or
/// <see cref="With(string, double)"/> by setting id), then <see cref="GraphicsSettings.TryApplyQuality"/>.
/// Every setting's label, range and tier defaults come from <see cref="GraphicsSettings.TryGetQualitySettings"/>, so a
/// settings menu can be built from them. A property's default is "no cap".</summary>
public sealed record GraphicsQuality
{
    public bool Enabled { get; init; } = true;

    // Textures
    /// <summary>Share of material textures' resolution uploaded (0.25-1): 0.5 drops each texture's largest level, a
    /// quarter of its GPU memory. A change uploads every material texture again.</summary>
    [QualitySetting("textureDetail")] public float TextureDetail { get; init; } = 1;
    /// <summary>Anisotropic filtering ceiling for material textures: 1, 2, 4, 8 or 16.</summary>
    [QualitySetting("anisotropicFiltering")] public int AnisotropicFiltering { get; init; } = 16;

    // Geometry
    /// <summary>Mesh and terrain LOD scale (0.25-1): below 1, coarser levels of detail from nearer.</summary>
    [QualitySetting("meshDetail")] public float MeshDetail { get; init; } = 1;
    /// <summary>Share of authored draw distances (foliage, scattered props), 0.25-1.</summary>
    [QualitySetting("drawDistance")] public float DrawDistance { get; init; } = 1;
    /// <summary>Decals beyond this many metres are not drawn; 10000 draws them at any distance.</summary>
    [QualitySetting("decalDistance")] public float DecalDistance { get; init; } = 10000;

    // Shadows
    [QualitySetting("shadowResolution")] public int ShadowResolution { get; init; } = 2048;
    [QualitySetting("shadowCascades")] public int ShadowCascades { get; init; } = 4;
    [QualitySetting("shadowDistance")] public float ShadowDistance { get; init; } = 150;
    [QualitySetting("cascadedShadows")] public bool CascadedShadows { get; init; }
    /// <summary>Spot lights' virtual shadow map resolution ceiling: 512, 1024 or 2048.</summary>
    [QualitySetting("spotShadowResolution")] public int SpotShadowResolution { get; init; } = 2048;
    /// <summary>Point lights' shadow cube face size ceiling: 128, 256 or 512.</summary>
    [QualitySetting("pointShadowResolution")] public int PointShadowResolution { get; init; } = 512;
    /// <summary>Screen-space contact shadows from the sun and local lights.</summary>
    [QualitySetting("contactShadows")] public bool ContactShadows { get; init; } = true;
    /// <summary>Distant shadows: terrain and forest canopies shadow the landscape past the shadow distance.</summary>
    [QualitySetting("distantShadows")] public bool DistantShadows { get; init; } = true;
    /// <summary>Traced shadows: local lights without a shadow map stop at walls, floors and terrain.</summary>
    [QualitySetting("tracedShadows")] public bool TracedShadows { get; init; } = true;
    /// <summary>Swaying foliage sways in the sun's shadows too. Off, those shadows hold the rest pose and stay cached
    /// (much cheaper under a dense canopy) while the plants still sway.</summary>
    [QualitySetting("foliageShadowSway")] public bool FoliageShadowSway { get; init; } = true;

    // Lighting
    [QualitySetting("ambientOcclusion")] public bool AmbientOcclusion { get; init; } = true;
    /// <summary>SSAO samples per pixel ceiling, 4-32.</summary>
    [QualitySetting("ambientOcclusionSamples")] public int AmbientOcclusionSamples { get; init; } = 32;
    [QualitySetting("globalIllumination")] public bool GlobalIllumination { get; init; } = true;
    /// <summary>DDGI rays per probe ceiling, 32-256. A change restarts the probes.</summary>
    [QualitySetting("giRays")] public int GiRays { get; init; } = 256;
    /// <summary>Allows DDGI's Reflection Trace (a voxel ray per glossy pixel at half resolution).</summary>
    [QualitySetting("giReflectionTrace")] public bool GiReflectionTrace { get; init; } = true;
    /// <summary>Screen-space GI march steps ceiling, 4-32.</summary>
    [QualitySetting("ssgiSteps")] public int SsgiSteps { get; init; } = 32;
    /// <summary>Screen-space GI rays per pixel ceiling, 1-4.</summary>
    [QualitySetting("ssgiRays")] public int SsgiRays { get; init; } = 4;
    /// <summary>Retired with voxel cone traced GI; has no effect.</summary>
    [Obsolete("Voxel cone traced GI was retired (DDGI replaces it); this setting has no effect.")]
    public int VctCones { get; init; } = 6;
    /// <summary>Retired with voxel cone traced GI; has no effect.</summary>
    [Obsolete("Voxel cone traced GI was retired (DDGI replaces it); this setting has no effect.")]
    public float VctTraceResolution { get; init; } = 1;
    [QualitySetting("reflections")] public bool Reflections { get; init; } = true;
    /// <summary>Screen-space reflection march steps ceiling, 8-128.</summary>
    [QualitySetting("reflectionSteps")] public int ReflectionSteps { get; init; } = 128;
    /// <summary>A Physical Sky's Physically Based atmosphere; off, it draws with the Analytic model.</summary>
    [QualitySetting("physicallyBasedSky")] public bool PhysicallyBasedSky { get; init; } = true;
    /// <summary>Volumetric clouds. Fog is never skipped: the fog ceilings make it cheaper instead.</summary>
    [QualitySetting("volumetrics")] public bool Volumetrics { get; init; } = true;
    /// <summary>Volumetric cloud march steps ceiling, 8-128.</summary>
    [QualitySetting("cloudSteps")] public int CloudSteps { get; init; } = 128;
    /// <summary>Share of the view volumetric clouds are traced at, at most (0.25-1).</summary>
    [QualitySetting("cloudResolution")] public float CloudResolution { get; init; } = 1;

    // Fog
    /// <summary>Ceiling on the volumetric fog's march steps per pixel (4 to 64).</summary>
    [QualitySetting("fogSteps")] public int FogSteps { get; init; } = 64;
    /// <summary>Share of the view's resolution the volumetric fog is traced at, at most: 1 full, 0.5 half, 0.25 a
    /// quarter.</summary>
    [QualitySetting("fogResolution")] public float FogResolution { get; init; } = 1;
    /// <summary>Share of the fog's froxel lighting grid along each axis, at most: 0.5 lights an eighth of the
    /// froxels.</summary>
    [QualitySetting("fogFroxelDetail")] public float FogFroxelDetail { get; init; } = 1;

    // Effects
    /// <summary>Share of each particle system's emission (0.1-1): fewer particles simulated and drawn.</summary>
    [QualitySetting("particleDensity")] public float ParticleDensity { get; init; } = 1;

    // Post-processing
    /// <summary>Share of the output resolution views with TAA render at (0.5-1); TAA upsamples to the output. Views
    /// without TAA, or using DLSS, FSR 2 or FSR 3.1, render at full resolution.</summary>
    [QualitySetting("renderScale")] public float RenderScale { get; init; } = 1;
    [QualitySetting("bloom")] public bool Bloom { get; init; } = true;
    /// <summary>Bloom downsample passes ceiling, 1-8.</summary>
    [QualitySetting("bloomPasses")] public int BloomPasses { get; init; } = 8;
    [QualitySetting("depthOfField")] public bool DepthOfField { get; init; } = true;
    /// <summary>Depth of field quality ceiling: 0 Balanced, 1 High, 2 Cinematic.</summary>
    [QualitySetting("depthOfFieldQuality")] public int DepthOfFieldQuality { get; init; } = 2;
    [QualitySetting("motionBlur")] public bool MotionBlur { get; init; } = true;
    /// <summary>Motion blur quality ceiling: 0 Balanced, 1 High, 2 Cinematic.</summary>
    [QualitySetting("motionBlurQuality")] public int MotionBlurQuality { get; init; } = 2;

    // Vegetation
    /// <summary>Terrain layers may tile stochastically (each map fetched twice). Off, they tile plainly.</summary>
    [QualitySetting("terrainAntiTiling")] public bool TerrainAntiTiling { get; init; } = true;
    /// <summary>Instanced foliage detail ceiling: below 1, plants take coarser LODs and impostors from nearer.</summary>
    [QualitySetting("foliageDetail")] public float FoliageDetail { get; init; } = 1;
    /// <summary>Share of each detail grass layer's authored density.</summary>
    [QualitySetting("grassDensity")] public float GrassDensity { get; init; } = 1;
    /// <summary>Share of each detail grass layer's authored draw and LOD distances.</summary>
    [QualitySetting("grassDistance")] public float GrassDistance { get; init; } = 1;

    // Settings the engine has that this type has no property for (added since), by id. They round-trip, and
    // With/TryGetValue reach them.
    private ImmutableSortedDictionary<string, double> _other = ImmutableSortedDictionary<string, double>.Empty;

    private static readonly (PropertyInfo Property, string Id)[] Properties = typeof(GraphicsQuality)
        .GetProperties(BindingFlags.Public | BindingFlags.Instance)
        .Select(property => (property, property.GetCustomAttribute<QualitySettingAttribute>()?.Id))
        .Where(entry => entry.Id != null)
        .Select(entry => (entry.property, entry.Id!))
        .ToArray();

    /// <summary>The value of the setting with this id (true is 1), whether or not it has a property here.</summary>
    public bool TryGetValue(string id, out double value)
    {
        foreach (var (property, propertyId) in Properties)
            if (propertyId == id)
            {
                value = ToNumber(property.GetValue(this)!);
                return true;
            }
        return _other.TryGetValue(id, out value);
    }

    /// <summary>A copy with the setting with this id set to <paramref name="value"/> (for switches, nonzero is on).
    /// Unknown ids are kept and sent to the engine, which rejects them.</summary>
    public GraphicsQuality With(string id, double value)
    {
        ArgumentNullException.ThrowIfNull(id);
        var copy = this with { };
        foreach (var (property, propertyId) in Properties)
            if (propertyId == id)
            {
                property.SetValue(copy, FromNumber(property.PropertyType, value));
                return copy;
            }
        copy._other = _other.SetItem(id, value);
        return copy;
    }

    public bool Equals(GraphicsQuality? other) =>
        other is not null && Enabled == other.Enabled &&
        Properties.All(entry => Equals(entry.Property.GetValue(this), entry.Property.GetValue(other))) &&
        _other.Count == other._other.Count && _other.All(pair => other._other.TryGetValue(pair.Key, out var value) && value == pair.Value);

    public override int GetHashCode()
    {
        var hash = new HashCode();
        hash.Add(Enabled);
        foreach (var (property, _) in Properties) hash.Add(property.GetValue(this));
        foreach (var pair in _other) { hash.Add(pair.Key); hash.Add(pair.Value); }
        return hash.ToHashCode();
    }

    static double ToNumber(object value) => value switch
    {
        bool flag => flag ? 1 : 0,
        int count => count,
        float number => number,
        _ => throw new InvalidOperationException($"Unsupported quality setting type {value.GetType()}"),
    };

    static object FromNumber(Type type, double value) =>
        type == typeof(bool) ? value != 0 :
        type == typeof(int) ? (object)(int)Math.Round(value) :
        (float)value;

    static string Format(double value) => value.ToString("R", CultureInfo.InvariantCulture);

    // The engine's keyed text (FormatGraphicsQuality). Values are checked against the engine's ranges first, so a bad
    // one throws ArgumentOutOfRangeException naming the property rather than failing silently across the bridge.
    internal string ToText(IReadOnlyList<GraphicsQualitySettingInfo>? settings)
    {
        var text = new StringBuilder(Enabled ? "enabled=1" : "enabled=0");
        foreach (var (property, id) in Properties)
        {
            var value = property.GetValue(this)!;
            double number = ToNumber(value);
            var info = settings?.FirstOrDefault(setting => setting.Id == id);
            if (!double.IsFinite(number) || (info != null && (number < info.Min || number > info.Max)))
                throw new ArgumentOutOfRangeException(property.Name);
            text.Append('\t').Append(id).Append('=');
            text.Append(value switch
            {
                bool flag => flag ? "1" : "0",
                int count => count.ToString(CultureInfo.InvariantCulture),
                float single => single.ToString("R", CultureInfo.InvariantCulture),
                _ => Format(number),
            });
        }
        foreach (var (id, number) in _other)
        {
            if (!double.IsFinite(number)) throw new ArgumentOutOfRangeException(id);
            text.Append('\t').Append(id).Append('=').Append(Format(number));
        }
        return text.ToString();
    }

    internal static GraphicsQuality FromText(string text)
    {
        var quality = new GraphicsQuality();
        foreach (var entry in text.Split(['\t', '\n', ';', ' '], StringSplitOptions.RemoveEmptyEntries))
        {
            int equals = entry.IndexOf('=');
            if (equals <= 0) continue;
            var id = entry[..equals];
            if (!double.TryParse(entry[(equals + 1)..], NumberStyles.Float, CultureInfo.InvariantCulture, out var value))
                continue;
            if (id == "enabled") quality = quality with { Enabled = value != 0 };
            else quality = quality.With(id, value);
        }
        return quality;
    }
}

public enum GraphicsQualitySettingKind { Toggle, Count, Resolution, Distance, Scale, Choice }

/// <summary>One engine graphics quality setting, as settings menus show it: its stable id, label, group, kind, range,
/// built-in tier values (Low, Medium, High, Ultra), cost direction, unit, description and, for a Choice, the names of
/// its levels (index Min to Max).</summary>
public sealed record GraphicsQualitySettingInfo(
    string Id, string Label, string Group, GraphicsQualitySettingKind Kind, double Min, double Max,
    IReadOnlyList<double> TierDefaults, bool CostRisesWithValue, string Unit, string Description,
    IReadOnlyList<string> Choices)
{
    private static IReadOnlyList<GraphicsQualitySettingInfo>? s_cache;

    internal static void ResetCache() => s_cache = null;

    internal static IReadOnlyList<GraphicsQualitySettingInfo>? Load()
    {
        if (s_cache != null) return s_cache;
        if (!Native.ScriptBridge.TryDescribeGraphicsQuality(out var text)) return null;
        s_cache = Parse(text);
        return s_cache;
    }

    // DescribeGraphicsQualitySettings: tab-separated id, label, group, kind, min, max, four tiers, cost, unit,
    // description, choices joined by '|'; one setting per line.
    internal static IReadOnlyList<GraphicsQualitySettingInfo> Parse(string text)
    {
        static double Number(string value) => double.Parse(value, NumberStyles.Float, CultureInfo.InvariantCulture);
        var settings = new List<GraphicsQualitySettingInfo>();
        foreach (var line in text.Split('\n', StringSplitOptions.RemoveEmptyEntries))
        {
            var fields = line.Split('\t');
            if (fields.Length < 13) continue;
            settings.Add(new GraphicsQualitySettingInfo(
                fields[0], fields[1], fields[2],
                Enum.TryParse<GraphicsQualitySettingKind>(fields[3], out var kind) ? kind : GraphicsQualitySettingKind.Count,
                Number(fields[4]), Number(fields[5]),
                [Number(fields[6]), Number(fields[7]), Number(fields[8]), Number(fields[9])],
                fields[10] == "rises", fields[11], fields[12],
                fields.Length > 13 && fields[13].Length > 0 ? fields[13].Split('|') : []));
        }
        return settings;
    }
}
