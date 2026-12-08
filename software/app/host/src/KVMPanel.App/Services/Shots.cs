using System.Runtime.InteropServices.WindowsRuntime;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Media.Imaging;
using Windows.Graphics.Imaging;
using Windows.Storage.Streams;

namespace KVMPanel.App.Services;

/// <summary>
/// "--demo --shots dir": visits every page (KVMPanel signed out and signed in) and saves each as PNG, then exits.
/// Each page is saved as the window shows it and, when it scrolls, as its whole content.
/// </summary>
internal static class Shots
{
    public static async Task RunAsync(MainWindow window, string folder)
    {
        var exit = 0;
        try
        {
            Directory.CreateDirectory(folder);
            window.ResizeTo(1100, 780);
            await Task.Delay(1500);                 // demo status arrives, layout settles
            var number = 1;
            foreach (var page in window.Pages)
            {
                if (page.Button.Visibility != Visibility.Visible) continue;
                window.Select(page);
                await Task.Delay(900);
                var name = $"{number++:00}-{page.Key}";
                if (page.Key == "board")
                {
                    await SaveAsync(window, page, folder, name + "-signed-out");
                    await window.Board.DemoLoginAsync();
                    await Task.Delay(900);
                    await SaveAsync(window, page, folder, name + "-signed-in");
                    await window.Board.DemoApplyUsbAsync();
                    await Task.Delay(300);
                    name += "-usb-applied";
                }
                if (page.Key == "update")
                {
                    await SaveAsync(window, page, folder, name);
                    await window.Updates.DemoStartAsync();
                    await Task.Delay(3500);
                    await SaveAsync(window, page, folder, name + "-running");
                    await Task.Delay(8000);
                    name += "-done";
                }
                await SaveAsync(window, page, folder, name);
            }
        }
        catch (Exception ex)
        {
            await File.WriteAllTextAsync(Path.Combine(folder, "shots-error.txt"), ex.ToString());
            exit = 1;
        }
        Environment.Exit(exit);
    }

    private static async Task SaveAsync(MainWindow window, MainWindow.Page page, string folder, string name)
    {
        await RenderAsync(window.RootElement, Path.Combine(folder, name + ".png"));
        if (page.View.Scroller.ScrollableHeight > 1)
            await RenderAsync(page.View.Stack, Path.Combine(folder, name + "-full.png"));
    }

    private static async Task RenderAsync(UIElement element, string path)
    {
        var bitmap = new RenderTargetBitmap();
        await bitmap.RenderAsync(element);
        var pixels = (await bitmap.GetPixelsAsync()).ToArray();
        using var stream = new InMemoryRandomAccessStream();
        var encoder = await BitmapEncoder.CreateAsync(BitmapEncoder.PngEncoderId, stream);
        encoder.SetPixelData(BitmapPixelFormat.Bgra8, BitmapAlphaMode.Premultiplied,
            (uint)bitmap.PixelWidth, (uint)bitmap.PixelHeight, 96, 96, pixels);
        await encoder.FlushAsync();
        stream.Seek(0);
        await using var file = File.Create(path);
        await stream.AsStreamForRead().CopyToAsync(file);
    }
}
