using KVMPanel.App.Services;
using KVMPanel.Host.Contracts;

namespace KVMPanel.App.Views;

/// <summary>
/// A page of the host's settings: read with settings.get when shown, saved whole with settings.set on every change.
/// A refused save shows the message and puts the controls back to the saved values.
/// </summary>
public abstract partial class SettingsPage(Session session) : PageView(session)
{
    protected HostSettings? Settings { get; private set; }
    /// <summary>True while the controls are being set from <see cref="Settings"/>; their change events then do nothing.</summary>
    protected bool Filling { get; private set; }

    public override async void Shown()
    {
        try
        {
            Settings = await Session.GetSettingsAsync();
            ClearError();
        }
        catch (HostException ex) { ShowError(Message(ex, "Could not read the current user's settings.")); }
        await LoadAsync();
        Fill();
    }

    protected static string Message(HostException ex, string fallback) => ex.Message.Length > 0 ? ex.Message : fallback;

    /// <summary>Extra data the page needs before filling (display list, model list).</summary>
    protected virtual Task LoadAsync() => Task.CompletedTask;

    protected abstract void FillControls(HostSettings settings);

    protected void Fill()
    {
        IsEnabled = Settings is not null;
        if (Settings is null) return;
        Filling = true;
        try { FillControls(Settings); }
        finally { Filling = false; }
    }

    protected async Task SaveAsync(Func<HostSettings, HostSettings> change)
    {
        if (Filling || Settings is null) return;
        var next = change(Settings);
        if (next == Settings) return;
        try
        {
            Settings = await Session.SetSettingsAsync(next) ?? next;
            ClearError();
        }
        catch (HostException ex) { ShowError(Message(ex, "Could not save the current user's settings.")); }
        Fill();
    }
}
