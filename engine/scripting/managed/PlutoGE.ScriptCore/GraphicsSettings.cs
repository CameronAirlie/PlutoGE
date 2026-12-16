namespace PlutoGE.ScriptCore;

/// <summary>Live display controls. Scene-specific graphics must be reapplied after a scene load.</summary>
public static partial class GraphicsSettings
{
    public static bool QualitySupported => Native.ScriptBridge.GraphicsQualitySupported;

    /// <summary>Every engine graphics quality setting with its label, range and tier defaults, for building settings
    /// menus. False when the engine has no quality support.</summary>
    public static bool TryGetQualitySettings(out IReadOnlyList<GraphicsQualitySettingInfo> settings)
    {
        var loaded = GraphicsQualitySettingInfo.Load();
        settings = loaded ?? [];
        return loaded != null;
    }

    public static bool TryGetPreset(GraphicsPreset preset, out GraphicsQuality quality)
    {
        if (!Enum.IsDefined(preset)) throw new ArgumentOutOfRangeException(nameof(preset));
        bool success = Native.ScriptBridge.TryGetGraphicsQuality((int)preset, out var text);
        quality = success ? GraphicsQuality.FromText(text) : new GraphicsQuality { Enabled = false };
        return success;
    }

    public static bool TryGetQuality(out GraphicsQuality quality)
    {
        bool success = Native.ScriptBridge.TryGetGraphicsQuality(-1, out var text);
        quality = success ? GraphicsQuality.FromText(text) : new GraphicsQuality { Enabled = false };
        return success;
    }

    public static bool TryApplyPreset(GraphicsPreset preset) =>
        TryGetPreset(preset, out var quality) && TryApplyQuality(quality);

    /// <summary>Applies <paramref name="quality"/>. Values outside the engine's ranges throw
    /// ArgumentOutOfRangeException naming the property; false when the engine has no quality support or refuses it.</summary>
    public static bool TryApplyQuality(GraphicsQuality quality)
    {
        ArgumentNullException.ThrowIfNull(quality);
        var text = quality.ToText(GraphicsQualitySettingInfo.Load());
        return Native.ScriptBridge.TrySetGraphicsQuality(text);
    }

    /// <summary>Restores authored scene quality without changing scene assets.</summary>
    public static bool TryResetQuality() => TryApplyQuality(new GraphicsQuality { Enabled = false });

    public static bool IsSupported => Native.ScriptBridge.DisplaySettingsSupported;
    public static bool VSyncEnabled => Native.ScriptBridge.GetDisplayVSync();
    public static bool TrySetVSync(bool enabled) => Native.ScriptBridge.SetDisplayVSync(enabled);
    /// <summary>
    /// The built game's frame rate limit in frames per second; 0 when unlimited. Starts at the project's
    /// Frame rate limit setting. The editor paces its own frames, so the limit applies to built games only.
    /// </summary>
    public static float MaxFrameRate => (float)Native.ScriptBridge.GetFrameRateLimit();
    /// <summary>
    /// Limits the frame rate (0 removes the limit). Limits are clamped to 10-1000 frames per second. Frames are
    /// started evenly and input is read after the wait, which paces more smoothly than a driver limiter.
    /// </summary>
    public static bool TrySetMaxFrameRate(float framesPerSecond)
    {
        if (!float.IsFinite(framesPerSecond) || framesPerSecond < 0) throw new ArgumentOutOfRangeException(nameof(framesPerSecond));
        return Native.ScriptBridge.SetFrameRateLimit(framesPerSecond);
    }
    /// <summary>The mode the game presents in: Off unless the display offers the requested HDR mode. Starts at the
    /// project's HDR output setting. The editor always presents in SDR.</summary>
    public static HdrOutputMode HdrOutput => (HdrOutputMode)Native.ScriptBridge.GetHdrOutput();
    /// <summary>Whether the display currently offers <paramref name="mode"/> (on Windows, Use HDR must be on). Use it
    /// to grey out an HDR option in a settings menu.</summary>
    public static bool IsHdrOutputSupported(HdrOutputMode mode)
    {
        if (!Enum.IsDefined(mode)) throw new ArgumentOutOfRangeException(nameof(mode));
        return Native.ScriptBridge.IsHdrOutputSupported((int)mode);
    }
    /// <summary>Switches HDR output. False when the display does not offer the mode; the game then presents in SDR.</summary>
    public static bool TrySetHdrOutput(HdrOutputMode mode)
    {
        if (!Enum.IsDefined(mode)) throw new ArgumentOutOfRangeException(nameof(mode));
        return Native.ScriptBridge.SetHdrOutput((int)mode);
    }
    /// <summary>Brightness of white UI and the SDR range in HDR, in nits (80-500).</summary>
    public static float HdrPaperWhiteNits => Native.ScriptBridge.TryGetHdrLuminance(out var paperWhite, out _) ? paperWhite : 200f;
    /// <summary>The brightest highlight tone mapping reaches in HDR, in nits (80-10000; at least paper white).</summary>
    public static float HdrPeakNits => Native.ScriptBridge.TryGetHdrLuminance(out _, out var peak) ? peak : 1000f;
    /// <summary>Sets the HDR brightness; values are clamped to the ranges above. For a brightness calibration screen.</summary>
    public static bool TrySetHdrBrightness(float paperWhiteNits, float peakNits)
    {
        if (!float.IsFinite(paperWhiteNits) || paperWhiteNits <= 0) throw new ArgumentOutOfRangeException(nameof(paperWhiteNits));
        if (!float.IsFinite(peakNits) || peakNits <= 0) throw new ArgumentOutOfRangeException(nameof(peakNits));
        return Native.ScriptBridge.SetHdrLuminance(paperWhiteNits, peakNits);
    }
    /// <summary>Sets the base directional shadow-map resolution for active lights in the current scene.</summary>
    public static bool TrySetDirectionalShadowResolution(int resolution)
    {
        if (resolution is < 256 or > 8192) throw new ArgumentOutOfRangeException(nameof(resolution));
        return Native.ScriptBridge.SetSceneShadowResolution(resolution);
    }
}

/// <summary>How the game presents on the display (GraphicsSettings.HdrOutput).</summary>
public enum HdrOutputMode
{
    /// <summary>Standard dynamic range.</summary>
    Off = 0,
    /// <summary>10-bit PQ Rec. 2020, the usual HDR format.</summary>
    Hdr10 = 1,
    /// <summary>16-bit linear scRGB.</summary>
    ScRgb = 2,
}
