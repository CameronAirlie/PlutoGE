using PlutoGE.ScriptCore.Native;

namespace PlutoGE.ScriptCore;

public static partial class Physics
{
    /// <summary>The length of one physics step, in seconds; <c>OnFixedUpdate</c> runs once per step.</summary>
    public const float FixedTimeStep = 1.0f / 60.0f;

    /// <summary>
    /// Runs one extra physics step now, for rollback netcode: rewind bodies (set their transforms and velocities),
    /// then call this once per step to replay. <paramref name="fixedStep"/> runs as if in <c>OnFixedUpdate</c>
    /// (forces apply immediately and raycasts see the rewound bodies); call the fixed-step logic of whatever you
    /// replay from it. The whole world then advances by <see cref="FixedTimeStep"/> and collision callbacks fire.
    /// Every dynamic body in the scene advances, so rewind all of them first. Call it from <c>OnUpdate</c> or
    /// <c>OnLateUpdate</c>, never from <c>OnFixedUpdate</c>. Returns false (without running
    /// <paramref name="fixedStep"/>) outside play or where the host does not support it.
    /// </summary>
    public static bool Resimulate(Action fixedStep)
    {
        ArgumentNullException.ThrowIfNull(fixedStep);
        if (!ScriptBridge.BeginPhysicsResimulationStep()) return false;
        try
        {
            fixedStep();
        }
        finally
        {
            ScriptBridge.EndPhysicsResimulationStep();
        }
        return true;
    }

    /// <summary>
    /// Forgets the contacts <paramref name="entity"/> is touching, so after a rewind a contact that existed at the
    /// rewound moment raises <c>OnCollisionEnter</c> again when it is resimulated.
    /// </summary>
    public static void ForgetContacts(GameObject entity)
    {
        ArgumentNullException.ThrowIfNull(entity);
        ScriptBridge.ForgetPhysicsContacts(entity.EntityId);
    }
}
