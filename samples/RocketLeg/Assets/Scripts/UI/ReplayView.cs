using System;
using System.Numerics;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts.UI;

/// <summary>
/// The REPLAY badge under the scoreboard while a goal replay plays, with a pulsing recording dot and, where players
/// may cut the replay short, how to skip it.
/// </summary>
public sealed class ReplayView
{
    private const float PulseRate = 2.5f;

    private readonly HudNode _badge;
    private readonly HudNode _dot;
    private readonly HudNode _hint;
    private float _age;

    public ReplayView(HudNode parent)
    {
        _badge = parent.Add("Replay").Pin(Anchors.Top, new Vector2(0, 122), new Vector2(220, 50)).Shape("Replay-Badge");
        _dot = _badge.Add("Dot").Centre(Anchors.Left, new Vector2(30, 0), new Vector2(14, 14)).Shape("Replay-Dot");
        _badge.Add("Title").Centre(Anchors.Middle, new Vector2(14, 0), new Vector2(170, 40)).Label("REPLAY", "Replay-Title");
        _hint = parent.Add("Replay Hint").Pin(Anchors.Top, new Vector2(0, 180), new Vector2(400, 20))
            .Label("JUMP  TO SKIP", "Hint");
        Show(false, false);
    }

    /// <param name="playing">A replay is showing.</param>
    /// <param name="skippable">Players here may skip it.</param>
    public void Update(bool playing, bool skippable, float deltaTime)
    {
        if (playing != _badge.Visible) _age = 0.0f;
        Show(playing, skippable);
        if (!playing) return;
        _age += deltaTime;
        _dot.Opacity = 0.35f + 0.65f * (0.5f + 0.5f * MathF.Cos(_age * PulseRate * MathF.Tau));
    }

    private void Show(bool playing, bool skippable)
    {
        _badge.Visible = playing;
        _hint.Visible = playing && skippable;
    }
}
