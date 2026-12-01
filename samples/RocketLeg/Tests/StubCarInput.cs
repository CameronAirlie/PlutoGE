using PlutoGE.ScriptCore;
using RocketLeg.Scripts;

/// <summary>Drives the production controller from the test's InputActionMap statics, counting jump presses on each rising edge.</summary>
public sealed class StubCarInput : ICarInputSource
{
    private bool _jumpHeld;
    private byte _jumpPresses;

    public CarInput Read()
    {
        if (InputActionMap.Jump && !_jumpHeld) _jumpPresses++;
        _jumpHeld = InputActionMap.Jump;
        var buttons = CarButtons.None;
        if (InputActionMap.Jump) buttons |= CarButtons.Jump;
        if (InputActionMap.Boost) buttons |= CarButtons.Boost;
        if (InputActionMap.Powerslide) buttons |= CarButtons.Powerslide;
        return new CarInput(InputActionMap.Throttle, InputActionMap.Steer, InputActionMap.Pitch, InputActionMap.Roll, buttons, _jumpPresses);
    }
}
