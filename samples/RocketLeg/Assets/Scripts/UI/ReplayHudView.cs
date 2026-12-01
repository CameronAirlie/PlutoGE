using System;
using System.Numerics;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Replay;

namespace RocketLeg.Scripts.UI;

/// <summary>
/// The goal replay's overlay: a blinking REPLAY tag (with SLOW MOTION around the goal) while a replay shows, and
/// the skip prompt with the vote count while the match holds for one.
/// </summary>
public sealed class ReplayHudView
{
    private readonly HudNode _tag;
    private readonly HudNode _dot;
    private readonly HudNode _detail;
    private readonly HudNode _skip;
    private readonly HudNode _skipText;
    private float _age;

    public ReplayHudView(HudNode parent)
    {
        _tag = parent.Add("Replay Tag").Pin(Anchors.TopLeft, new Vector2(32, 96), new Vector2(250, 72)).Shape("Replay-Tag");
        _dot = _tag.Add("Dot").Pin(Anchors.TopLeft, new Vector2(20, 22), new Vector2(16, 16)).Shape("Replay-Dot");
        _tag.Add("Title").Pin(Anchors.TopLeft, new Vector2(48, 8), new Vector2(190, 40))
            .Label("REPLAY", "Replay-Title", UITextAlignment.MiddleLeft);
        _detail = _tag.Add("Detail").Pin(Anchors.TopLeft, new Vector2(50, 48), new Vector2(190, 16))
            .Label("SLOW MOTION", "Replay-Detail", UITextAlignment.MiddleLeft);
        _skip = parent.Add("Replay Skip").Centre(Anchors.Bottom, new Vector2(0, 64), new Vector2(560, 44)).Shape("Replay-Skip");
        _skipText = _skip.Add("Text").Fill(18, 0, 18, 0).Label(string.Empty, "Replay-Skip-Text");
        _tag.Visible = false;
        _skip.Visible = false;
    }

    /// <summary>True while the overlay is up, so the rest of the HUD can step aside.</summary>
    public bool IsVisible { get; private set; }

    public void Update(in MatchSnapshot match, IReplayView? replay, float deltaTime)
    {
        IsVisible = match.Phase == MatchPhase.Replay;
        var showing = IsVisible && replay?.IsShowing == true;
        _tag.Visible = showing;
        _skip.Visible = IsVisible && match.Replay.VotersNeeded > 0;
        if (!IsVisible)
        {
            _age = 0.0f;
            return;
        }

        _age += deltaTime;
        _dot.Opacity = MathF.Sin(_age * MathF.PI * 1.6f) > -0.3f ? 1.0f : 0.15f;
        _detail.Visible = replay?.IsSlowMotion == true;
        var votes = match.Replay.VotersNeeded > 1 ? $"  ·  {match.Replay.SkipVotes}/{match.Replay.VotersNeeded}" : string.Empty;
        _skipText.Text = replay?.HasVotedToSkip == true
            ? $"WAITING FOR THE OTHER PLAYERS TO SKIP{votes}"
            : $"PRESS JUMP TO SKIP THE REPLAY{votes}";
    }
}
