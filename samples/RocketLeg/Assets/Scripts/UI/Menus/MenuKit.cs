using System;
using System.Numerics;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts.UI.Menus;

/// <summary>
/// Interactive native-UI controls built from code on <see cref="HudNode"/>s, styled by the RocketLeg theme
/// (<c>Menu-*</c>, <c>Setting-*</c>, <c>Toggle-*</c>, <c>Slider-*</c> styles). Layout is explicit: menus stack
/// rows with <see cref="Band"/>, so every screen lays out the same at any resolution the canvas scales to.
/// </summary>
public static class MenuKit
{
    public const float RowHeight = 54.0f;

    /// <summary>A child stretched across the parent's width (less <paramref name="inset"/> each side), <paramref name="top"/> below its top edge.</summary>
    public static HudNode Band(this HudNode parent, string name, float top, float height, float inset = 0.0f)
    {
        var node = parent.Add(name);
        node.Rect.Place(new Vector2(0, 1), new Vector2(1, 1), new Vector2(0.5f, 1), new Vector2(0, -top),
                        new Vector2(-2.0f * inset, height));
        return node;
    }

    /// <summary>Lets the element take the pointer (HUD nodes do not by default).</summary>
    public static HudNode Interactive(this HudNode node)
    {
        node.Rect.RaycastTarget = true;
        return node;
    }

    /// <summary>
    /// Text with no style of its own, so the enclosing control's style (a button's label colour, for example)
    /// reaches it.
    /// </summary>
    public static UITextComponent PlainText(this HudNode node, string text, UITextAlignment alignment = UITextAlignment.MiddleCenter)
    {
        var component = node.Object.GetComponent<UITextComponent>() ?? node.Object.AddComponent<UITextComponent>()
            ?? throw new InvalidOperationException($"{node.Object.Name} cannot take text");
        component.Text = text;
        component.Alignment = alignment;
        component.RichText = false;
        return component;
    }

    public static MenuButton Button(HudNode parent, string name, string label, string style = "Menu-Button") =>
        new(parent.Add(name), label, style);

    /// <summary>A settings row with a label on the left and a check box on the right; the whole row toggles.</summary>
    public static UIToggleComponent ToggleRow(HudNode row, string label, bool value)
    {
        row.Shape("Setting-Row").Interactive();
        RowLabel(row, label);
        var box = row.Add("Box").Pin(Anchors.Right, new Vector2(16, 0), new Vector2(30, 30)).Shape("Toggle-Box");
        var check = box.Add("Check").Fill(6, 6, 6, 6).Shape("Toggle-Check");
        var toggle = Add<UIToggleComponent>(row);
        toggle.Graphic = check.Object;
        toggle.IsOn = value;
        return toggle;
    }

    /// <summary>A settings row with a label, a slider and its formatted value.</summary>
    public static (UISliderComponent Slider, HudNode Value) SliderRow(HudNode row, string label, float minimum, float maximum,
                                                                     float value, bool wholeNumbers)
    {
        row.Shape("Setting-Row");
        RowLabel(row, label);
        var valueText = row.Add("Value").Pin(Anchors.Right, new Vector2(16, 0), new Vector2(80, 30))
            .Label(string.Empty, "Setting-Value", UITextAlignment.MiddleRight);
        var track = row.Add("Track").Pin(Anchors.Right, new Vector2(110, 0), new Vector2(300, 8)).Shape("Slider-Track").Interactive();
        track.Add("Fill").Fill().Shape("Slider-Fill");
        var handle = track.Add("Handle").Centre(Anchors.Middle, Vector2.Zero, new Vector2(22, 22)).Shape("Slider-Handle");
        var slider = Add<UISliderComponent>(track);
        slider.Fill = track.Object.FindChild("Fill");
        slider.Handle = handle.Object;
        slider.Minimum = minimum;
        slider.Maximum = maximum;
        slider.WholeNumbers = wholeNumbers;
        slider.Value = value;
        return (slider, valueText);
    }

    /// <summary>A settings row with a label and a dropdown on the right.</summary>
    public static UIDropdownComponent ChoiceRow(HudNode row, string label, string[] options, int value)
    {
        row.Shape("Setting-Row");
        RowLabel(row, label);
        var field = row.Add("Dropdown").Pin(Anchors.Right, new Vector2(10, 0), new Vector2(300, 40)).Shape("Menu-Dropdown").Interactive();
        field.PlainText(string.Empty, UITextAlignment.MiddleLeft);
        field.Add("Arrow").Pin(Anchors.Right, new Vector2(12, 0), new Vector2(24, 24)).Label("v", "Setting-Label");
        var dropdown = Add<UIDropdownComponent>(field);
        dropdown.Options = options;
        dropdown.Value = Math.Clamp(value, 0, Math.Max(options.Length - 1, 0));
        return dropdown;
    }

    /// <summary>A labelled text box. Returns the field so callers can read <see cref="UIInputFieldComponent.Text"/>.</summary>
    public static UIInputFieldComponent InputRow(HudNode row, string label, string text, string placeholder, int characterLimit,
                                                 UIInputContentType contentType = UIInputContentType.Standard)
    {
        row.Shape("Setting-Row");
        RowLabel(row, label);
        var field = row.Add("Input").Pin(Anchors.Right, new Vector2(10, 0), new Vector2(300, 40)).Shape("Menu-Control").Interactive();
        field.PlainText(string.Empty, UITextAlignment.MiddleLeft);
        var hint = field.Add("Placeholder").Fill().Label(placeholder, "Placeholder", UITextAlignment.MiddleLeft);
        var input = Add<UIInputFieldComponent>(field);
        input.Placeholder = hint.Object;
        input.CharacterLimit = characterLimit;
        input.ContentType = contentType;
        input.Text = text;
        return input;
    }

    private static void RowLabel(HudNode row, string label) =>
        row.Add("Label").Fill(20, 0, 330, 0).Label(label, "Setting-Label", UITextAlignment.MiddleLeft);

    private static T Add<T>(HudNode node) where T : ComponentReference =>
        node.Object.GetComponent<T>() ?? node.Object.AddComponent<T>() ?? throw new InvalidOperationException(
            $"{node.Object.Name} cannot take a {typeof(T).Name}");
}

/// <summary>A themed button with a label. <see cref="Clicked"/> also fires from Enter or gamepad A while focused.</summary>
public sealed class MenuButton
{
    private readonly UITextComponent _label;

    internal MenuButton(HudNode node, string label, string style)
    {
        Node = node.Shape(style).Interactive();
        Component = node.Object.GetComponent<UIButtonComponent>() ?? node.Object.AddComponent<UIButtonComponent>()
            ?? throw new InvalidOperationException($"{node.Object.Name} cannot take a button");
        _label = node.Add("Label").Fill().PlainText(label);
    }

    public HudNode Node { get; }
    public UIButtonComponent Component { get; }

    public event Action? Clicked
    {
        add => Component.Clicked += value;
        remove => Component.Clicked -= value;
    }

    public string Text
    {
        get => _label.Text;
        set => _label.Text = value;
    }

    public bool Interactable
    {
        get => Component.Interactable;
        set => Component.Interactable = value;
    }

    public bool Visible
    {
        get => Node.Visible;
        set => Node.Visible = value;
    }

    public void Focus() => PlutoGE.ScriptCore.UI.Focused = Node.Object;
}
