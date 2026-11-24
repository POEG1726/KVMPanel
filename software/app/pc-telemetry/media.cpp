/*
 * media.cpp
 * Created on Nov 24, 2026
 * Author: @POEG1726
 */

#define NOMINMAX
#include "media.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace {
using namespace std::chrono_literals;
using namespace winrt::Windows::Graphics::Imaging;
using namespace winrt::Windows::Media::Control;
using namespace winrt::Windows::Storage::Streams;
using Session = GlobalSystemMediaTransportControlsSession;
using Manager = GlobalSystemMediaTransportControlsSessionManager;
using PlaybackStatus = GlobalSystemMediaTransportControlsSessionPlaybackStatus;
using Clock = std::chrono::steady_clock;
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

constexpr uint32_t cover_budget = 4096;
constexpr uint32_t max_cover_dimension = 96;
constexpr auto async_timeout = 600ms;
constexpr auto snapshot_interval = 1s;
constexpr auto snapshot_lifetime = 5s;

enum class Command { previous, toggle, next };

struct Track {
    std::string id;
    winrt::hstring title, artist, album, source;
    std::string cover;
};

struct Action {
    Command command;
    std::string track;
};

struct Cache {
    std::mutex lock;
    std::condition_variable wake;
    std::thread worker;
    Json snapshot{nullptr, cJSON_Delete};
    std::optional<Action> action;
    Clock::time_point observed{};
    Clock::time_point requested{};
    bool refresh = false;
    bool stopping = false;
};

Cache cache;

/** @brief Wait with a deadline on the worker's multithreaded apartment. */
template<typename Operation>
auto wait_result(const Operation& operation)
{
    using winrt::Windows::Foundation::AsyncStatus;
    {
        const std::lock_guard guard(cache.lock);
        if (cache.stopping) {
            operation.Cancel();
            throw winrt::hresult_canceled();
        }
    }
    const auto status = operation.wait_for(async_timeout);
    if (status == AsyncStatus::Started) {
        operation.Cancel();
        throw winrt::hresult_error(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
    }
    return operation.GetResults();
}

/** @brief Keep valid UTF-8 when truncating text to the USB card budget. */
std::string card_text(const winrt::hstring& text)
{
    constexpr size_t limit = 120;
    auto value = winrt::to_string(text);
    if (value.size() <= limit)
        return value;
    size_t end = limit;
    while (end && (static_cast<unsigned char>(value[end]) & 0xc0u) == 0x80u)
        --end;
    value.resize(end);
    return value;
}

std::string base64(const winrt::com_array<uint8_t>& bytes)
{
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string result;
    result.reserve(4 * ((bytes.size() + 2u) / 3u));
    for (uint32_t i = 0; i < bytes.size(); i += 3u) {
        const bool has_second = i + 1u < bytes.size();
        const bool has_third = i + 2u < bytes.size();
        const uint32_t value = (static_cast<uint32_t>(bytes[i]) << 16u) |
            (has_second ? (static_cast<uint32_t>(bytes[i + 1u]) << 8u) : 0u) |
            (has_third ? bytes[i + 2u] : 0u);
        result.push_back(alphabet[(value >> 18u) & 63u]);
        result.push_back(alphabet[(value >> 12u) & 63u]);
        result.push_back(has_second ? alphabet[(value >> 6u) & 63u] : '=');
        result.push_back(has_third ? alphabet[value & 63u] : '=');
    }
    return result;
}

/** @brief Fit artwork to a square without upscaling or changing its aspect ratio. */
std::pair<uint32_t, uint32_t> fit_cover(uint32_t width, uint32_t height, uint32_t edge)
{
    const auto scale = std::min(std::max(width, height), edge);
    const auto longest = std::max(width, height);
    return {
        std::max(1u, width * scale / longest),
        std::max(1u, height * scale / longest)
    };
}

/** @brief Re-encode one bounded thumbnail for the board's PNG decoder. */
std::string cover_png(const IRandomAccessStream& source)
{
    if (!source || source.Size() == 0 || source.Size() > 4u * 1024u * 1024u)
        return {};
    auto decoder = wait_result(BitmapDecoder::CreateAsync(source));
    const uint32_t source_width = decoder.PixelWidth();
    const uint32_t source_height = decoder.PixelHeight();
    if (!source_width || !source_height || source_width > 4096u || source_height > 4096u)
        return {};

    const auto [width, height] = fit_cover(source_width, source_height, max_cover_dimension);
    BitmapTransform transform;
    transform.ScaledWidth(width);
    transform.ScaledHeight(height);
    transform.InterpolationMode(BitmapInterpolationMode::Fant);
    constexpr auto format = BitmapPixelFormat::Bgra8;
    constexpr auto alpha = BitmapAlphaMode::Straight;
    const auto pixels = wait_result(decoder.GetPixelDataAsync(
        format, alpha, transform, ExifOrientationMode::IgnoreExifOrientation,
        ColorManagementMode::DoNotColorManage)).DetachPixelData();
    if (pixels.size() != width * height * 4u)
        return {};

    uint32_t prior_edge = 0;
    for (const uint32_t edge : {96u, 64u, 48u, 32u, 24u}) {
        const auto [scaled_width, scaled_height] = fit_cover(width, height, edge);
        const auto actual_edge = std::max(scaled_width, scaled_height);
        if (actual_edge == prior_edge)
            continue;
        prior_edge = actual_edge;
        InMemoryRandomAccessStream output;
        auto encoder = wait_result(BitmapEncoder::CreateAsync(BitmapEncoder::PngEncoderId(), output));
        encoder.SetPixelData(format, alpha, width, height, 96.0, 96.0, pixels);
        if (scaled_width != width || scaled_height != height) {
            auto scale = encoder.BitmapTransform();
            scale.ScaledWidth(scaled_width);
            scale.ScaledHeight(scaled_height);
            scale.InterpolationMode(BitmapInterpolationMode::Fant);
        }
        wait_result(encoder.FlushAsync());
        if (output.Size() > cover_budget)
            continue;
        const auto size = static_cast<uint32_t>(output.Size());
        DataReader reader(output.GetInputStreamAt(0));
        if (wait_result(reader.LoadAsync(size)) != size)
            return {};
        winrt::com_array<uint8_t> png(size);
        reader.ReadBytes(png);
        return base64(png);
    }
    return {};
}

/** @brief Assign an opaque track ID that also changes when the app restarts. */
std::string new_track_id()
{
    GUID id{};
    winrt::check_hresult(CoCreateGuid(&id));
    return winrt::to_string(winrt::to_hstring(winrt::guid{id}));
}

void add_text(cJSON *object, const char *key, const winrt::hstring& value)
{
    if (value.empty())
        cJSON_AddNullToObject(object, key);
    else
        cJSON_AddStringToObject(object, key, card_text(value).c_str());
}

/** @brief Report position relative to the beginning of the media item. */
void add_timeline(cJSON *object, const Session& session, bool playing, double rate)
{
    using Seconds = std::chrono::duration<double>;
    auto timeline = session.GetTimelineProperties();
    const auto start = timeline.StartTime();
    const auto end = timeline.EndTime();
    const double duration = Seconds(end - start).count();
    if (duration > 0)
        cJSON_AddNumberToObject(object, "duration_s", duration);
    else
        cJSON_AddNullToObject(object, "duration_s");

    double position = Seconds(timeline.Position() - start).count();
    const auto updated = timeline.LastUpdatedTime();
    if (position < 0 || (duration <= 0 && position == 0)) {
        cJSON_AddNullToObject(object, "position_s");
        return;
    }
    if (playing && updated.time_since_epoch().count() != 0 &&
        std::isfinite(rate) && rate > 0) {
        const auto age = Seconds(winrt::clock::now() - updated).count();
        if (age > 0)
            position += age * rate;
    }
    cJSON_AddNumberToObject(object, "position_s",
        duration > 0 ? std::min(position, duration) : position);
}

/** @brief Apply a control only while the displayed track remains current. */
void execute_action(const Session& session, const Action& action, const Track& track)
{
    if (action.track != track.id)
        return;
    const auto controls = session.GetPlaybackInfo().Controls();
    switch (action.command) {
    case Command::previous:
        if (controls.IsPreviousEnabled())
            wait_result(session.TrySkipPreviousAsync());
        break;
    case Command::toggle:
        if (controls.IsPlayPauseToggleEnabled())
            wait_result(session.TryTogglePlayPauseAsync());
        break;
    case Command::next:
        if (controls.IsNextEnabled())
            wait_result(session.TrySkipNextAsync());
        break;
    }
}

/** @brief Refresh the current session and read the cover only when the track changes. */
Json refresh_media(const Manager& manager, Track& track, const std::optional<Action>& action)
{
    auto session = manager.GetCurrentSession();
    if (!session) {
        track = {};
        return {nullptr, cJSON_Delete};
    }
    auto properties = wait_result(session.TryGetMediaPropertiesAsync());
    if (!properties) {
        track = {};
        return {nullptr, cJSON_Delete};
    }
    auto title = properties.Title();
    auto artist = properties.Artist();
    auto album = properties.AlbumTitle();
    auto source = session.SourceAppUserModelId();
    if (track.id.empty() || track.title != title || track.artist != artist ||
        track.album != album || track.source != source) {
        track = {new_track_id(), std::move(title), std::move(artist),
            std::move(album), std::move(source), {}};
        try {
            if (auto thumbnail = properties.Thumbnail())
                track.cover = cover_png(wait_result(thumbnail.OpenReadAsync()));
        } catch (const winrt::hresult_error&) {
            // Some sessions provide no usable artwork. Keep the text and controls.
        }
    }

    if (action) {
        try {
            execute_action(session, *action, track);
        } catch (const winrt::hresult_error&) {
            // Playback apps can disappear or refuse a control between samples.
        }
    }
    Json result(cJSON_CreateObject(), cJSON_Delete);
    if (result) {
        cJSON_AddStringToObject(result.get(), "id", track.id.c_str());
        add_text(result.get(), "title", track.title);
        add_text(result.get(), "artist", track.artist);
        add_text(result.get(), "source", track.source);
        const auto info = session.GetPlaybackInfo();
        const auto status = info.PlaybackStatus();
        if (status == PlaybackStatus::Closed || status == PlaybackStatus::Changing)
            cJSON_AddNullToObject(result.get(), "playing");
        else
            cJSON_AddBoolToObject(result.get(), "playing", status == PlaybackStatus::Playing);
        const auto rate = info.PlaybackRate();
        add_timeline(result.get(), session, status == PlaybackStatus::Playing, rate ? rate.Value() : 1.0);
        if (track.cover.empty())
            cJSON_AddNullToObject(result.get(), "cover");
        else
            cJSON_AddStringToObject(result.get(), "cover", track.cover.c_str());
    }
    return result;
}

/** @brief Keep WinRT calls and image decoding off the USB and UI threads. */
void poll_media()
{
    Manager manager{nullptr};
    Track track;
    Clock::time_point retry{};
    while (true) {
        std::optional<Action> action;
        {
            std::unique_lock guard(cache.lock);
            cache.wake.wait(guard, [] { return cache.stopping || cache.refresh || cache.action; });
            if (cache.stopping)
                return;
            cache.refresh = false;
            action = std::exchange(cache.action, std::nullopt);
        }
        Json result(nullptr, cJSON_Delete);
        try {
            if (!manager && Clock::now() >= retry)
                manager = wait_result(Manager::RequestAsync());
            if (manager)
                result = refresh_media(manager, track, action);
        } catch (const winrt::hresult_error&) {
            manager = nullptr;
            track = {};
            retry = Clock::now() + 3s;
        }
        const std::lock_guard guard(cache.lock);
        cache.snapshot = std::move(result);
        cache.observed = Clock::now();
    }
}

void media_worker() noexcept
{
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        struct Apartment {
            ~Apartment() { winrt::uninit_apartment(); }
        } apartment;
        poll_media();
    } catch (...) {
        // An unsupported WinRT runtime leaves the cache empty.
    }
}
}

BOOL media_start(void)
{
    const std::lock_guard guard(cache.lock);
    if (cache.stopping)
        return FALSE;
    if (cache.worker.joinable())
        return TRUE;
    try {
        cache.worker = std::thread(media_worker);
    } catch (...) {
        return FALSE;
    }
    return TRUE;
}

void media_stop(void)
{
    std::thread worker;
    {
        const std::lock_guard guard(cache.lock);
        if (!cache.worker.joinable())
            return;
        cache.stopping = true;
        worker = std::move(cache.worker);
        cache.wake.notify_one();
    }
    worker.join();
    const std::lock_guard guard(cache.lock);
    cache.snapshot.reset();
    cache.observed = {};
    cache.requested = {};
    cache.action.reset();
    cache.refresh = false;
    cache.stopping = false;
}

cJSON *media_snapshot(void)
{
    const std::lock_guard guard(cache.lock);
    const auto now = Clock::now();
    if (cache.worker.joinable() && !cache.stopping && now - cache.requested >= snapshot_interval) {
        cache.requested = now;
        cache.refresh = true;
        cache.wake.notify_one();
    }
    return cache.snapshot && now - cache.observed < snapshot_lifetime ?
        cJSON_Duplicate(cache.snapshot.get(), true) : nullptr;
}

void media_action(const char *action)
{
    if (!action)
        return;
    std::optional<Command> command;
    if (std::strcmp(action, "previous") == 0)
        command = Command::previous;
    else if (std::strcmp(action, "toggle") == 0)
        command = Command::toggle;
    else if (std::strcmp(action, "next") == 0)
        command = Command::next;
    if (!command)
        return;
    const std::lock_guard guard(cache.lock);
    const auto id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cache.snapshot.get(), "id"));
    if (id && cache.worker.joinable() && !cache.stopping &&
        Clock::now() - cache.observed < snapshot_lifetime) {
        cache.action = Action{*command, id};
        cache.wake.notify_one();
    }
}
