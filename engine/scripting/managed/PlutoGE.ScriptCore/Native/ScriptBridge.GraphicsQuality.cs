using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;

namespace PlutoGE.ScriptCore.Native;

// Graphics quality crosses the bridge as keyed UTF-8 text ("enabled=1\tshadowResolution=2048\t..."), the engine's
// FormatGraphicsQuality form, so neither side depends on the other's setting order or count.
internal static unsafe partial class ScriptBridge
{
    private static delegate* unmanaged[Cdecl]<byte*, int, int> _describeGraphicsQuality;
    private static delegate* unmanaged[Cdecl]<int, byte*, int, int> _getGraphicsQuality;
    private static delegate* unmanaged[Cdecl]<byte*, int, int> _setGraphicsQuality;
    internal static bool GraphicsQualitySupported =>
        _describeGraphicsQuality != null && _getGraphicsQuality != null && _setGraphicsQuality != null;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)], EntryPoint = "RegisterGraphicsQualityApi")]
    public static int RegisterGraphicsQualityApi(delegate* unmanaged[Cdecl]<byte*, int, int> describe,
        delegate* unmanaged[Cdecl]<int, byte*, int, int> get, delegate* unmanaged[Cdecl]<byte*, int, int> set)
    {
        if (describe == null || get == null || set == null) return 0;
        _describeGraphicsQuality = describe;
        _getGraphicsQuality = get;
        _setGraphicsQuality = set;
        GraphicsQualitySettingInfo.ResetCache();
        return 1;
    }

    // Calls a native text writer (returns the length it needs, -1 on failure), growing the buffer until it fits.
    private static bool TryReadText(Func<IntPtr, int, int> write, out string text)
    {
        text = string.Empty;
        int capacity = 4096;
        for (int attempt = 0; attempt < 4; ++attempt)
        {
            var buffer = new byte[capacity];
            int length;
            fixed (byte* pointer = buffer) length = write((IntPtr)pointer, capacity);
            if (length < 0) return false;
            if (length <= capacity)
            {
                text = Encoding.UTF8.GetString(buffer, 0, length);
                return true;
            }
            capacity = length;
        }
        return false;
    }

    internal static bool TryDescribeGraphicsQuality(out string text)
    {
        text = string.Empty;
        return _describeGraphicsQuality != null &&
            TryReadText((buffer, capacity) => _describeGraphicsQuality((byte*)buffer, capacity), out text);
    }

    internal static bool TryGetGraphicsQuality(int preset, out string text)
    {
        text = string.Empty;
        return _getGraphicsQuality != null &&
            TryReadText((buffer, capacity) => _getGraphicsQuality(preset, (byte*)buffer, capacity), out text);
    }

    internal static bool TrySetGraphicsQuality(string text)
    {
        if (_setGraphicsQuality == null) return false;
        var bytes = Encoding.UTF8.GetBytes(text);
        fixed (byte* pointer = bytes) return _setGraphicsQuality(pointer, bytes.Length) != 0;
    }
}
