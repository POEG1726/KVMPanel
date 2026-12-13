using KVMPanel.App.Services;
using KVMPanel.Host.Contracts;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace KVMPanel.App.Views;

/// <summary>Basalt: the start command and the default model (main.c browse_basalt and fill_models).</summary>
public sealed partial class BasaltView : SettingsPage
{
    private const string Default = "(Basalt's own default)";
    private readonly TextBox _command = new() { MaxLength = 2047, MinWidth = 300, HorizontalAlignment = HorizontalAlignment.Stretch, FontFamily = new("Cascadia Mono, Consolas"), FontSize = 13 };
    private readonly ComboBox _model = Combo([], 300);
    private string[] _models = [];
    private bool _reloading;

    public BasaltView(Session session) : base(session)
    {
        var start = Section("Start command", "\uE768");
        _command.GotFocus += (s, _) => Look.HideClearButton((TextBox)s);
        _command.LostFocus += async (_, _) => await SaveCommandAsync();
        _command.KeyDown += async (_, e) =>
        {
            if (e.Key != Windows.System.VirtualKey.Enter) return;
            e.Handled = true;
            await SaveCommandAsync();
        };
        var browse = Action("Browse…", BrowseAsync);
        var line = new Grid { ColumnSpacing = 8 };
        line.ColumnDefinitions.Add(new() { Width = new(1, GridUnitType.Star) });
        line.ColumnDefinitions.Add(new() { Width = GridLength.Auto });
        Grid.SetColumn(browse, 1);
        line.Children.Add(_command);
        line.Children.Add(browse);
        start.Children.Add(Line("Basalt start command", "BodyText"));
        start.Children.Add(line);
        start.Children.Add(Line("Lets the panel start Basalt and load the default model while it is offline. Leave empty to hide the button.", "SubText"));

        var model = Section("Default model", "\uE99A");
        // Basalt's list is read again whenever the list is about to open.
        _model.PointerEntered += async (_, _) => await ReloadModelsAsync();
        _model.DropDownOpened += async (_, _) => await ReloadModelsAsync();
        _model.SelectionChanged += async (_, _) =>
        {
            if (_reloading || Filling || _model.SelectedIndex < 0) return;
            var chosen = _model.SelectedIndex == 0 ? "" : (string)_model.SelectedItem;
            await SaveAsync(s => s with { BasaltModel = chosen });
        };
        model.Children.Add(Row("Default model", _model));
    }

    private Task SaveCommandAsync() => SaveAsync(s => s with { BasaltStart = _command.Text });

    /// <summary>Pick a start script and turn it into a command line: PowerShell 7 for .ps1, cmd for .cmd/.bat.</summary>
    private async Task BrowseAsync()
    {
        var owner = WinRT.Interop.WindowNative.GetWindowHandle(App.Window);
        var path = FilePicker.Open(owner, [("Start scripts (*.ps1;*.cmd;*.bat;*.exe)", "*.ps1;*.cmd;*.bat;*.exe"), ("All files", "*.*")], null, "", out _);
        if (path is null) return;
        _command.Text = HostRules.StartCommandFor(path);
        await SaveCommandAsync();
    }

    protected override async Task LoadAsync()
    {
        try { _models = await Session.ModelsAsync() ?? []; }
        catch (HostException) { _models = []; }
    }

    private async Task ReloadModelsAsync()
    {
        if (Settings is null) return;
        string[] models;
        try { models = await Session.ModelsAsync() ?? []; }
        catch (HostException) { return; }
        if (models.SequenceEqual(_models)) return;
        _models = models;
        _reloading = true;
        try { FillModels(Settings.BasaltModel); }
        finally { _reloading = false; }
    }

    protected override void FillControls(HostSettings settings)
    {
        _command.Text = settings.BasaltStart;
        FillModels(settings.BasaltModel);
    }

    /// <summary>The first entry leaves the choice to Basalt; a saved model Basalt does not list (yet) stays selectable under its own name.</summary>
    private void FillModels(string chosen)
    {
        _model.Items.Clear();
        _model.Items.Add(Default);
        var selected = 0;
        for (var i = 0; i < _models.Length; ++i)
        {
            _model.Items.Add(_models[i]);
            if (chosen.Length > 0 && _models[i] == chosen) selected = i + 1;
        }
        if (chosen.Length > 0 && selected == 0)
        {
            _model.Items.Add(chosen);
            selected = _model.Items.Count - 1;
        }
        _model.SelectedIndex = selected;
    }
}
