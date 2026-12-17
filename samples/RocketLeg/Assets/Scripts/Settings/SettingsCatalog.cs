using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts.Settings;

/// <summary>One row on the settings screen: what it is called, where it lives and whether this machine offers it.</summary>
public abstract class SettingDefinition
{
    protected SettingDefinition(string category, string label)
    {
        Category = category;
        Label = label;
    }

    public string Category { get; }
    public string Label { get; }
    public Func<bool> IsAvailable { get; init; } = () => true;
}

public sealed class ToggleSetting : SettingDefinition
{
    public ToggleSetting(string category, string label, Func<GameSettings, bool> get, Action<GameSettings, bool> set)
        : base(category, label)
    {
        Get = get;
        Set = set;
    }

    public Func<GameSettings, bool> Get { get; }
    public Action<GameSettings, bool> Set { get; }
}

public sealed class ChoiceSetting : SettingDefinition
{
    public ChoiceSetting(string category, string label, Func<string[]> options, Func<GameSettings, int> get,
                         Action<GameSettings, int> set)
        : base(category, label)
    {
        Options = options;
        Get = get;
        Set = set;
    }

    /// <summary>Evaluated when the screen is built, so options can depend on the machine (supported upscalers).</summary>
    public Func<string[]> Options { get; }
    public Func<GameSettings, int> Get { get; }
    public Action<GameSettings, int> Set { get; }
}

public sealed class SliderSetting : SettingDefinition
{
    public SliderSetting(string category, string label, float minimum, float maximum, Func<GameSettings, float> get,
                         Action<GameSettings, float> set, Func<float, string> format)
        : base(category, label)
    {
        Minimum = minimum;
        Maximum = maximum;
        Get = get;
        Set = set;
        Format = format;
    }

    public float Minimum { get; }
    public float Maximum { get; }
    public bool WholeNumbers { get; init; }
    public Func<GameSettings, float> Get { get; }
    public Action<GameSettings, float> Set { get; }
    public Func<float, string> Format { get; }
}

/// <summary>An upscaler choice: a stable key (what is saved), its label and engine settings (null keeps the project's).</summary>
public sealed record UpscalerOption(string Key, string Label, UpscalerSettings? Settings)
{
    public bool IsSupported => Settings is not { } settings || settings.Technology == TemporalUpscaler.None ||
                               GraphicsSettings.GetUpscalerSupport(settings.Technology).Supported;
}

/// <summary>
/// Every player-facing setting, grouped into the screen's tabs. The settings screen is generated from this list, so
/// a new option is one entry here (plus a property on <see cref="GameSettings"/>).
/// </summary>
public static class SettingsCatalog
{
    public const string Graphics = "GRAPHICS";
    public const string Display = "DISPLAY";
    public const string Audio = "AUDIO";
    public const string Camera = "CAMERA";
    public const string Gameplay = "GAMEPLAY";

    private static readonly QualityLevel[] QualityLevels =
        { QualityLevel.SceneDefault, QualityLevel.Low, QualityLevel.Medium, QualityLevel.High, QualityLevel.Ultra, QualityLevel.Custom };

    private static readonly int[] FrameRates = { 0, 30, 60, 120, 144, 165, 240 };

    public static readonly IReadOnlyList<UpscalerOption> Upscalers = new UpscalerOption[]
    {
        new("default", "PROJECT DEFAULT", null),
        new("off", "OFF (NATIVE + TAA)", UpscalerSettings.Off),
        new("fsr2-quality", "FSR 2  QUALITY", new UpscalerSettings(TemporalUpscaler.Fsr2, UpscalerQuality.Quality)),
        new("fsr2-balanced", "FSR 2  BALANCED", new UpscalerSettings(TemporalUpscaler.Fsr2, UpscalerQuality.Balanced)),
        new("fsr2-performance", "FSR 2  PERFORMANCE", new UpscalerSettings(TemporalUpscaler.Fsr2, UpscalerQuality.Performance)),
        new("fsr3-quality", "FSR 3.1  QUALITY", new UpscalerSettings(TemporalUpscaler.Fsr3, UpscalerQuality.Quality)),
        new("fsr3-balanced", "FSR 3.1  BALANCED", new UpscalerSettings(TemporalUpscaler.Fsr3, UpscalerQuality.Balanced)),
        new("fsr3-performance", "FSR 3.1  PERFORMANCE", new UpscalerSettings(TemporalUpscaler.Fsr3, UpscalerQuality.Performance)),
        new("dlss-quality", "DLSS  QUALITY", new UpscalerSettings(TemporalUpscaler.Dlss, UpscalerQuality.Quality)),
        new("dlss-balanced", "DLSS  BALANCED", new UpscalerSettings(TemporalUpscaler.Dlss, UpscalerQuality.Balanced)),
        new("dlss-performance", "DLSS  PERFORMANCE", new UpscalerSettings(TemporalUpscaler.Dlss, UpscalerQuality.Performance)),
        new("dlaa", "DLAA", new UpscalerSettings(TemporalUpscaler.Dlss, UpscalerQuality.NativeAntiAliasing)),
    };

    public static readonly IReadOnlyList<string> Categories = new[] { Graphics, Display, Audio, Camera, Gameplay };

    public static readonly IReadOnlyList<SettingDefinition> All = new SettingDefinition[]
    {
        new ChoiceSetting(Graphics, "QUALITY", () => QualityLevels.Select(QualityLabel).ToArray(),
                          settings => Array.IndexOf(QualityLevels, settings.Quality),
                          (settings, index) => SettingsApplier.LoadPreset(settings, QualityLevels[Math.Clamp(index, 0, QualityLevels.Length - 1)]))
            { IsAvailable = () => GraphicsSettings.QualitySupported },
        new ChoiceSetting(Graphics, "SHADOWS", () => new[] { "LOW", "MEDIUM", "HIGH", "ULTRA" },
                          settings => Math.Clamp(settings.ShadowQuality, 0, 3), Custom<int>((settings, index) => settings.ShadowQuality = index))
            { IsAvailable = () => GraphicsSettings.QualitySupported },
        Detail("AMBIENT OCCLUSION", settings => settings.AmbientOcclusion, (settings, on) => settings.AmbientOcclusion = on),
        Detail("GLOBAL ILLUMINATION", settings => settings.GlobalIllumination, (settings, on) => settings.GlobalIllumination = on),
        Detail("REFLECTIONS", settings => settings.Reflections, (settings, on) => settings.Reflections = on),
        Detail("VOLUMETRIC LIGHTING", settings => settings.Volumetrics, (settings, on) => settings.Volumetrics = on),
        Detail("CONTACT SHADOWS", settings => settings.ContactShadows, (settings, on) => settings.ContactShadows = on),
        Detail("BLOOM", settings => settings.Bloom, (settings, on) => settings.Bloom = on),
        Detail("MOTION BLUR", settings => settings.MotionBlur, (settings, on) => settings.MotionBlur = on),
        Detail("DEPTH OF FIELD", settings => settings.DepthOfField, (settings, on) => settings.DepthOfField = on),
        new ToggleSetting(Graphics, "PITCH GRASS", settings => settings.PitchGrass, (settings, on) => settings.PitchGrass = on),
        new ChoiceSetting(Graphics, "UPSCALING", () => SupportedUpscalers().Select(option => option.Label).ToArray(),
                          settings => Math.Max(SupportedUpscalers().FindIndex(option => option.Key == settings.Upscaler), 0),
                          (settings, index) => settings.Upscaler = SupportedUpscalers().ElementAtOrDefault(index)?.Key ?? "default")
            { IsAvailable = () => GraphicsSettings.UpscalerSettingsSupported },

        new ToggleSetting(Display, "FULLSCREEN", settings => settings.Fullscreen, (settings, on) => settings.Fullscreen = on),
        new ToggleSetting(Display, "VSYNC", settings => settings.VSync, (settings, on) => settings.VSync = on)
            { IsAvailable = () => GraphicsSettings.IsSupported },
        new ChoiceSetting(Display, "FRAME RATE LIMIT",
                          () => FrameRates.Select(rate => rate == 0 ? "UNLIMITED" : $"{rate} FPS").ToArray(),
                          settings => Math.Max(Array.IndexOf(FrameRates, settings.FrameRateLimit), 0),
                          (settings, index) => settings.FrameRateLimit = FrameRates[Math.Clamp(index, 0, FrameRates.Length - 1)])
            { IsAvailable = () => GraphicsSettings.IsSupported },

        new SliderSetting(Audio, "MASTER VOLUME", 0.0f, 100.0f, settings => settings.MasterVolume * 100.0f,
                          (settings, value) => settings.MasterVolume = value / 100.0f, value => $"{value:0}%")
            { WholeNumbers = true, IsAvailable = () => PlutoGE.ScriptCore.Audio.OutputVolumeSupported },

        new SliderSetting(Camera, "FIELD OF VIEW", 60.0f, 110.0f, settings => settings.FieldOfView,
                          (settings, value) => settings.FieldOfView = value,
                          value => value.ToString("0", CultureInfo.InvariantCulture) + "°") { WholeNumbers = true },
        new SliderSetting(Camera, "DISTANCE", 5.0f, 14.0f, settings => settings.CameraDistance,
                          (settings, value) => settings.CameraDistance = value, Metres),
        new SliderSetting(Camera, "HEIGHT", 1.2f, 6.0f, settings => settings.CameraHeight,
                          (settings, value) => settings.CameraHeight = value, Metres),
        new SliderSetting(Camera, "ANGLE", -12.0f, 4.0f, settings => settings.CameraAngle,
                          (settings, value) => settings.CameraAngle = value,
                          value => value.ToString("0", CultureInfo.InvariantCulture) + "°") { WholeNumbers = true },
        new SliderSetting(Camera, "STIFFNESS", 0.0f, 1.0f, settings => settings.CameraStiffness,
                          (settings, value) => settings.CameraStiffness = value, Decimal),
        new SliderSetting(Camera, "SWIVEL SPEED", 1.0f, 10.0f, settings => settings.CameraSwivelSpeed,
                          (settings, value) => settings.CameraSwivelSpeed = value, Decimal),
        new SliderSetting(Camera, "TRANSITION SPEED", 0.5f, 3.0f, settings => settings.CameraTransitionSpeed,
                          (settings, value) => settings.CameraTransitionSpeed = value, Decimal),
        new ChoiceSetting(Camera, "BALL CAM BUTTON", () => new[] { "TOGGLE", "HOLD" },
                          settings => (int)settings.BallCamMode,
                          (settings, index) => settings.BallCamMode = index == 1 ? BallCamMode.Hold : BallCamMode.Toggle),
        new ToggleSetting(Camera, "BALL CAM ON AT KICKOFF", settings => settings.BallCamByDefault,
                          (settings, on) => settings.BallCamByDefault = on),
        new ToggleSetting(Camera, "CAMERA SHAKE", settings => settings.CameraShake,
                          (settings, on) => settings.CameraShake = on),
        new ToggleSetting(Gameplay, "SHOW CONTROLS AT START", settings => settings.ShowControlsOnStart,
                          (settings, on) => settings.ShowControlsOnStart = on),
    };

    private static string Metres(float value) => value.ToString("0.0", CultureInfo.InvariantCulture) + " M";

    private static string Decimal(float value) => value.ToString("0.00", CultureInfo.InvariantCulture);

    public static UpscalerOption? FindUpscaler(string key) => Upscalers.FirstOrDefault(option => option.Key == key);

    private static List<UpscalerOption> SupportedUpscalers() => Upscalers.Where(option => option.IsSupported).ToList();

    private static string QualityLabel(QualityLevel level) => level == QualityLevel.SceneDefault ? "DEFAULT" : level.ToString().ToUpperInvariant();

    /// <summary>A graphics detail toggle: changing it turns a preset into Custom.</summary>
    private static ToggleSetting Detail(string label, Func<GameSettings, bool> get, Action<GameSettings, bool> set) =>
        new(Graphics, label, get, Custom(set)) { IsAvailable = () => GraphicsSettings.QualitySupported };

    private static Action<GameSettings, T> Custom<T>(Action<GameSettings, T> set) => (settings, value) =>
    {
        set(settings, value);
        settings.Quality = QualityLevel.Custom;
    };
}
