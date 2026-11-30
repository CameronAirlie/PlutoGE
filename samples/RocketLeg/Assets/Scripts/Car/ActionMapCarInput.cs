using System;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts;

/// <summary>
/// A local player's keyboard and gamepad, read through the input mapping asset's <c>P{n}*</c> actions
/// (<c>P1Forward</c>, <c>P1Jump</c>...). Player 1 also drives online, whichever team they are on.
/// Returns released input while <see cref="PlayerInputGate"/> is blocked.
/// </summary>
public sealed class ActionMapCarInput : ICarInputSource
{
    private readonly InputActionMap? _actions;
    private readonly string _prefix;
    private bool _jumpHeld;
    private byte _jumpPresses;

    public ActionMapCarInput(InputActionMap? actions, int playerNumber)
    {
        _actions = actions;
        _prefix = $"P{Math.Max(playerNumber, 1)}";
    }

    public CarInput Read()
    {
        if (_actions is null || PlayerInputGate.IsBlocked)
        {
            _jumpHeld = false;
            return new CarInput(0.0f, 0.0f, 0.0f, 0.0f, CarButtons.None, _jumpPresses);
        }

        // Count the press locally instead of relying only on the engine's one-frame pressed flag, which fixed
        // updates can straddle; the held state stays stable between them.
        var jump = IsDown("Jump");
        if ((jump && !_jumpHeld) || _actions.WasPressed(_prefix + "Jump")) _jumpPresses++;
        _jumpHeld = jump;

        var buttons = CarButtons.None;
        if (jump) buttons |= CarButtons.Jump;
        if (IsDown("Boost")) buttons |= CarButtons.Boost;
        if (IsDown("Powerslide")) buttons |= CarButtons.Powerslide;
        if (IsDown("FreeAirRoll")) buttons |= CarButtons.FreeAirRoll;
        return new CarInput(Axis("Forward") - Axis("Backward"), Axis("Steer"), Axis("Pitch"), Axis("AirRoll"), buttons,
                            _jumpPresses).Sanitized();
    }

    private float Axis(string action) => _actions!.GetAxis(_prefix + action);

    private bool IsDown(string action) => _actions!.IsDown(_prefix + action);
}
