using System;
using System.Collections.Generic;
using System.Linq;
using System.Numerics;
using PlutoGE.ScriptCore;
using RocketLeg.Scripts.Settings;

namespace RocketLeg.Scripts.UI.Menus;

/// <summary>
/// The settings screen, generated from <see cref="SettingsCatalog"/>: one tab per category, one row per available
/// setting. Changes apply live through <see cref="SettingsService"/> and are saved when the screen closes. Shared by
/// the main menu and the pause menu.
/// </summary>
public sealed class SettingsPage : MenuPage
{
    private const float RowHeight = 46.0f;
    private const float RowGap = 6.0f;
    private const float ContentTop = 140.0f;

    private readonly List<(string Category, MenuButton Tab, HudNode Content)> _tabs = new();
    // Writes the current settings into the controls; run after any change that can cascade (presets).
    private readonly List<Action<GameSettings>> _refreshers = new();
    private string _activeCategory = string.Empty;

    public SettingsPage(HudNode parent) : base(parent, "Settings", new Vector2(980, 860))
    {
        Heading("SETTINGS");
        var categories = SettingsCatalog.Categories
            .Where(category => SettingsCatalog.All.Any(setting => setting.Category == category && setting.IsAvailable()))
            .ToArray();
        var tabWidth = 900.0f / Math.Max(categories.Length, 1);
        for (var index = 0; index < categories.Length; index++)
        {
            var category = categories[index];
            var tab = MenuKit.Button(Root, $"{category} Tab", category, "Menu-Tab");
            tab.Node.Pin(Anchors.TopLeft, new Vector2(40 + index * tabWidth, 84), new Vector2(tabWidth - 10, 42));
            tab.Clicked += () => ShowCategory(category);
            var content = Root.Band($"{category} Content", ContentTop, 860 - ContentTop - 100, 40);
            BuildRows(content, category);
            content.Visible = false;
            _tabs.Add((category, tab, content));
        }

        var back = MenuKit.Button(Root, "Back", "BACK", "Menu-Button-Primary");
        back.Node.Pin(Anchors.BottomRight, new Vector2(40, 30), new Vector2(220, 52));
        back.Clicked += () => Stack?.Back();
        var reset = MenuKit.Button(Root, "Reset", "RESET TO DEFAULTS");
        reset.Node.Pin(Anchors.BottomLeft, new Vector2(40, 30), new Vector2(300, 52));
        reset.Clicked += () =>
        {
            SettingsService.ResetToDefaults();
            Refresh();
        };
        if (categories.Length > 0) ShowCategory(categories[0]);
    }

    public override void OnShow()
    {
        Refresh();
        _tabs.FirstOrDefault(tab => tab.Category == _activeCategory).Tab?.Focus();
    }

    public override void OnHide() => SettingsService.Save();

    private void ShowCategory(string category)
    {
        _activeCategory = category;
        foreach (var (name, tab, content) in _tabs)
        {
            content.Visible = name == category;
            tab.Node.Styles = name == category ? "Menu-Tab-Active" : "Menu-Tab";
        }
    }

    private void Refresh()
    {
        var settings = SettingsService.Current;
        foreach (var refresh in _refreshers) refresh(settings);
    }

    private void BuildRows(HudNode content, string category)
    {
        var top = 0.0f;
        foreach (var setting in SettingsCatalog.All.Where(setting => setting.Category == category && setting.IsAvailable()))
        {
            var row = content.Band(setting.Label, top, RowHeight);
            top += RowHeight + RowGap;
            switch (setting)
            {
                case ToggleSetting toggle:
                    BindToggle(row, toggle);
                    break;
                case ChoiceSetting choice:
                    BindChoice(row, choice);
                    break;
                case SliderSetting slider:
                    BindSlider(row, slider);
                    break;
            }
        }
    }

    // Each handler ignores events that match the stored value: those are the echo of a refresh, not a player's choice.

    private void BindToggle(HudNode row, ToggleSetting setting)
    {
        var toggle = MenuKit.ToggleRow(row, setting.Label, setting.Get(SettingsService.Current));
        toggle.ValueChanged += on =>
        {
            if (setting.Get(SettingsService.Current) == on) return;
            SettingsService.Change(settings => setting.Set(settings, on));
            Refresh();
        };
        _refreshers.Add(settings => toggle.IsOn = setting.Get(settings));
    }

    private void BindChoice(HudNode row, ChoiceSetting setting)
    {
        var dropdown = MenuKit.ChoiceRow(row, setting.Label, setting.Options(), setting.Get(SettingsService.Current));
        dropdown.ValueChanged += index =>
        {
            if (setting.Get(SettingsService.Current) == index) return;
            SettingsService.Change(settings => setting.Set(settings, index));
            Refresh();
        };
        _refreshers.Add(settings => dropdown.Value = setting.Get(settings));
    }

    private void BindSlider(HudNode row, SliderSetting setting)
    {
        var (slider, value) = MenuKit.SliderRow(row, setting.Label, setting.Minimum, setting.Maximum,
                                                setting.Get(SettingsService.Current), setting.WholeNumbers);
        value.Text = setting.Format(setting.Get(SettingsService.Current));
        slider.ValueChanged += amount =>
        {
            value.Text = setting.Format(amount);
            if (MathF.Abs(setting.Get(SettingsService.Current) - amount) < 1e-4f) return;
            SettingsService.Change(settings => setting.Set(settings, amount));
        };
        _refreshers.Add(settings =>
        {
            slider.Value = setting.Get(settings);
            value.Text = setting.Format(setting.Get(settings));
        });
    }
}
