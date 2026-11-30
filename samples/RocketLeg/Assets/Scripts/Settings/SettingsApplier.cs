using System;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts.Settings;

/// <summary>
/// Pushes <see cref="GameSettings"/> into the engine. Hosts without a feature (the editor ignores fullscreen and
/// frame limits; a headless server has no graphics) simply decline those calls.
/// </summary>
public static class SettingsApplier
{
    public static void Apply(GameSettings settings)
    {
        ApplyGraphics(settings);
        ApplyDisplay(settings);
        Audio.OutputVolume = Math.Clamp(settings.MasterVolume, 0.0f, 1.0f);
    }

    /// <summary>The engine preset behind a quality level; scene default and custom build on High.</summary>
    public static GraphicsPreset PresetFor(QualityLevel level) => level switch
    {
        QualityLevel.Low => GraphicsPreset.Low,
        QualityLevel.Medium => GraphicsPreset.Medium,
        QualityLevel.Ultra => GraphicsPreset.Ultra,
        _ => GraphicsPreset.High,
    };

    /// <summary>
    /// Chooses a quality level. A named preset also copies its options into the detail settings, as choosing it in
    /// the menu does; Default and Custom leave the details as they are.
    /// </summary>
    public static void LoadPreset(GameSettings settings, QualityLevel level)
    {
        settings.Quality = level;
        if (level is QualityLevel.SceneDefault or QualityLevel.Custom) return;
        if (!GraphicsSettings.QualitySupported || !GraphicsSettings.TryGetPreset(PresetFor(level), out var preset)) return;
        settings.ShadowQuality = (int)PresetFor(level);
        settings.AmbientOcclusion = preset.AmbientOcclusion;
        settings.GlobalIllumination = preset.GlobalIllumination;
        settings.Reflections = preset.Reflections;
        settings.Volumetrics = preset.Volumetrics;
        settings.Bloom = preset.Bloom;
        settings.MotionBlur = preset.MotionBlur;
        settings.DepthOfField = preset.DepthOfField;
        settings.ContactShadows = preset.ContactShadows;
    }

    private static void ApplyGraphics(GameSettings settings)
    {
        if (GraphicsSettings.QualitySupported)
        {
            if (settings.Quality == QualityLevel.SceneDefault)
            {
                GraphicsSettings.TryResetQuality();
            }
            else if (GraphicsSettings.TryGetPreset(PresetFor(settings.Quality), out var quality))
            {
                var shadows = GraphicsSettings.TryGetPreset((GraphicsPreset)Math.Clamp(settings.ShadowQuality, 0, 3), out var shadowPreset)
                    ? shadowPreset : quality;
                GraphicsSettings.TryApplyQuality(quality with
                {
                    ShadowResolution = shadows.ShadowResolution,
                    ShadowCascades = shadows.ShadowCascades,
                    ShadowDistance = shadows.ShadowDistance,
                    AmbientOcclusion = settings.AmbientOcclusion,
                    GlobalIllumination = settings.GlobalIllumination,
                    Reflections = settings.Reflections,
                    Volumetrics = settings.Volumetrics,
                    Bloom = settings.Bloom,
                    MotionBlur = settings.MotionBlur,
                    DepthOfField = settings.DepthOfField,
                    ContactShadows = settings.ContactShadows,
                });
            }
        }

        if (GraphicsSettings.UpscalerSettingsSupported)
        {
            if (SettingsCatalog.FindUpscaler(settings.Upscaler) is { Settings: { } upscaler }) GraphicsSettings.TrySetUpscaler(upscaler);
            else GraphicsSettings.TryResetUpscaler();
        }
    }

    private static void ApplyDisplay(GameSettings settings)
    {
        if (GraphicsSettings.IsSupported)
        {
            GraphicsSettings.TrySetVSync(settings.VSync);
            GraphicsSettings.TrySetMaxFrameRate(Math.Max(settings.FrameRateLimit, 0));
        }
        if (Application.Fullscreen != settings.Fullscreen) Application.Fullscreen = settings.Fullscreen;
    }
}
