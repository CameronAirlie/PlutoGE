using PlutoGE.ScriptCore.Native;

namespace PlutoGE.ScriptCore;

/// <summary>
/// Scripts one loading screen. An ownerless instance is created per scene transition and only these callbacks run
/// during loading. Use <see cref="Document"/> for UI; scene entities may be replaced during any callback. RCSS
/// animations need no controller.
/// </summary>
/// <remarks>
/// Show a controller's screen with <c>LoadingScreenOptions.For&lt;T&gt;()</c> (with
/// <see cref="LoadingScreenDocumentAttribute"/>), <c>LoadingScreenOptions.FromDocument&lt;T&gt;(rml)</c>, or by
/// selecting it in a .plutoloading asset.
/// </remarks>
public abstract class LoadingScreenController : ScriptBehaviour
{
    private static readonly IReadOnlyDictionary<string, string> NoParameters = new Dictionary<string, string>();
    private bool _keepOpen;

    /// <summary>The loading document. Valid only during loading callbacks.</summary>
    protected RmlDocument Document { get; } = new("loading://active");

    /// <summary>Values passed with <see cref="LoadingScreenOptions.WithParameter"/> for this transition.</summary>
    protected IReadOnlyDictionary<string, string> Parameters { get; private set; } = NoParameters;

    /// <summary>Seconds since the screen's first frame (unscaled wall time).</summary>
    protected float ElapsedSeconds { get; private set; }

    /// <summary>
    /// The scene being loaded, as a resolved path; empty when the current scene is starting in place (editor Play).
    /// </summary>
    protected string TargetScene =>
        ScriptBridge.ControlLoadingScreens(ScriptBridge.LoadingScreenOperation.GetTargetScene, null, null, false, out var path)
            ? path : string.Empty;

    /// <summary>
    /// While true, the screen stays up after loading completes or fails, and <see cref="OnLoadingUpdate"/> keeps
    /// running, so the screen can play an outro or wait on its own condition. Set it back to false to finish. Closing
    /// the window always finishes, and the engine ends any hold after 30 seconds.
    /// </summary>
    protected bool KeepOpen
    {
        get => _keepOpen;
        set
        {
            if (!ScriptBridge.ControlLoadingScreens(ScriptBridge.LoadingScreenOperation.SetKeepOpen, null, null, value, out var error))
                throw new InvalidOperationException(error);
            _keepOpen = value;
        }
    }

    /// <summary>Returns the parameter, or <paramref name="fallback"/> when the transition did not pass it.</summary>
    protected string GetParameter(string key, string fallback = "")
        => Parameters.TryGetValue(key, out var value) ? value : fallback;

    public sealed override void OnCreate()
    {
        ElapsedSeconds = 0;
        _keepOpen = false;
        Parameters = ScriptBridge.ControlLoadingScreens(ScriptBridge.LoadingScreenOperation.GetParameters, null, null, false, out var encoded)
            ? ScriptBridge.DecodeLoadingParameters(encoded)
            : NoParameters;
        OnLoadingStarted();
    }

    public sealed override void OnUpdate(float deltaTime)
    {
        ElapsedSeconds += deltaTime;
        OnLoadingUpdate(SceneManager.LoadingStatus, deltaTime);
    }

    public sealed override void OnDestroy()
    {
        try { OnLoadingFinished(); }
        finally { Document.Dispose(); }
    }

    /// <summary>Called once before the first loading frame.</summary>
    protected virtual void OnLoadingStarted() { }

    /// <summary>Called every loading frame, including while <see cref="KeepOpen"/> holds the screen.</summary>
    protected virtual void OnLoadingUpdate(SceneLoadStatus status, float deltaTime) { }

    /// <summary>Called when the screen is torn down, after success or failure.</summary>
    protected virtual void OnLoadingFinished() { }
}
