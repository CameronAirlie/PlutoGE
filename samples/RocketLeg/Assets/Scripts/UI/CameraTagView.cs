using System;
using System.Numerics;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts.UI;

/// <summary>
/// A small tag above the bottom hint naming what the camera shows (BALL CAM, CAR CAM, REAR VIEW, OVERVIEW). It
/// lights up when the mode changes, then settles back to a faint reminder.
/// </summary>
public sealed class CameraTagView
{
    private const float HighlightSeconds = 1.6f;
    private const float RestingOpacity = 0.45f;

    private readonly HudNode _tag;
    private readonly HudNode _text;
    private string _shown = string.Empty;
    private float _highlight;

    public CameraTagView(HudNode parent)
    {
        _tag = parent.Add("Camera Tag").Pin(Anchors.Bottom, new Vector2(0, 46), new Vector2(150, 30)).Shape("Feed-Item");
        _text = _tag.Add("Text").Fill().Label(string.Empty, "Caption");
        _tag.Visible = false;
    }

    /// <summary>Shows <paramref name="mode"/>, or hides the tag when it is null (a replay has the camera).</summary>
    public void Update(string? mode, float deltaTime)
    {
        _tag.Visible = mode is not null;
        if (mode is null) return;
        if (mode != _shown)
        {
            _highlight = _shown.Length == 0 ? 0.0f : HighlightSeconds; // no flash for the first mode shown
            _shown = mode;
            _text.Text = mode;
        }
        _highlight = MathF.Max(0.0f, _highlight - deltaTime);
        var lit = _highlight / HighlightSeconds;
        _tag.Opacity = RestingOpacity + (1.0f - RestingOpacity) * MathF.Min(1.0f, lit * 2.0f);
        _tag.Scale = 1.0f + 0.12f * lit * lit;
    }
}
