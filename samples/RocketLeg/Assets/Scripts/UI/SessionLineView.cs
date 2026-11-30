using System.Globalization;
using System.Numerics;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Session;

namespace RocketLeg.Scripts.UI;

/// <summary>
/// Top-left session line: hosting, connection and ping, plus what the session is waiting for. Hidden in a local
/// match, which has nothing to report.
/// </summary>
public sealed class SessionLineView
{
    private readonly HudNode _root;
    private readonly HudNode _headline;
    private readonly HudNode _detail;

    public SessionLineView(HudNode parent)
    {
        _root = parent.Add("Session Line").Pin(Anchors.TopLeft, new Vector2(32, 28), new Vector2(520, 52));
        _headline = _root.Add("Headline").Pin(Anchors.TopLeft, Vector2.Zero, new Vector2(520, 22))
            .Label(string.Empty, "Session-Line", UITextAlignment.MiddleLeft);
        _detail = _root.Add("Detail").Pin(Anchors.TopLeft, new Vector2(0, 26), new Vector2(520, 22))
            .Label(string.Empty, "Session-Detail", UITextAlignment.MiddleLeft);
    }

    public void Update(in SessionStatus status, bool online)
    {
        _root.Visible = online;
        if (!online) return;
        _headline.Text = status.PingMilliseconds is { } ping ? $"{status.Headline}  ·  {PingText(ping, status.PingLabel)}" : status.Headline;
        _detail.Text = status.Detail ?? string.Empty;
        _detail.Visible = status.Detail is not null;
    }

    /// <summary>"PING 42 MS" (or "ALEX PING 42 MS"), coloured green, amber or red by how playable it is.</summary>
    public static string PingText(float milliseconds, string? whose = null)
    {
        var colour = milliseconds < 60.0f ? "#5BE37D" : milliseconds < 130.0f ? "#FFD34D" : "#FF6B4A";
        var label = whose is null ? "PING" : $"{whose} PING";
        return $"{label} <color={colour}>{milliseconds.ToString("0", CultureInfo.InvariantCulture)} MS</color>";
    }
}
