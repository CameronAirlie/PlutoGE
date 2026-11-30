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
        _headline.Text = status.PingMilliseconds is { } ping
            ? $"{status.Headline}  ·  {ping.ToString("0", CultureInfo.InvariantCulture)} MS"
            : status.Headline;
        _detail.Text = status.Detail ?? string.Empty;
        _detail.Visible = status.Detail is not null;
    }
}
