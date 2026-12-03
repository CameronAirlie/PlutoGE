using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using PlutoGE.ScriptCore;

// The graphics quality bridge: keyed UTF-8 text both ways, with the engine's setting descriptions (ranges, tiers) for
// validation and settings menus. The native side is mocked here; PlutoGEGraphicsQualityTests covers the engine's
// formatter and parser.
unsafe class Program
{
    const string Description =
        "shadowDistance\tDistance ceiling\tShadows\tDistance\t1\t10000\t40\t80\t150\t300\trises\t\tCaps shadow distance.\n" +
        "fogSteps\tMarch steps\tFog\tCount\t4\t64\t8\t12\t64\t64\trises\t\tCaps fog steps.\n" +
        "fogResolution\tTrace resolution\tFog\tScale\t0.25\t1\t0.25\t0.5\t1\t1\trises\t\tCaps fog resolution.\n" +
        "grassDistance\tGrass distance\tVegetation\tScale\t0.25\t1\t0.5\t0.75\t1\t1\trises\t\tGrass distance share.\n" +
        "anisotropicFiltering\tAnisotropic filtering\tTextures\tResolution\t1\t16\t2\t4\t8\t16\trises\tx\tAniso.\t\n" +
        "motionBlurQuality\tMotion blur quality\tPost-processing\tChoice\t0\t2\t0\t0\t1\t2\trises\t\tLevels.\tBalanced|High|Cinematic\n";
    const string LowPreset =
        "enabled=1\tshadowResolution=512\tshadowCascades=1\tshadowDistance=40\tcascadedShadows=1\tglobalIllumination=0\t" +
        "foliageDetail=0.6\tgrassDensity=0.4\tgrassDistance=0.5\tcontactShadows=0\tfogSteps=8\tfogResolution=0.25\t" +
        "anisotropicFiltering=2\tfutureSetting=3";
    static string current = "enabled=0";
    static int writes;

    static int Copy(string text, byte* buffer, int capacity)
    {
        var bytes = Encoding.UTF8.GetBytes(text);
        if (buffer != null && capacity >= bytes.Length) Marshal.Copy(bytes, 0, (IntPtr)buffer, bytes.Length);
        return bytes.Length;
    }
    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static int Describe(byte* buffer, int capacity) => Copy(Description, buffer, capacity);
    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static int Get(int preset, byte* buffer, int capacity) => Copy(preset < 0 ? current : LowPreset, buffer, capacity);
    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static int Set(byte* text, int length)
    {
        current = Encoding.UTF8.GetString(text, length);
        writes++;
        return 1;
    }
    static void Check(bool value, string message) { if (!value) throw new Exception("Graphics bridge contract failed: " + message); }
    static void Throws(Action action, string message)
    {
        try { action(); }
        catch (ArgumentOutOfRangeException) { return; }
        throw new Exception("Accepted " + message);
    }

    static void Main()
    {
        Check(!GraphicsSettings.QualitySupported && !GraphicsSettings.TryApplyPreset(GraphicsPreset.Low), "unsupported");
        Check(!GraphicsSettings.TryGetQualitySettings(out var none) && none.Count == 0, "settings without a bridge");
        var bridge = typeof(GraphicsSettings).Assembly.GetType("PlutoGE.ScriptCore.Native.ScriptBridge")!;
        var method = bridge.GetMethod("RegisterGraphicsQualityApi", BindingFlags.Public | BindingFlags.Static)!;
        var register = (delegate* unmanaged[Cdecl]<nint, nint, nint, int>)method.MethodHandle.GetFunctionPointer();
        Check(register(0, 0, 0) == 0, "null registration");
        Check(register((nint)(delegate* unmanaged[Cdecl]<byte*, int, int>)&Describe,
            (nint)(delegate* unmanaged[Cdecl]<int, byte*, int, int>)&Get,
            (nint)(delegate* unmanaged[Cdecl]<byte*, int, int>)&Set) == 1, "registration");

        // Descriptions for settings menus.
        Check(GraphicsSettings.TryGetQualitySettings(out var settings) && settings.Count == 6, "descriptions");
        var blur = settings.Single(setting => setting.Id == "motionBlurQuality");
        Check(blur.Kind == GraphicsQualitySettingKind.Choice && blur.Choices.SequenceEqual(["Balanced", "High", "Cinematic"]) &&
              settings.Single(setting => setting.Id == "fogSteps").Choices.Count == 0, "choices");
        var steps = settings.Single(setting => setting.Id == "fogSteps");
        Check(steps.Label == "March steps" && steps.Group == "Fog" && steps.Kind == GraphicsQualitySettingKind.Count &&
              steps.Min == 4 && steps.Max == 64 && steps.TierDefaults.SequenceEqual([8.0, 12, 64, 64]) &&
              steps.CostRisesWithValue, "fogSteps description");
        Check(settings.Single(setting => setting.Id == "anisotropicFiltering").Unit == "x", "unit");

        // Presets parse by id; settings without a property (added to the engine since) keep their values.
        Check(GraphicsSettings.TryGetPreset(GraphicsPreset.Low, out var low), "preset");
        Check(low.Enabled && low.CascadedShadows && !low.GlobalIllumination && low.ShadowResolution == 512, "preset flags");
        Check(low.FoliageDetail == 0.6f && low.GrassDensity == 0.4f && low.GrassDistance == 0.5f && !low.ContactShadows, "preset floats");
        Check(low.FogSteps == 8 && low.FogResolution == 0.25f && low.AnisotropicFiltering == 2, "new settings");
        Check(low.TextureDetail == 1 && low.ParticleDensity == 1, "absent entries keep the no-cap default");
        Check(low.TryGetValue("futureSetting", out var future) && future == 3, "unknown setting kept");
        Check(low.TryGetValue("shadowDistance", out var distance) && distance == 40, "lookup by id");

        // Generic and typed edits agree.
        Check(low.With("grassDensity", 0.25) == (low with { GrassDensity = 0.25f }), "With by id");
        Check(low.With("bloom", 1).Bloom && !low.With("bloom", 0).Bloom, "With on a switch");

        var custom = low with { Reflections = true, ShadowDistance = 55, Bloom = true, ContactShadows = true, GrassDensity = 0.25f,
            FogSteps = 12, FogResolution = 0.5f };
        Check(GraphicsSettings.TryApplyQuality(custom), "apply");
        Check(current.StartsWith("enabled=1\t") && current.Contains("\tshadowDistance=55\t") && current.Contains("\tfogSteps=12\t") &&
              current.Contains("\treflections=1\t") && current.Contains("\tgrassDensity=0.25\t") && current.Contains("\tfutureSetting=3"),
              "applied text: " + current);
        Check(GraphicsSettings.TryGetQuality(out var read) && read == custom, "round trip");

        int before = writes;
        Throws(() => GraphicsSettings.TryApplyQuality(custom with { ShadowDistance = float.NaN }), "NaN");
        Throws(() => GraphicsSettings.TryApplyQuality(custom with { GrassDistance = 1.5f }), "grass distance above 1");
        Throws(() => GraphicsSettings.TryApplyQuality(custom with { FogSteps = 2 }), "2 fog steps");
        Throws(() => GraphicsSettings.TryApplyQuality(custom with { FogResolution = 0.1f }), "fog resolution 0.1");
        Throws(() => GraphicsSettings.TryApplyPreset((GraphicsPreset)99), "invalid enum");
        Check(writes == before, "rejected values crossed the bridge");
        Check(GraphicsSettings.TryResetQuality() && current.StartsWith("enabled=0"), "reset");
        Console.WriteLine("PASS: quality bridge text, descriptions, unknown settings, by-id edits, custom roundtrip, validation and reset");
    }
}
