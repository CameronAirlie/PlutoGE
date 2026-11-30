using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using PlutoGE.ScriptCore;

// The managed loading screen API against a stand-in for the native ControlLoadingScreens (LoadingScreenScriptApi.cpp):
// request layout, registration, what each factory sends, parameter encoding, and validation before anything reaches
// native code. The native half is covered by PlutoGESceneLoadingTests.
unsafe class Program
{
    [StructLayout(LayoutKind.Sequential)]
    struct Request
    {
        public int Operation, Source;
        public float MinimumDisplaySeconds;
        public int Flag;
        public nint Scene, Asset, Document, Controller, Parameters, Text;
    }

    record Sent(int Operation, int Source, float Minimum, int Flag, string? Scene, string? Asset, string? Document,
                string? Controller, string? Parameters);

    static Sent? last;
    static int calls;
    static bool reject;
    static nint reply;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    static int Control(Request* request)
    {
        calls++;
        last = new Sent(request->Operation, request->Source, request->MinimumDisplaySeconds, request->Flag,
            Marshal.PtrToStringUTF8(request->Scene), Marshal.PtrToStringUTF8(request->Asset),
            Marshal.PtrToStringUTF8(request->Document), Marshal.PtrToStringUTF8(request->Controller),
            Marshal.PtrToStringUTF8(request->Parameters));
        if (reply != 0) Marshal.FreeCoTaskMem(reply);
        reply = Marshal.StringToCoTaskMemUTF8(reject ? "rejected by stand-in" : "");
        request->Text = reply;
        return reject ? 0 : 1;
    }

    static void Check(bool value, string what)
    {
        if (!value) throw new Exception("Loading screen bridge contract failed: " + what);
    }

    static void Throws<T>(Action action, string what) where T : Exception
    {
        try { action(); }
        catch (T) { return; }
        throw new Exception("Expected " + typeof(T).Name + ": " + what);
    }

    [LoadingScreenDocument("UI/Loading/Forest.rml")]
    sealed class ForestScreen : LoadingScreenController;

    sealed class Undeclared : LoadingScreenController;

    static void Main()
    {
        // Without a bridge: requests fail without throwing.
        Check(!SceneManager.LoadScene("Forest", LoadingScreenOptions.None), "unregistered bridge rejects loads");
        Check(!LoadingScreenOptions.SetDefault(LoadingScreenOptions.None), "unregistered bridge rejects defaults");

        var bridge = typeof(SceneManager).Assembly.GetType("PlutoGE.ScriptCore.Native.ScriptBridge")!;
        var method = bridge.GetMethod("RegisterLoadingScreenApi", BindingFlags.Public | BindingFlags.Static)!;
        var register = (delegate* unmanaged[Cdecl]<nint, int>)method.MethodHandle.GetFunctionPointer();
        Check(sizeof(Request) == 64 && Marshal.OffsetOf<Request>(nameof(Request.Scene)).ToInt32() == 16 &&
              Marshal.OffsetOf<Request>(nameof(Request.Text)).ToInt32() == 56, "request layout matches LoadingScreenScriptApi.h");
        Check(register(0) == 0, "a null entry point is refused");
        Check(register((nint)(delegate* unmanaged[Cdecl]<Request*, int>)&Control) == 1, "registration");

        // Code-defined screen: document from the attribute, controller from the type.
        var forest = LoadingScreenOptions.For<ForestScreen>()
            .WithParameter("title", "Whispering Woods")
            .WithParameter("tips", "a|b")
            .WithParameter("title", "Woods")
            .WithMinimumDisplayTime(2.5f);
        Check(SceneManager.LoadScene(" Scenes/Forest.plutoscene ", forest), "load accepted");
        Check(last is { Operation: 0, Source: 3, Minimum: 2.5f, Scene: "Scenes/Forest.plutoscene",
                        Document: "UI/Loading/Forest.rml", Controller: "Program+ForestScreen" },
              "For<T>() sends the declared document and controller");
        Check(last!.Parameters == "title\u001fWoods\u001etips\u001fa|b", "parameters encoded, last value wins, order kept");
        Check(forest.Parameters.Count == 2 && forest.Parameters["title"] == "Woods", "options expose their parameters");

        // Immutability: With... returns copies.
        var plain = LoadingScreenOptions.FromAsset("UI/Loading/Plain.plutoloading");
        var tagged = plain.WithParameter("k", "v");
        Check(plain.Parameters.Count == 0 && tagged.Parameters.Count == 1, "WithParameter must not mutate the original");
        Check(SceneManager.LoadScene("Plain", plain) && last is { Source: 2, Asset: "UI/Loading/Plain.plutoloading", Parameters: "" },
              "FromAsset sends the asset");
        Check(SceneManager.LoadScene("Credits", LoadingScreenOptions.None) && last is { Source: 1 }, "None sends no screen");
        Check(SceneManager.LoadScene("Boss", LoadingScreenOptions.Inherit.WithParameter("tip", "x")) &&
              last is { Source: 0, Parameters: "tip\u001fx" }, "Inherit refines the default with parameters");
        Check(SceneManager.LoadScene("Doc", LoadingScreenOptions.FromDocument<ForestScreen>("UI/Other.rml")) &&
              last is { Source: 3, Document: "UI/Other.rml", Controller: "Program+ForestScreen" }, "FromDocument<T>");
        Check(SceneManager.LoadScene("Doc", LoadingScreenOptions.FromDocument("UI/Other.rml")) &&
              last is { Controller: "" }, "FromDocument without a controller");

        // Session default.
        Check(LoadingScreenOptions.SetDefault(forest) && last is { Operation: 1, Source: 3 }, "SetDefault");
        LoadingScreenOptions.ClearDefault();
        Check(last is { Operation: 1, Source: 0, Parameters: "" }, "ClearDefault sends Inherit");

        // Engine rejections become false, not exceptions.
        reject = true;
        Check(!SceneManager.LoadScene("Forest", forest), "rejected load returns false");
        Check(!LoadingScreenOptions.SetDefault(forest), "rejected default returns false");
        reject = false;

        // Validation happens before native code is called.
        var before = calls;
        Throws<ArgumentException>(() => LoadingScreenOptions.For<Undeclared>(), "controller without a document");
        Throws<ArgumentException>(() => LoadingScreenOptions.For(typeof(string)), "non-controller type");
        Throws<ArgumentException>(() => LoadingScreenOptions.FromAsset(" "), "empty asset");
        Throws<ArgumentException>(() => LoadingScreenOptions.FromDocument(""), "empty document");
        Throws<ArgumentException>(() => plain.WithParameter("", "v"), "empty parameter name");
        Throws<ArgumentException>(() => plain.WithParameter("k", "a\u001eb"), "separator in value");
        Throws<ArgumentOutOfRangeException>(() => plain.WithMinimumDisplayTime(-1), "negative display time");
        Throws<ArgumentOutOfRangeException>(() => plain.WithMinimumDisplayTime(float.NaN), "NaN display time");
        Throws<ArgumentNullException>(() => SceneManager.LoadScene("Forest", null!), "null options");
        Check(plain.WithMinimumDisplayTime(1000).MinimumDisplaySeconds == LoadingScreenOptions.MaxMinimumDisplaySeconds,
              "display time clamped");
        var many = plain;
        for (var i = 0; i < LoadingScreenOptions.MaxParameters; i++) many = many.WithParameter("p" + i, "v");
        Throws<InvalidOperationException>(() => many.WithParameter("one-too-many", "v"), "parameter limit");
        Check(!SceneManager.LoadScene("  ", plain), "blank scene rejected");
        Check(calls == before, "invalid requests reached native code");

        Console.WriteLine("PASS: loading screen bridge layout, factories, parameters, defaults and validation");
    }
}
