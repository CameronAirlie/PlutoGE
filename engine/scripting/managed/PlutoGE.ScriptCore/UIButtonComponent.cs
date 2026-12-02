using PlutoGE.ScriptCore.Native;

namespace PlutoGE.ScriptCore;

/// <summary>
/// A native UI button. Its events belong to the button entity, not to this wrapper: <c>GetComponent</c> returns a
/// new wrapper each call, so a handler added through one that is then dropped keeps firing until it is removed,
/// the button is destroyed or the subscribing script is destroyed.
/// </summary>
public sealed class UIButtonComponent : ComponentReference
{
    // Pointer and press handlers per button entity, polled from the button's frame state each UI update. Clicked
    // uses the native event stream (UI.Subscribe) instead, so it fires exactly once per click or submit.
    private sealed class Listeners
    {
        public Action? Pressed;
        public Action? Released;
        public Action? PointerEntered;
        public Action? PointerExited;
        public bool WasHovered;

        public bool IsEmpty => Pressed is null && Released is null && PointerEntered is null && PointerExited is null;
    }

    private static readonly object Gate = new();
    private static readonly Dictionary<uint, Listeners> ListenersByEntity = new();
    private static ulong _lastDispatchSequence;

    internal UIButtonComponent(uint entityId) : base(entityId)
    {
    }

    internal override ScriptBridge.NativeComponentType ComponentType => ScriptBridge.NativeComponentType.UIButton;

    public bool Interactable
    {
        get => ScriptBridge.GetUIButtonInteractable(EntityId);
        set => ScriptBridge.SetUIButtonInteractable(EntityId, value);
    }

    public bool IsHovered => ScriptBridge.GetUIButtonHovered(EntityId);
    public bool WasPressed => ScriptBridge.GetUIButtonPressed(EntityId);
    public bool WasReleased => ScriptBridge.GetUIButtonReleased(EntityId);
    public bool WasClicked => ScriptBridge.GetUIButtonClicked(EntityId);

    /// <summary>Clicked with the pointer, or submitted (Enter / gamepad A) while focused.</summary>
    public event Action? Clicked
    {
        add => UI.Subscribe(EntityId, UIEventType.Click, value, value!);
        remove => UI.Unsubscribe(EntityId, UIEventType.Click, value);
    }

    public event Action? Pressed
    {
        add => Change(value, true, (listeners, handler, adding) => listeners.Pressed = Combine(listeners.Pressed, handler, adding));
        remove => Change(value, false, (listeners, handler, adding) => listeners.Pressed = Combine(listeners.Pressed, handler, adding));
    }

    public event Action? Released
    {
        add => Change(value, true, (listeners, handler, adding) => listeners.Released = Combine(listeners.Released, handler, adding));
        remove => Change(value, false, (listeners, handler, adding) => listeners.Released = Combine(listeners.Released, handler, adding));
    }

    public event Action? PointerEntered
    {
        add => Change(value, true, (listeners, handler, adding) =>
            listeners.PointerEntered = Combine(listeners.PointerEntered, handler, adding));
        remove => Change(value, false, (listeners, handler, adding) =>
            listeners.PointerEntered = Combine(listeners.PointerEntered, handler, adding));
    }

    public event Action? PointerExited
    {
        add => Change(value, true, (listeners, handler, adding) =>
            listeners.PointerExited = Combine(listeners.PointerExited, handler, adding));
        remove => Change(value, false, (listeners, handler, adding) =>
            listeners.PointerExited = Combine(listeners.PointerExited, handler, adding));
    }

    /// <summary>
    /// Kept for compatibility: events are dispatched automatically once per UI update, so this does nothing.
    /// </summary>
    public void DispatchEvents()
    {
    }

    private void Change(Action? handler, bool adding, Action<Listeners, Action, bool> apply)
    {
        if (handler is null || EntityId == 0) return;
        lock (Gate)
        {
            if (!ListenersByEntity.TryGetValue(EntityId, out var listeners))
            {
                if (!adding) return;
                ListenersByEntity[EntityId] = listeners = new Listeners { WasHovered = IsHovered };
            }
            apply(listeners, handler, adding);
            if (listeners.IsEmpty) ListenersByEntity.Remove(EntityId);
        }
    }

    private static Action? Combine(Action? current, Action handler, bool adding) =>
        adding ? current + handler : current - handler;

    internal static void DispatchRegisteredEvents(ulong updateSequence)
    {
        if (updateSequence == 0 || updateSequence == _lastDispatchSequence)
            return;
        _lastDispatchSequence = updateSequence;

        KeyValuePair<uint, Listeners>[] targets;
        lock (Gate)
        {
            if (ListenersByEntity.Count == 0) return;
            targets = ListenersByEntity.ToArray();
        }
        foreach (var (entity, listeners) in targets)
        {
            // A destroyed button (or one whose button was removed) takes its handlers with it.
            if (!ScriptBridge.HasComponent(entity, ScriptBridge.NativeComponentType.UIButton))
            {
                lock (Gate) ListenersByEntity.Remove(entity);
                continue;
            }
            var hovered = ScriptBridge.GetUIButtonHovered(entity);
            if (hovered && !listeners.WasHovered) Invoke(listeners.PointerEntered, "PointerEntered");
            if (!hovered && listeners.WasHovered) Invoke(listeners.PointerExited, "PointerExited");
            listeners.WasHovered = hovered;
            if (ScriptBridge.GetUIButtonPressed(entity)) Invoke(listeners.Pressed, "Pressed");
            if (ScriptBridge.GetUIButtonReleased(entity)) Invoke(listeners.Released, "Released");
        }
    }

    // A destroyed script's handlers must not run (nor keep its assembly loaded).
    internal static void ForgetSubscriber(object instance)
    {
        lock (Gate)
        {
            foreach (var entity in ListenersByEntity.Keys.ToArray())
            {
                var listeners = ListenersByEntity[entity];
                listeners.Pressed = RemoveTarget(listeners.Pressed, instance);
                listeners.Released = RemoveTarget(listeners.Released, instance);
                listeners.PointerEntered = RemoveTarget(listeners.PointerEntered, instance);
                listeners.PointerExited = RemoveTarget(listeners.PointerExited, instance);
                if (listeners.IsEmpty) ListenersByEntity.Remove(entity);
            }
        }
    }

    internal static void ClearListeners()
    {
        lock (Gate)
        {
            ListenersByEntity.Clear();
            _lastDispatchSequence = 0;
        }
    }

    private static Action? RemoveTarget(Action? handlers, object target)
    {
        if (handlers is null) return null;
        foreach (var handler in handlers.GetInvocationList())
            if (ReferenceEquals(handler.Target, target))
                handlers -= (Action)handler;
        return handlers;
    }

    private static void Invoke(Action? handler, string name)
    {
        if (handler is null) return;
        try { handler(); }
        catch (Exception exception) { Debug.LogError($"UI button {name} handler failed: {exception}"); }
    }
}
