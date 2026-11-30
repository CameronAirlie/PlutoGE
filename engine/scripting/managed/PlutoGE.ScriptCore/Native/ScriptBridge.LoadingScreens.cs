using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;

namespace PlutoGE.ScriptCore.Native;

internal static unsafe partial class ScriptBridge
{
    // Mirrors PlutoGE::scripting::NativeLoadingScreenRequest (LoadingScreenScriptApi.h); both sides check the size.
    [StructLayout(LayoutKind.Sequential)]
    internal struct NativeLoadingScreenRequest
    {
        public int Operation;
        public int Source;
        public float MinimumDisplaySeconds;
        public int Flag;
        public nint Scene, Asset, Document, Controller, Parameters, Text;
    }

    internal const int NativeLoadingScreenRequestSize = 64;
    internal const char LoadingParameterUnitSeparator = '\x1f';
    internal const char LoadingParameterRecordSeparator = '\x1e';

    internal enum LoadingScreenOperation
    {
        LoadScene = 0,
        SetDefault = 1,
        GetParameters = 2,
        GetTargetScene = 3,
        SetKeepOpen = 4,
    }

    private static delegate* unmanaged[Cdecl]<NativeLoadingScreenRequest*, int> _controlLoadingScreens;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)], EntryPoint = "RegisterLoadingScreenApi")]
    public static int RegisterLoadingScreenApi(delegate* unmanaged[Cdecl]<NativeLoadingScreenRequest*, int> control)
    {
        if (control == null || sizeof(NativeLoadingScreenRequest) != NativeLoadingScreenRequestSize) return 0;
        _controlLoadingScreens = control;
        return 1;
    }

    /// <summary>Runs one loading screen operation. <paramref name="text"/> is the result, or the error on failure.</summary>
    internal static bool ControlLoadingScreens(LoadingScreenOperation operation, LoadingScreenOptions? screen,
                                               string? scene, bool flag, out string text)
    {
        text = "Loading screen API is unavailable.";
        if (_controlLoadingScreens == null) return false;
        var allocations = new List<nint>(6);
        nint Utf8(string? value)
        {
            if (value is null) return 0;
            var pointer = Marshal.StringToCoTaskMemUTF8(value);
            allocations.Add(pointer);
            return pointer;
        }
        try
        {
            var request = new NativeLoadingScreenRequest
            {
                Operation = (int)operation,
                Flag = flag ? 1 : 0,
                Scene = Utf8(scene),
            };
            if (screen is not null)
            {
                request.Source = (int)screen.Source;
                request.MinimumDisplaySeconds = screen.MinimumDisplaySeconds;
                request.Asset = Utf8(screen.AssetReference);
                request.Document = Utf8(screen.Document);
                request.Controller = Utf8(screen.ControllerClass);
                request.Parameters = Utf8(EncodeLoadingParameters(screen.Parameters));
            }
            bool success = _controlLoadingScreens(&request) != 0;
            text = Marshal.PtrToStringUTF8(request.Text) ?? string.Empty;
            return success;
        }
        finally
        {
            foreach (var pointer in allocations) Marshal.FreeCoTaskMem(pointer);
        }
    }

    private static string EncodeLoadingParameters(IReadOnlyDictionary<string, string> parameters)
    {
        var builder = new StringBuilder();
        foreach (var (key, value) in parameters)
        {
            if (builder.Length > 0) builder.Append(LoadingParameterRecordSeparator);
            builder.Append(key).Append(LoadingParameterUnitSeparator).Append(value);
        }
        return builder.ToString();
    }

    internal static Dictionary<string, string> DecodeLoadingParameters(string encoded)
    {
        var result = new Dictionary<string, string>(StringComparer.Ordinal);
        if (string.IsNullOrEmpty(encoded)) return result;
        foreach (var record in encoded.Split(LoadingParameterRecordSeparator))
        {
            var split = record.IndexOf(LoadingParameterUnitSeparator);
            if (split > 0) result[record[..split]] = record[(split + 1)..];
        }
        return result;
    }
}
