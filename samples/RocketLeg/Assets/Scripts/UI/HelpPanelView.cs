using System.Numerics;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts.UI;

/// <summary>Controls reference, toggled with the ToggleHelp action; a hint stays visible while it is closed.</summary>
public sealed class HelpPanelView
{
    private const string PlayerOne =
        "<b><color=#4FA0FF>P1</color></b>  W/S drive · A/D steer · Q/E air roll · Left Shift boost · Space jump · Left Ctrl powerslide<br>";
    private const string PlayerTwo =
        "<b><color=#FF8A2A>P2</color></b>  Arrows drive and steer · Comma/Period air roll · Right Shift boost · Enter jump · Right Ctrl powerslide<br>";
    private const string Pad =
        "<b>PAD</b>  RT/LT drive · Left stick steer and aim · A jump · B boost · LB powerslide / free air roll · X air roll<br><br>" +
        "Jump again in the air: neutral for a double jump, with a direction to dodge. Hold jump for a higher jump.<br>" +
        "Boost into an opponent at supersonic speed to demolish them. Big pads fill the tank, small pads add 12.<br><br>";

    private readonly HudNode _panel;
    private readonly HudNode _hint;

    /// <param name="localPlayers">Two players on this machine: show player two's keys.</param>
    /// <param name="canRestart">This machine runs the match, so R restarts it.</param>
    public HelpPanelView(HudNode parent, bool localPlayers, bool canRestart)
    {
        var keys = "<b>C</b> / <b>Y</b> ball cam · <b>X</b> / <b>RS</b> rear view · <b>V</b> / <b>D-pad up</b> overview · " +
                   "<b>Right stick</b> swivel · <b>Tab</b> switch followed car<br>" +
                   (canRestart ? "<b>R</b> restart match · " : string.Empty) + "<b>Esc</b> menu · <b>H</b> hide this panel";
        var controls = PlayerOne + (localPlayers ? PlayerTwo : string.Empty) + Pad + keys;
        _panel = parent.Add("Help").Centre(Anchors.Bottom, new Vector2(0, 230), new Vector2(1080, 290)).Shape("Card");
        _panel.Add("Title").Pin(Anchors.TopLeft, new Vector2(28, 20), new Vector2(600, 30))
            .Label("CONTROLS", "Card-Title", UITextAlignment.MiddleLeft);
        _panel.Add("Body").Fill(28, 20, 28, 62).Label(controls, "Card-Body", UITextAlignment.TopLeft).Wrapping();
        _hint = parent.Add("Help Hint").Pin(Anchors.Bottom, new Vector2(0, 18), new Vector2(400, 20))
            .Label("H  CONTROLS  ·  ESC  MENU", "Hint");
        IsOpen = false;
    }

    public bool IsOpen
    {
        get => _panel.Visible;
        set
        {
            _panel.Visible = value;
            _hint.Visible = !value;
        }
    }
}
