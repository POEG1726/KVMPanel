// Port of pc-telemetry media.cpp and media.h: the playing track for the Dashboard, over WinRT's
// GlobalSystemMediaTransportControlsSessionManager.

using System.Text;
using System.Text.Json.Nodes;
using Windows.Foundation;
using Windows.Graphics.Imaging;
using Windows.Media.Control;
using Windows.Storage.Streams;
using static KVMPanel.Host.Core.Services.JsonCard;

namespace KVMPanel.Host.Core.Services;

/// <summary>
/// Reads the system media session on its own thread and keeps the latest card. Snapshot() asks for a new reading
/// at most once a second; Action() queues previous, toggle or next for the track the card shows.
/// </summary>
public sealed class Media : IDisposable
{
    internal const uint CoverBudget = 24576, MaxCoverDimension = 256;
    internal static readonly TimeSpan AsyncTimeout = TimeSpan.FromMilliseconds(600);
    internal static readonly TimeSpan SnapshotInterval = TimeSpan.FromSeconds(1);
    internal static readonly TimeSpan SnapshotLifetime = TimeSpan.FromSeconds(5);
    internal static readonly TimeSpan RetryWait = TimeSpan.FromSeconds(3);
    internal static readonly uint[] CoverEdges = [256, 224, 192, 160, 128, 96];
    internal static readonly float[] CoverQualities = [0.85f, 0.6f];

    private enum Command
    {
        Previous,
        Toggle,
        Next,
    }

    /// <summary>A control the board asked for, with the track id it was meant for.</summary>
    private sealed record PendingCommand(Command Kind, string Track);

    /// <summary>The current track; the cover is read again only when the track or the app changes.</summary>
    private sealed class TrackInfo
    {
        internal string Id = "", Title = "", Artist = "", Album = "", Source = "", Cover = "";

        internal void Clear() => Id = Title = Artist = Album = Source = Cover = "";
    }

    private readonly object _gate = new(); /* the worker waits on this monitor, as C's condition_variable did */
    private Thread? _worker;
    private JsonObject? _snapshot;
    private PendingCommand? _pending;
    private TimeSpan _observed, _requested;
    private bool _refresh, _stopping;

    /// <summary>Start the media worker. Reads begin with the first snapshot request.</summary>
    public bool Start()
    {
        lock (_gate)
        {
            if (_stopping)
                return false;
            if (_worker is not null)
                return true;
            try
            {
                var worker = new Thread(Poll) { IsBackground = true, Name = "KVMPanel.Media" };
                _worker = worker;
                worker.Start();
                return true;
            }
            catch (Exception e) when (e is InvalidOperationException or OutOfMemoryException)
            {
                _worker = null;
                return false;
            }
        }
    }

    /// <summary>Stop the media worker and discard the cached session.</summary>
    public void Stop()
    {
        Thread? worker;
        lock (_gate)
        {
            if (_worker is null)
                return;
            _stopping = true;
            worker = _worker;
            _worker = null;
            Monitor.PulseAll(_gate);
        }
        worker.Join();
        lock (_gate)
        {
            _snapshot = null;
            _observed = _requested = TimeSpan.Zero;
            _pending = null;
            _refresh = false;
            _stopping = false;
        }
    }

    /// <summary>The latest media snapshot, or null when unavailable; wakes a refresh once a second.</summary>
    public JsonObject? Snapshot()
    {
        lock (_gate)
        {
            var now = Now();
            if (_worker is not null && !_stopping && now - _requested >= SnapshotInterval)
            {
                _requested = now;
                _refresh = true;
                Monitor.PulseAll(_gate);
            }
            return _snapshot is not null && now - _observed < SnapshotLifetime ? _snapshot.Duplicate() : null;
        }
    }

    /// <summary>Queue previous, toggle, or next for the current media session.</summary>
    public void Action(string action)
    {
        Command? command = action switch
        {
            "previous" => Command.Previous,
            "toggle" => Command.Toggle,
            "next" => Command.Next,
            _ => null,
        };
        if (command is not { } kind)
            return;
        lock (_gate)
        {
            string? id = Text(Member(_snapshot, "id"));
            if (id is not null && _worker is not null && !_stopping && Now() - _observed < SnapshotLifetime)
            {
                _pending = new PendingCommand(kind, id);
                Monitor.PulseAll(_gate);
            }
        }
    }

    public void Dispose() => Stop();

    /// <summary>A monotonic clock, as C's steady_clock was.</summary>
    private static TimeSpan Now() => TimeSpan.FromMilliseconds(Environment.TickCount64);

    /// <summary>Keep WinRT calls and image decoding off the USB and UI threads.</summary>
    private void Poll()
    {
        try
        {
            GlobalSystemMediaTransportControlsSessionManager? manager = null;
            var track = new TrackInfo();
            var retry = TimeSpan.Zero;
            while (true)
            {
                PendingCommand? pending;
                lock (_gate)
                {
                    while (!_stopping && !_refresh && _pending is null)
                        Monitor.Wait(_gate);
                    if (_stopping)
                        return;
                    _refresh = false;
                    pending = _pending;
                    _pending = null;
                }
                JsonObject? result = null;
                try
                {
                    if (manager is null && Now() >= retry)
                        manager = WaitResult(GlobalSystemMediaTransportControlsSessionManager.RequestAsync());
                    if (manager is not null)
                        result = RefreshMedia(manager, track, pending);
                }
                catch (Exception)
                {
                    // An unsupported WinRT runtime, a timed-out call or a vanished player: try again in a moment.
                    manager = null;
                    track.Clear();
                    retry = Now() + RetryWait;
                }
                lock (_gate)
                {
                    _snapshot = result;
                    _observed = Now();
                }
            }
        }
        catch (Exception)
        {
            // An unsupported WinRT runtime leaves the cache empty.
        }
    }

    /// <summary>Refresh the current session and read the cover only when the track changes.</summary>
    private JsonObject? RefreshMedia(GlobalSystemMediaTransportControlsSessionManager manager, TrackInfo track,
                                     PendingCommand? pending)
    {
        var session = manager.GetCurrentSession();
        if (session is null)
        {
            track.Clear();
            return null;
        }
        var properties = WaitResult(session.TryGetMediaPropertiesAsync());
        if (properties is null)
        {
            track.Clear();
            return null;
        }
        string title = properties.Title ?? "", artist = properties.Artist ?? "", album = properties.AlbumTitle ?? "",
               source = session.SourceAppUserModelId ?? "";
        if (track.Id.Length == 0 || track.Title != title || track.Artist != artist || track.Album != album ||
            track.Source != source)
        {
            track.Id = Guid.NewGuid().ToString();
            track.Title = title;
            track.Artist = artist;
            track.Album = album;
            track.Source = source;
            track.Cover = "";
            try
            {
                if (properties.Thumbnail is { } thumbnail)
                    track.Cover = CoverJpeg(WaitResult(thumbnail.OpenReadAsync()));
            }
            catch (Exception)
            {
                // Some sessions provide no usable artwork. Keep the text and controls.
            }
        }

        if (pending is not null)
        {
            try
            {
                ExecuteAction(session, pending, track);
            }
            catch (Exception)
            {
                // Playback apps can disappear or refuse a control between samples.
            }
        }

        var card = new JsonObject();
        card["id"] = track.Id;
        AddCardText(card, "title", track.Title);
        AddCardText(card, "artist", track.Artist);
        AddCardText(card, "source", track.Source);
        var info = session.GetPlaybackInfo();
        var status = info.PlaybackStatus;
        card["playing"] = status is GlobalSystemMediaTransportControlsSessionPlaybackStatus.Closed or
            GlobalSystemMediaTransportControlsSessionPlaybackStatus.Changing
            ? null
            : JsonValue.Create(status == GlobalSystemMediaTransportControlsSessionPlaybackStatus.Playing);
        AddTimeline(card, session, status == GlobalSystemMediaTransportControlsSessionPlaybackStatus.Playing,
                    info.PlaybackRate ?? 1.0);
        card["cover"] = track.Cover.Length > 0 ? JsonValue.Create(track.Cover) : null;
        return card;
    }

    /// <summary>Apply a control only while the displayed track remains current.</summary>
    private void ExecuteAction(GlobalSystemMediaTransportControlsSession session, PendingCommand pending,
                               TrackInfo track)
    {
        if (pending.Track != track.Id)
            return;
        var controls = session.GetPlaybackInfo().Controls;
        switch (pending.Kind)
        {
            case Command.Previous:
                if (controls.IsPreviousEnabled)
                    WaitResult(session.TrySkipPreviousAsync());
                break;
            case Command.Toggle:
                if (controls.IsPlayPauseToggleEnabled)
                    WaitResult(session.TryTogglePlayPauseAsync());
                break;
            case Command.Next:
                if (controls.IsNextEnabled)
                    WaitResult(session.TrySkipNextAsync());
                break;
        }
    }

    /// <summary>Report position relative to the beginning of the media item.</summary>
    internal static void AddTimeline(JsonObject card, GlobalSystemMediaTransportControlsSession session, bool playing,
                                     double rate)
    {
        var timeline = session.GetTimelineProperties();
        AddTimeline(card, timeline.StartTime, timeline.EndTime, timeline.Position, timeline.LastUpdatedTime, playing,
                    rate, DateTimeOffset.UtcNow);
    }

    /// <summary>duration_s and position_s of one timeline sample, with the playing position carried forward.</summary>
    internal static void AddTimeline(JsonObject card, TimeSpan start, TimeSpan end, TimeSpan position,
                                     DateTimeOffset updated, bool playing, double rate, DateTimeOffset now)
    {
        double duration = (end - start).TotalSeconds;
        card["duration_s"] = duration > 0 ? JsonValue.Create(duration) : null;

        double positionSeconds = (position - start).TotalSeconds;
        if (positionSeconds < 0 || (duration <= 0 && positionSeconds == 0))
        {
            card["position_s"] = null;
            return;
        }
        if (playing && IsUpdated(updated) && double.IsFinite(rate) && rate > 0)
        {
            double age = (now - updated).TotalSeconds;
            if (age > 0)
                positionSeconds += age * rate;
        }
        card["position_s"] = JsonValue.Create(duration > 0 ? Math.Min(positionSeconds, duration) : positionSeconds);
    }

    /// <summary>WinRT's zero DateTime means the session never reported an update time.</summary>
    internal static bool IsUpdated(DateTimeOffset updated)
    {
        try
        {
            return updated.ToFileTime() != 0;
        }
        catch (ArgumentOutOfRangeException)
        {
            return false;
        }
    }

    /// <summary>Empty texts are null on the card; longer ones keep valid UTF-8 within the budget.</summary>
    internal static void AddCardText(JsonObject card, string key, string value) =>
        card[key] = value.Length > 0 ? JsonValue.Create(CardText(value)) : null;

    /// <summary>Keep valid UTF-8 when truncating text to the card budget.</summary>
    internal static string CardText(string value)
    {
        const int limit = 120;
        var bytes = Encoding.UTF8.GetBytes(value);
        if (bytes.Length <= limit)
            return value;
        int end = limit;
        while (end > 0 && (bytes[end] & 0xC0) == 0x80)
            --end;
        return Encoding.UTF8.GetString(bytes, 0, end);
    }

    /// <summary>Fit artwork to a square without upscaling or changing its aspect ratio.</summary>
    internal static (uint Width, uint Height) FitCover(uint width, uint height, uint edge)
    {
        uint scale = Math.Min(Math.Max(width, height), edge);
        uint longest = Math.Max(width, height);
        return (Math.Max(1u, width * scale / longest), Math.Max(1u, height * scale / longest));
    }

    /// <summary>
    /// Re-encode one bounded thumbnail as a baseline JPEG for the board's TJpgDec decoder, as a base64 string.
    /// Tries smaller edges, each at a high then a lower quality, until it fits <paramref name="budget"/>.
    /// </summary>
    internal string CoverJpeg(IRandomAccessStream source, uint budget = CoverBudget)
    {
        if (source is null || source.Size == 0 || source.Size > 4u * 1024u * 1024u)
            return "";
        var decoder = WaitResult(BitmapDecoder.CreateAsync(source));
        uint sourceWidth = decoder.PixelWidth, sourceHeight = decoder.PixelHeight;
        if (sourceWidth == 0 || sourceHeight == 0 || sourceWidth > 4096 || sourceHeight > 4096)
            return "";

        var (width, height) = FitCover(sourceWidth, sourceHeight, MaxCoverDimension);
        var transform = new BitmapTransform
        {
            ScaledWidth = width,
            ScaledHeight = height,
            InterpolationMode = BitmapInterpolationMode.Fant,
        };
        // JPEG has no alpha: premultiplying turns transparent artwork black, and the encoder ignores alpha.
        const BitmapPixelFormat format = BitmapPixelFormat.Bgra8;
        var pixels = WaitResult(decoder.GetPixelDataAsync(format, BitmapAlphaMode.Premultiplied, transform,
            ExifOrientationMode.IgnoreExifOrientation, ColorManagementMode.DoNotColorManage)).DetachPixelData();
        if (pixels.Length != width * height * 4)
            return "";

        uint priorEdge = 0;
        foreach (uint edge in CoverEdges)
        {
            var (scaledWidth, scaledHeight) = FitCover(width, height, edge);
            uint actualEdge = Math.Max(scaledWidth, scaledHeight);
            if (actualEdge == priorEdge)
                continue;
            priorEdge = actualEdge;
            foreach (float quality in CoverQualities)
            {
                var output = new InMemoryRandomAccessStream();
                var options = new BitmapPropertySet
                {
                    { "ImageQuality", new BitmapTypedValue(quality, PropertyType.Single) },
                };
                var encoder = WaitResult(BitmapEncoder.CreateAsync(BitmapEncoder.JpegEncoderId, output, options));
                encoder.SetPixelData(format, BitmapAlphaMode.Ignore, width, height, 96.0, 96.0, pixels);
                if (scaledWidth != width || scaledHeight != height)
                {
                    var scale = encoder.BitmapTransform;
                    scale.ScaledWidth = scaledWidth;
                    scale.ScaledHeight = scaledHeight;
                    scale.InterpolationMode = BitmapInterpolationMode.Fant;
                }
                WaitAction(encoder.FlushAsync());
                if (output.Size > budget)
                    continue;
                var size = (uint)output.Size;
                var reader = new DataReader(output.GetInputStreamAt(0));
                if (WaitResult(reader.LoadAsync(size)) != size)
                    return "";
                var jpeg = new byte[size];
                reader.ReadBytes(jpeg);
                return Convert.ToBase64String(jpeg);
            }
        }
        return "";
    }

    /// <summary>Wait with a deadline on the worker's multithreaded apartment.</summary>
    private T WaitResult<T>(IAsyncOperation<T> operation)
    {
        lock (_gate)
        {
            if (_stopping)
            {
                operation.Cancel();
                throw new OperationCanceledException();
            }
        }
        var task = operation.AsTask();
        if (!task.Wait(AsyncTimeout))
        {
            operation.Cancel();
            throw new TimeoutException("The media session did not answer in time.");
        }
        if (task.IsFaulted)
            throw task.Exception!.GetBaseException();
        return operation.GetResults();
    }

    /// <summary>Wait with a deadline for an action with no result.</summary>
    private void WaitAction(IAsyncAction action)
    {
        lock (_gate)
        {
            if (_stopping)
            {
                action.Cancel();
                throw new OperationCanceledException();
            }
        }
        var task = action.AsTask();
        if (!task.Wait(AsyncTimeout))
        {
            action.Cancel();
            throw new TimeoutException("The media session did not answer in time.");
        }
        if (task.IsFaulted)
            throw task.Exception!.GetBaseException();
    }
}
