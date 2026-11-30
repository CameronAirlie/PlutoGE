using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace PlutoGE.ScriptCore.Native;

internal static unsafe partial class ScriptBridge
{
    private static delegate* unmanaged[Cdecl]<int> _beginPhysicsResimulationStep;
    private static delegate* unmanaged[Cdecl]<void> _endPhysicsResimulationStep;
    private static delegate* unmanaged[Cdecl]<uint, void> _forgetPhysicsContacts;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)], EntryPoint = "RegisterPhysicsResimulationApi")]
    public static int RegisterPhysicsResimulationApi(
        delegate* unmanaged[Cdecl]<int> begin,
        delegate* unmanaged[Cdecl]<void> end,
        delegate* unmanaged[Cdecl]<uint, void> forgetContacts)
    {
        if (begin == null || end == null || forgetContacts == null)
        {
            SetError("Managed physics resimulation API registration received a null function pointer.");
            return 0;
        }
        _beginPhysicsResimulationStep = begin;
        _endPhysicsResimulationStep = end;
        _forgetPhysicsContacts = forgetContacts;
        _lastError = string.Empty;
        return 1;
    }

    internal static bool BeginPhysicsResimulationStep() =>
        _beginPhysicsResimulationStep != null && _beginPhysicsResimulationStep() != 0;

    internal static void EndPhysicsResimulationStep()
    {
        if (_endPhysicsResimulationStep != null) _endPhysicsResimulationStep();
    }

    internal static void ForgetPhysicsContacts(uint entityId)
    {
        if (_forgetPhysicsContacts != null) _forgetPhysicsContacts(entityId);
    }
}
