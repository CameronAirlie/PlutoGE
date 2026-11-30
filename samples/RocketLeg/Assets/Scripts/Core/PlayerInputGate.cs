using System.Collections.Generic;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts;

/// <summary>
/// Blocks local gameplay input (driving, camera toggles, hotkeys) while something else owns the controls, such
/// as the pause menu or a text field. Several owners can block at once; input returns when all have released.
/// UI navigation is unaffected: it reads the engine's UI input, not these actions.
/// </summary>
public static class PlayerInputGate
{
    [ResetOnPlay] private static readonly HashSet<object> Blockers = new();

    public static bool IsBlocked => Blockers.Count > 0 || PlutoGE.ScriptCore.UI.IsKeyboardCaptured;

    public static void Block(object owner) => Blockers.Add(owner);

    public static void Release(object owner) => Blockers.Remove(owner);
}
