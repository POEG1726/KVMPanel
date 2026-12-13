// Adapted from Fantec (MIT License, Copyright (c) 2026 Fantec contributors).

using KVMPanel.App.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace KVMPanel.App.Views;

public static class Dialogs
{
    public static ContentDialog Create(XamlRoot root, string title, UIElement content, string? primary, string close, double width = 480)
    {
        var dialog = new ContentDialog
        {
            XamlRoot = root, Title = title, Content = content, CloseButtonText = close, DefaultButton = ContentDialogButton.Close,
            RequestedTheme = ElementTheme.Light,
            CloseButtonStyle = (Style)Application.Current.Resources["FocusButton"],
            PrimaryButtonStyle = (Style)Application.Current.Resources["FocusAccentButton"],
        };
        if (primary is not null) dialog.PrimaryButtonText = primary;
        dialog.Resources["ContentDialogMaxWidth"] = width + 80;
        dialog.Resources["ContentDialogMaxHeight"] = 760d;
        Theming.ApplyControlLook(dialog.Resources);
        Look.BlurOnOutsideClick(dialog, () => Look.DialogButton(dialog));
        dialog.Opened += (_, _) => Shown?.Invoke();
        return dialog;
    }

    /// <summary>A dialog covers the title bar and takes away its drag area; the window puts it back when this fires.</summary>
    public static event Action? Shown;

    private static bool _open;

    /// <summary>WinUI allows one dialog at a time and throws on a second one, so a request while one is open is ignored.</summary>
    public static async Task<ContentDialogResult> OpenAsync(this ContentDialog dialog)
    {
        if (_open) return ContentDialogResult.None;
        _open = true;
        try { return await dialog.ShowAsync(); }
        finally { _open = false; }
    }

    private static TextBlock Text(string text) => new() { Text = text, TextWrapping = TextWrapping.Wrap, MaxWidth = 420 };

    /// <summary>Yes/No with No as the default, like the old MB_YESNO | MB_DEFBUTTON2 prompts.</summary>
    public static async Task<bool> ConfirmAsync(XamlRoot root, string title, string text, string action) =>
        await Create(root, title, Text(text), action, "No").OpenAsync() == ContentDialogResult.Primary;

    /// <summary>A warning with only OK, like the old MessageBox(MB_OK | MB_ICONWARNING).</summary>
    public static Task<ContentDialogResult> AlertAsync(XamlRoot root, string title, string text) =>
        Create(root, title, Text(text), null, "OK").OpenAsync();
}
