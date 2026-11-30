using System;
using System.Globalization;
using System.Numerics;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Net;
using RocketLeg.Scripts.Session;
using RocketLeg.Scripts.Settings;

namespace RocketLeg.Scripts.UI.Menus;

/// <summary>The main menu's first page: play locally, host, join, settings, quit.</summary>
public sealed class HomePage : MenuPage
{
    private readonly MenuButton _first;
    private readonly HudNode _message;

    public HomePage(HudNode parent, Action playLocal, Action host, Action join, Action settings, Action quit)
        : base(parent, "Home", new Vector2(520, 520), new Vector2(0, -90))
    {
        var top = 40.0f;
        _first = Add("Play Local", "PLAY LOCAL  ·  2 PLAYERS", playLocal, ref top, "Menu-Button-Primary");
        Add("Host", "HOST ONLINE MATCH", host, ref top);
        Add("Join", "JOIN ONLINE MATCH", join, ref top);
        Add("Settings", "SETTINGS", settings, ref top);
        Add("Quit", "QUIT", quit, ref top, "Menu-Button-Danger");
        _message = Root.Band("Message", top + 6, 60, 40).Label(string.Empty, "Menu-Error").Wrapping();
    }

    public void ShowMessage(string? text) => _message.Text = text ?? string.Empty;

    public override void OnShow() => _first.Focus();

    /// <summary>The home page is the bottom of the stack; Back does nothing here.</summary>
    public override bool OnBack() => false;

    private MenuButton Add(string name, string label, Action action, ref float top, string style = "Menu-Button")
    {
        var button = MenuKit.Button(Root, name, label, style);
        button.Node.Rect.Place(new Vector2(0, 1), new Vector2(1, 1), new Vector2(0.5f, 1), new Vector2(0, -top), new Vector2(-80, 60));
        button.Clicked += action;
        top += 72.0f;
        return button;
    }
}

/// <summary>Host an online match: name and port, then the arena loads with this machine as the server.</summary>
public sealed class HostPage : MenuPage
{
    private readonly UIInputFieldComponent _name;
    private readonly UIInputFieldComponent _port;
    private readonly HudNode _status;
    private readonly MenuButton _start;

    public HostPage(HudNode parent, Action<SessionRequest> host) : base(parent, "Host", new Vector2(760, 520), new Vector2(0, -90))
    {
        var settings = SettingsService.Current;
        Heading("HOST A MATCH");
        _name = MenuKit.InputRow(Root.Band("Name", 100, MenuKit.RowHeight, 40), "PLAYER NAME", settings.PlayerName, "PLAYER",
                                 NetProtocol.MaxNameLength);
        _port = MenuKit.InputRow(Root.Band("Port", 164, MenuKit.RowHeight, 40), "PORT",
                                 settings.Port.ToString(CultureInfo.InvariantCulture), "7777", 5, UIInputContentType.Integer);
        Root.Band("Info", 236, 96, 40).Label(
            "Friends join with this computer's IP address and the port. Across the internet, forward the port (TCP) " +
            "on your router and allow RocketLeg through the firewall.", "Card-Body", UITextAlignment.TopLeft).Wrapping();
        _status = Root.Band("Status", 340, 30, 40).Label(string.Empty, "Menu-Error", UITextAlignment.MiddleLeft);

        _start = MenuKit.Button(Root, "Start", "START HOSTING", "Menu-Button-Primary");
        _start.Node.Pin(Anchors.BottomRight, new Vector2(40, 36), new Vector2(300, 60));
        _start.Clicked += () =>
        {
            if (MenuInput.TryParsePort(_port.Text, out var port))
                host(SessionRequest.Host(NetProtocol.SanitizeName(_name.Text), port));
            else _status.Text = "Enter a port between 1 and 65535.";
        };
        var back = MenuKit.Button(Root, "Back", "BACK");
        back.Node.Pin(Anchors.BottomLeft, new Vector2(40, 36), new Vector2(200, 60));
        back.Clicked += () => Stack?.Back();
    }

    public override void OnShow()
    {
        _status.Text = string.Empty;
        _start.Focus();
    }
}

/// <summary>
/// Join an online match: connects from the menu so failures show here, and hands the seated connection to the
/// arena when the host accepts.
/// </summary>
public sealed class JoinPage : MenuPage
{
    private readonly Action<SessionRequest, MatchClient> _joined;
    private readonly UIInputFieldComponent _name;
    private readonly UIInputFieldComponent _address;
    private readonly UIInputFieldComponent _port;
    private readonly HudNode _status;
    private readonly MenuButton _connect;
    private MatchClient? _client;
    private SessionRequest? _request;

    public JoinPage(HudNode parent, Action<SessionRequest, MatchClient> joined)
        : base(parent, "Join", new Vector2(760, 520), new Vector2(0, -90))
    {
        _joined = joined;
        var settings = SettingsService.Current;
        Heading("JOIN A MATCH");
        _name = MenuKit.InputRow(Root.Band("Name", 100, MenuKit.RowHeight, 40), "PLAYER NAME", settings.PlayerName, "PLAYER",
                                 NetProtocol.MaxNameLength);
        _address = MenuKit.InputRow(Root.Band("Address", 164, MenuKit.RowHeight, 40), "HOST ADDRESS", settings.LastAddress,
                                    "192.168.1.20 OR NAME", 128);
        _port = MenuKit.InputRow(Root.Band("Port", 228, MenuKit.RowHeight, 40), "PORT",
                                 settings.Port.ToString(CultureInfo.InvariantCulture), "7777", 5, UIInputContentType.Integer);
        _status = Root.Band("Status", 300, 70, 40).Label(string.Empty, "Menu-Status", UITextAlignment.TopLeft).Wrapping();

        _connect = MenuKit.Button(Root, "Connect", "CONNECT", "Menu-Button-Primary");
        _connect.Node.Pin(Anchors.BottomRight, new Vector2(40, 36), new Vector2(300, 60));
        _connect.Clicked += () =>
        {
            if (_client is null) Connect();
            else Cancel("Cancelled.");
        };
        var back = MenuKit.Button(Root, "Back", "BACK");
        back.Node.Pin(Anchors.BottomLeft, new Vector2(40, 36), new Vector2(200, 60));
        back.Clicked += () => Stack?.Back();
    }

    public bool IsConnecting => _client is not null;

    /// <summary>Starts connecting to <paramref name="address"/> straight away (launch options).</summary>
    public void ConnectTo(string playerName, string address, ushort port)
    {
        _name.Text = playerName;
        _address.Text = address;
        _port.Text = port.ToString(CultureInfo.InvariantCulture);
        Connect();
    }

    public override void OnShow()
    {
        if (_client is null) SetStatus(string.Empty, false);
        _connect.Focus();
    }

    public override void OnHide() => Cancel(null);

    public override void Update(float deltaTime)
    {
        if (_client is not { } client) return;
        client.Update(deltaTime);
        switch (client.State)
        {
            case ClientState.Joining:
                SetStatus($"JOINING {client.Address}...", false);
                break;
            case ClientState.Joined:
                SetStatus("JOINED. LOADING THE ARENA...", false);
                _client = null;
                _joined(_request!, client);
                break;
            case ClientState.Failed:
                Cancel(client.FailureReason ?? "Could not join.");
                break;
        }
    }

    private void Connect()
    {
        if (!MenuInput.TryParseAddress(_address.Text, _port.Text, out var address, out var port, out var problem))
        {
            SetStatus(problem, true);
            return;
        }
        _request = SessionRequest.Join(NetProtocol.SanitizeName(_name.Text), address, port);
        _client = new MatchClient();
        _client.Connect(address, port, _request.PlayerName);
        _connect.Text = "CANCEL";
        SetStatus($"CONNECTING TO {address}:{port}...", false);
    }

    private void Cancel(string? reason)
    {
        _client?.Dispose();
        _client = null;
        _connect.Text = "CONNECT";
        if (reason is not null) SetStatus(reason, true);
    }

    private void SetStatus(string text, bool error)
    {
        _status.Text = text;
        _status.Styles = error ? "Menu-Error" : "Menu-Status";
    }
}

/// <summary>Validation for the menus' text fields.</summary>
public static class MenuInput
{
    public static bool TryParsePort(string text, out ushort port) =>
        ushort.TryParse(text.Trim(), NumberStyles.None, CultureInfo.InvariantCulture, out port) && port > 0;

    /// <summary>Accepts "host" with a separate port, or "host:port" in the address box.</summary>
    public static bool TryParseAddress(string addressText, string portText, out string address, out ushort port, out string problem)
    {
        address = addressText.Trim();
        port = 0;
        problem = string.Empty;
        var colon = address.LastIndexOf(':');
        if (colon > 0 && address.IndexOf(':') == colon && TryParsePort(address[(colon + 1)..], out port))
            address = address[..colon];
        else if (!TryParsePort(portText, out port))
        {
            problem = "Enter a port between 1 and 65535.";
            return false;
        }
        if (address.Length == 0)
        {
            problem = "Enter the host's IP address or name.";
            return false;
        }
        return true;
    }
}
