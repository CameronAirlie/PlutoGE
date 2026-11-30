using System.Collections.Generic;
using System.Numerics;
using PlutoGE.ScriptCore;

namespace RocketLeg.Scripts.UI.Menus;

/// <summary>
/// One screen of a menu (a panel of buttons, the settings screen...). Pages are built once and shown or hidden by a
/// <see cref="MenuStack"/>; override the hooks to focus a control, refresh values or intercept Back.
/// </summary>
public abstract class MenuPage
{
    protected MenuPage(HudNode parent, string name, Vector2 size, Vector2 offset = default)
    {
        Root = parent.Add(name).Centre(Anchors.Middle, offset, size).Shape("Menu-Panel");
        Root.Visible = false;
    }

    public HudNode Root { get; }

    /// <summary>The stack showing this page, for pushing sub-pages or going back.</summary>
    public MenuStack? Stack { get; internal set; }

    /// <summary>Shown (pushed, or uncovered by a pop). Focus the first control here so a gamepad can navigate.</summary>
    public virtual void OnShow()
    {
    }

    public virtual void OnHide()
    {
    }

    /// <summary>Back (Escape or gamepad B) on this page. Return false to stay (for example while connecting).</summary>
    public virtual bool OnBack() => true;

    public virtual void Update(float deltaTime)
    {
    }

    protected HudNode Heading(string text, float top = 30.0f) =>
        Root.Band("Heading", top, 40, 40).Label(text, "Menu-Heading", UITextAlignment.MiddleLeft);
}

/// <summary>
/// Navigation between <see cref="MenuPage"/>s: push to go deeper, back to return. Only the top page is visible.
/// </summary>
public sealed class MenuStack
{
    private readonly List<MenuPage> _pages = new();

    public MenuPage? Top => _pages.Count > 0 ? _pages[^1] : null;
    public bool IsOpen => _pages.Count > 0;
    public int Depth => _pages.Count;

    public void Push(MenuPage page)
    {
        if (Top is { } covered)
        {
            covered.Root.Visible = false;
            covered.OnHide();
        }
        page.Stack = this;
        _pages.Add(page);
        page.Root.Visible = true;
        page.OnShow();
    }

    /// <summary>Asks the top page, then pops it. Returns false when the page refused or nothing was open.</summary>
    public bool Back()
    {
        if (Top is not { } top || !top.OnBack()) return false;
        Pop();
        return true;
    }

    public void Pop()
    {
        if (Top is not { } top) return;
        _pages.RemoveAt(_pages.Count - 1);
        top.Root.Visible = false;
        top.OnHide();
        if (Top is { } uncovered)
        {
            uncovered.Root.Visible = true;
            uncovered.OnShow();
        }
    }

    public void Clear()
    {
        while (IsOpen) Pop();
    }

    public void Update(float deltaTime) => Top?.Update(deltaTime);
}
