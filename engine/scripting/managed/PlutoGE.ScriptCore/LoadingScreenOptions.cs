using System.Reflection;
using PlutoGE.ScriptCore.Native;

namespace PlutoGE.ScriptCore;

/// <summary>
/// Chooses the loading screen for a scene transition and configures it. Instances are immutable: the
/// <c>With...</c> methods return a modified copy, so options can be stored in fields and reused.
/// </summary>
/// <remarks>
/// The engine has no built-in loading screen. A transition shows, in priority order: the options passed to
/// <see cref="SceneManager.LoadScene(string, LoadingScreenOptions)"/>; the default set with
/// <see cref="SetDefault"/> for this play session; the project's loading screen (Project Settings); otherwise a
/// black frame. <see cref="Inherit"/> keeps the screen chosen further down that chain while still adding
/// parameters or a minimum display time.
/// <code>
/// SceneManager.LoadScene("Forest", LoadingScreenOptions.For&lt;ForestLoadingScreen&gt;()
///     .WithParameter("region", "Whispering Woods")
///     .WithMinimumDisplayTime(1.5f));
/// </code>
/// </remarks>
public sealed class LoadingScreenOptions
{
    /// <summary>Matches PlutoGE::core::LoadingScreenRequest::Source.</summary>
    internal enum SourceKind { Inherit = 0, None = 1, Asset = 2, Definition = 3 }

    /// <summary>Most parameters one screen accepts.</summary>
    public const int MaxParameters = 64;
    /// <summary>Longest a screen may be held by <see cref="WithMinimumDisplayTime"/>.</summary>
    public const float MaxMinimumDisplaySeconds = 30f;

    private static readonly IReadOnlyDictionary<string, string> NoParameters = new Dictionary<string, string>();

    private LoadingScreenOptions(SourceKind source, string? assetReference = null, string? document = null,
                                 string? controllerClass = null)
    {
        Source = source;
        AssetReference = assetReference;
        Document = document;
        ControllerClass = controllerClass;
    }

    private LoadingScreenOptions(LoadingScreenOptions copy)
        : this(copy.Source, copy.AssetReference, copy.Document, copy.ControllerClass)
    {
        Parameters = copy.Parameters;
        MinimumDisplaySeconds = copy.MinimumDisplaySeconds;
    }

    internal SourceKind Source { get; }
    internal string? AssetReference { get; }
    internal string? Document { get; }
    internal string? ControllerClass { get; }

    /// <summary>Values the screen's controller reads through <see cref="LoadingScreenController.Parameters"/>.</summary>
    public IReadOnlyDictionary<string, string> Parameters { get; private init; } = NoParameters;

    /// <summary>The screen stays up at least this long, even when loading finishes sooner.</summary>
    public float MinimumDisplaySeconds { get; private init; }

    /// <summary>Use whichever screen the session default or project would show.</summary>
    public static LoadingScreenOptions Inherit { get; } = new(SourceKind.Inherit);

    /// <summary>No loading screen: the transition presents black frames.</summary>
    public static LoadingScreenOptions None { get; } = new(SourceKind.None);

    /// <summary>A loading screen asset (.plutoloading) chosen in the inspector.</summary>
    public static LoadingScreenOptions FromAsset(LoadingScreen asset)
    {
        ArgumentNullException.ThrowIfNull(asset);
        return FromAsset(asset.AssetReference);
    }

    /// <summary>
    /// A loading screen asset by reference: "project://UI/Loading/Forest.plutoloading" or
    /// "UI/Loading/Forest.plutoloading".
    /// </summary>
    public static LoadingScreenOptions FromAsset(string assetReference)
    {
        if (string.IsNullOrWhiteSpace(assetReference))
            throw new ArgumentException("A loading screen asset reference is required.", nameof(assetReference));
        return new(SourceKind.Asset, assetReference.Trim());
    }

    /// <summary>
    /// An RML document, with an optional controller class, without creating a .plutoloading asset.
    /// <paramref name="document"/> is "project://UI/Loading/Forest.rml" or "UI/Loading/Forest.rml".
    /// </summary>
    public static LoadingScreenOptions FromDocument(string document, string? controllerClass = null)
    {
        if (string.IsNullOrWhiteSpace(document))
            throw new ArgumentException("A loading screen RML document is required.", nameof(document));
        return new(SourceKind.Definition, document: document.Trim(), controllerClass: controllerClass?.Trim() ?? string.Empty);
    }

    /// <summary>An RML document driven by <typeparamref name="TController"/>.</summary>
    public static LoadingScreenOptions FromDocument<TController>(string document)
        where TController : LoadingScreenController => FromDocument(document, ControllerName(typeof(TController)));

    /// <summary>
    /// The screen a controller declares with <see cref="LoadingScreenDocumentAttribute"/>: the whole loading screen
    /// is defined in code, with no asset to create or select.
    /// </summary>
    public static LoadingScreenOptions For<TController>() where TController : LoadingScreenController
        => For(typeof(TController));

    /// <inheritdoc cref="For{TController}"/>
    public static LoadingScreenOptions For(Type controllerType)
    {
        ArgumentNullException.ThrowIfNull(controllerType);
        if (!typeof(LoadingScreenController).IsAssignableFrom(controllerType) || controllerType.IsAbstract)
            throw new ArgumentException($"{controllerType.FullName} is not a concrete LoadingScreenController.", nameof(controllerType));
        var attribute = controllerType.GetCustomAttribute<LoadingScreenDocumentAttribute>()
            ?? throw new ArgumentException(
                $"{controllerType.FullName} needs [LoadingScreenDocument(\"UI/...rml\")] to be used with For().",
                nameof(controllerType));
        return FromDocument(attribute.Document, ControllerName(controllerType));
    }

    /// <summary>Returns a copy that passes <paramref name="key"/> to the screen's controller.</summary>
    public LoadingScreenOptions WithParameter(string key, string value)
    {
        ValidateParameter(key, value);
        var parameters = new Dictionary<string, string>(Parameters, StringComparer.Ordinal) { [key] = value };
        if (parameters.Count > MaxParameters)
            throw new InvalidOperationException($"Loading screens accept at most {MaxParameters} parameters.");
        return new LoadingScreenOptions(this) { Parameters = parameters };
    }

    /// <summary>Returns a copy with every pair added (later values win).</summary>
    public LoadingScreenOptions WithParameters(IEnumerable<KeyValuePair<string, string>> parameters)
    {
        ArgumentNullException.ThrowIfNull(parameters);
        var result = this;
        foreach (var (key, value) in parameters) result = result.WithParameter(key, value);
        return result;
    }

    /// <summary>Returns a copy that keeps the screen visible for at least <paramref name="seconds"/>.</summary>
    public LoadingScreenOptions WithMinimumDisplayTime(float seconds)
    {
        if (!float.IsFinite(seconds) || seconds < 0)
            throw new ArgumentOutOfRangeException(nameof(seconds), "Use zero or more seconds.");
        return new LoadingScreenOptions(this) { MinimumDisplaySeconds = Math.Min(seconds, MaxMinimumDisplaySeconds) };
    }

    /// <summary>
    /// Uses <paramref name="options"/> for every later transition that does not pass its own, until the play
    /// session ends or <see cref="ClearDefault"/> is called. Returns false (and logs why) when rejected.
    /// </summary>
    public static bool SetDefault(LoadingScreenOptions options)
    {
        ArgumentNullException.ThrowIfNull(options);
        if (ScriptBridge.ControlLoadingScreens(ScriptBridge.LoadingScreenOperation.SetDefault, options, null, false, out var error))
            return true;
        Debug.LogWarning($"Loading screen default rejected: {error}");
        return false;
    }

    /// <summary>Returns to the project's loading screen for later transitions.</summary>
    public static void ClearDefault() => SetDefault(Inherit);

    /// <inheritdoc />
    public override string ToString() => Source switch
    {
        SourceKind.None => "No loading screen",
        SourceKind.Asset => AssetReference!,
        SourceKind.Definition => string.IsNullOrEmpty(ControllerClass) ? Document! : $"{Document} ({ControllerClass})",
        _ => "Default loading screen",
    };

    private static string ControllerName(Type type) => type.FullName ?? type.Name;

    private static void ValidateParameter(string key, string value)
    {
        ArgumentNullException.ThrowIfNull(key);
        ArgumentNullException.ThrowIfNull(value);
        if (key.Length == 0 || key.Length > 128 || key.Any(char.IsControl))
            throw new ArgumentException("Parameter names must be 1-128 printable characters.", nameof(key));
        if (value.Length > 4096 || value.Contains('\0') ||
            value.Contains(ScriptBridge.LoadingParameterUnitSeparator) || value.Contains(ScriptBridge.LoadingParameterRecordSeparator))
            throw new ArgumentException("Parameter values are limited to 4096 characters without control separators.", nameof(value));
    }
}

/// <summary>
/// Declares the RML document a <see cref="LoadingScreenController"/> drives, so the class alone defines a loading
/// screen: <c>LoadingScreenOptions.For&lt;MyLoadingScreen&gt;()</c>. The document path is "project://UI/....rml" or
/// "UI/....rml". Builds that package only used assets cannot see this reference; add the document folder to the
/// project's always-included assets.
/// </summary>
[AttributeUsage(AttributeTargets.Class, Inherited = false)]
public sealed class LoadingScreenDocumentAttribute(string document) : Attribute
{
    public string Document { get; } = document;
}
