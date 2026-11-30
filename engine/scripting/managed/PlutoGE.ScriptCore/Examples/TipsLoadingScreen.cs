using System.Globalization;
using System.Security;
using PlutoGE.ScriptCore;

namespace PlutoGE.ScriptCore.Examples;

/// <summary>
/// A loading screen defined entirely in code: no .plutoloading asset to create or select. It shows a title and
/// rotating tips passed by the caller, then fades to black once the scene is ready.
/// <para>
/// Needs <c>UI/Loading/Tips.rml</c> with elements <c>#screen</c>, <c>#title</c> and <c>#tip</c>. Use it for one
/// transition, or for every transition in the play session:
/// </para>
/// <code>
/// var screen = LoadingScreenOptions.For&lt;TipsLoadingScreen&gt;()
///     .WithParameter("title", "Whispering Woods")
///     .WithParameter("tips", "Wolves hunt at night|Torches keep them at bay")
///     .WithMinimumDisplayTime(2f);
/// SceneManager.LoadScene("Forest", screen);
/// LoadingScreenOptions.SetDefault(screen);
/// </code>
/// </summary>
[LoadingScreenDocument("UI/Loading/Tips.rml")]
public sealed class TipsLoadingScreen : LoadingScreenController
{
    private const float SecondsPerTip = 4f;
    private const float FadeSeconds = 0.5f;

    private string[] _tips = [];
    private int _shownTip = -1;
    private float _fadeElapsed;

    protected override void OnLoadingStarted()
    {
        _tips = GetParameter("tips").Split('|', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        // Parameters are plain text; escape them before using them as RML markup.
        Document.Element("title").Markup = SecurityElement.Escape(GetParameter("title", "Loading"));
        // Stay up after loading finishes so the fade below can run.
        KeepOpen = true;
    }

    protected override void OnLoadingUpdate(SceneLoadStatus status, float deltaTime)
    {
        if (_tips.Length > 0)
        {
            var tip = (int)(ElapsedSeconds / SecondsPerTip) % _tips.Length;
            if (tip != _shownTip)
            {
                _shownTip = tip;
                Document.Element("tip").Markup = SecurityElement.Escape(_tips[tip]);
            }
        }

        if (status.Stage == SceneLoadStage.Failed)
        {
            // Leave immediately; the game decides how to report the failure.
            KeepOpen = false;
            return;
        }
        if (status.Stage != SceneLoadStage.Complete) return;

        _fadeElapsed += deltaTime;
        var opacity = Math.Clamp(1f - _fadeElapsed / FadeSeconds, 0f, 1f);
        Document.Element("screen").SetStyle("opacity", opacity.ToString(CultureInfo.InvariantCulture));
        if (opacity <= 0f) KeepOpen = false;
    }
}
