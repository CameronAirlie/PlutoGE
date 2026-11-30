using PlutoGE.ScriptCore.Native;

namespace PlutoGE.ScriptCore;

/// <summary>Loads project scenes during Play mode or in a standalone game.</summary>
public static class SceneManager
{
    /// <summary>Last full scene transition, including errors after a rejected load.
    /// Loading progress is stage based; percentages would not represent asset cost.</summary>
    public static SceneLoadStatus LoadingStatus
    {
        get
        {
            var request = new ScriptBridge.NativeSceneStreamingRequest { Operation = 7 };
            return ScriptBridge.SceneStreaming(ref request, null, out var error)
                ? new((SceneLoadStage)request.State, error)
                : new(SceneLoadStage.Failed, error);
        }
    }
    /// <summary>Opaque runtime scene generation; zero outside runtime.</summary>
    public static ulong RuntimeGeneration
    {
        get
        {
            var request = new ScriptBridge.NativeSceneStreamingRequest { Operation = 6 };
            return ScriptBridge.SceneStreaming(ref request, null, out _) ? request.Generation : 0;
        }
    }
    /// <summary>Reads a scene asynchronously and activates it on the game thread.
    /// The persistent scene's environment remains active. Returns null when the request is rejected.</summary>
    public static SceneSection? LoadAdditive(string sceneAssetReference, bool activateWhenReady = true)
    {
        if (string.IsNullOrWhiteSpace(sceneAssetReference)) return null;
        var request = new ScriptBridge.NativeSceneStreamingRequest { Operation = 0, State = activateWhenReady ? 1 : 0 };
        return ScriptBridge.SceneStreaming(ref request, sceneAssetReference, out _)
            ? new SceneSection(request.Id, request.Generation) : null;
    }
    /// <summary>Returns a descriptor for the scene currently owned by the engine.</summary>
    public static Scene GetActiveScene()
    {
        return new Scene(ScriptBridge.GetActiveScenePath());
    }

    /// <summary>
    /// Requests a scene transition at the end of the current frame, showing the session default loading screen
    /// (<see cref="LoadingScreenOptions.SetDefault"/>), else the project's, else a black frame.
    /// Gameplay is suspended while the engine prepares and activates the scene.
    /// Accepts a scene name ("Game"), project-relative path ("Scenes/Game.plutoscene"),
    /// or full project asset reference ("project://Scenes/Game.plutoscene").
    /// </summary>
    public static bool LoadScene(string sceneAssetReference)
    {
        return ScriptBridge.LoadScene(sceneAssetReference);
    }

    /// <summary>
    /// Requests a scene transition that shows the given loading screen instead of the session or project default.
    /// Returns false, and logs why, when the request or its loading screen options are rejected.
    /// <code>
    /// SceneManager.LoadScene("Forest", LoadingScreenOptions.For&lt;ForestLoadingScreen&gt;().WithParameter("tip", "..."));
    /// SceneManager.LoadScene("Credits", LoadingScreenOptions.None);
    /// </code>
    /// </summary>
    public static bool LoadScene(string sceneAssetReference, LoadingScreenOptions loadingScreen)
    {
        ArgumentNullException.ThrowIfNull(loadingScreen);
        if (string.IsNullOrWhiteSpace(sceneAssetReference)) return false;
        if (ScriptBridge.ControlLoadingScreens(ScriptBridge.LoadingScreenOperation.LoadScene, loadingScreen,
                sceneAssetReference.Trim(), false, out var error))
            return true;
        Debug.LogWarning($"Scene load '{sceneAssetReference}' rejected: {error}");
        return false;
    }
}

public enum SceneLoadStage { Idle, Reading, Constructing, Activating, Complete, Failed }
public readonly record struct SceneLoadStatus(SceneLoadStage Stage, string Error);

/// <summary>A lightweight descriptor for a project scene.</summary>
public sealed class Scene
{
    internal Scene(string path)
    {
        Path = path;
        Name = System.IO.Path.GetFileNameWithoutExtension(path);
    }

    /// <summary>The scene filename without its extension.</summary>
    public string Name { get; }

    /// <summary>The active scene's asset path, or an empty string for an unsaved scene.</summary>
    public string Path { get; }
}
