/*
 * companion_view.c
 * Created on Nov 24, 2026
 * Author: @POEG1726
 */

#include "companion_view.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    SHELL = 0x101722, SURFACE = 0x182331, TEXT = 0xf0f6fc,
    MUTED = 0x92a7ba, ACCENT = 0x77ddc2, ALERT = 0xffad76,
    MAX_QUOTAS = 12, MAX_APPS = 32, COVER_BYTES = 4096, COVER_EDGE = 96, LLM_POINTS = 60
};

typedef struct {
    lv_obj_t *container, *name, *used, *bar, *reset;
} QuotaRow;

typedef struct {
    lv_obj_t *container, *cells[5];
} AppRow;

static lv_obj_t *clock_label, *date_label, *home_media;
static lv_obj_t *quotas_box, *quotas_empty, *apps_box, *apps_empty;
static lv_obj_t *sort_buttons[4], *sort_labels[4];
static lv_obj_t *media_empty, *media_card, *media_image, *media_title, *media_details;
static lv_obj_t *media_position, *media_progress, *media_feedback, *play_label;
static lv_obj_t *media_buttons[3];
static lv_obj_t *llm_state, *llm_model, *llm_stats, *llm_chart, *llm_info;
static lv_obj_t *llm_values[2], *llm_notes[2];
static lv_chart_series_t *llm_series;
static lv_obj_t *ai_body, *llm_card, *quota_column, *llm_button, *llm_button_label, *llm_feedback;
static companion_llm_action_fn send_llm_action;
static const char *llm_requested;           /* "start" or "load" while a request is out */
static char llm_from[25];                   /* state when the button was pressed */
static bool llm_pending, llm_waiting;       /* kvmd reply outstanding; waiting for the state to change */
static uint32_t llm_request_tick;
static companion_media_action_fn send_media_action;
static cJSON *snapshot;
static QuotaRow quotas[MAX_QUOTAS];
static AppRow apps[MAX_APPS];
static unsigned quota_count, app_count, sort_by;
static uint32_t media_sample_tick, media_request_tick;
static bool media_request_pending;
static uint8_t cover_bytes[COVER_BYTES];
static lv_image_dsc_t cover_image;
static const char *const app_keys[] = {"cpu_pct", "memory_bytes", "disk_bps", "gpu_pct"};

static const cJSON *field(const cJSON *object, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(object, key);
}

static const char *text(const cJSON *object, const char *key)
{
    const char *value = cJSON_GetStringValue(field(object, key));
    return value ? value : "";
}

static double number(const cJSON *object, const char *key)
{
    return cJSON_GetNumberValue(field(object, key));
}

static void change_label(lv_obj_t *obj, const char *value)
{
    if (strcmp(lv_label_get_text(obj), value) != 0)
        lv_label_set_text(obj, value);
}

static lv_obj_t *label(lv_obj_t *parent, const char *value, unsigned color)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_label_set_text(obj, value);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    return obj;
}

static lv_obj_t *card(lv_obj_t *parent, lv_flex_flow_t flow, unsigned color)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_set_size(obj, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_scrollable(obj, false);
    lv_obj_set_flex_flow(obj, flow);
    lv_obj_set_flex_align(obj, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(obj, 12, 0);
    lv_obj_set_style_pad_gap(obj, 8, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    return obj;
}

static lv_obj_t *button(lv_obj_t *parent, const char *value, lv_event_cb_t callback, const void *arg)
{
    lv_obj_t *obj = lv_button_create(parent);
    lv_obj_add_event_cb(obj, callback, LV_EVENT_CLICKED, (void *)arg);
    lv_obj_center(label(obj, value, TEXT));
    return obj;
}

static void stretch_label(lv_obj_t *obj, unsigned grow)
{
    lv_obj_set_width(obj, 0);
    lv_obj_set_flex_grow(obj, grow);
    lv_label_set_long_mode(obj, LV_LABEL_LONG_DOT);
}

/** @brief Format a duration without a leading hour field for short tracks. */
static void elapsed(char *out, size_t size, double seconds)
{
    const unsigned value = (unsigned)fmin(fmax(seconds, 0), 31 * 86400);
    if (value >= 3600)
        snprintf(out, size, "%u:%02u:%02u", value / 3600, value / 60 % 60, value % 60);
    else
        snprintf(out, size, "%u:%02u", value / 60, value % 60);
}

/** @brief Keep unavailable metrics distinct from measured zero. */
static void app_value(char *out, size_t size, double value, unsigned column)
{
    if (!isfinite(value) || value < 0) {
        snprintf(out, size, "—");
    } else if (column == 0 || column == 3) {
        snprintf(out, size, value > 10 || value == 0 ? "%.0f%%" : "%.1f%%", value);
    } else if (column == 1) {
        if (value >= 1073741824.)
            snprintf(out, size, "%.1f GiB", value / 1073741824.);
        else
            snprintf(out, size, "%.0f MiB", value / 1048576.);
    } else if (value >= 1000000.) {
        snprintf(out, size, "%.1f MB/s", value / 1000000.);
    } else if (value >= 1000.) {
        snprintf(out, size, "%.1f kB/s", value / 1000.);
    } else {
        snprintf(out, size, "%.0f B/s", value);
    }
}

static int compare_apps(const void *a, const void *b)
{
    const cJSON *const left = *(const cJSON *const *)a;
    const cJSON *const right = *(const cJSON *const *)b;
    const double l = number(left, app_keys[sort_by]), r = number(right, app_keys[sort_by]);
    const bool valid_l = isfinite(l) && l >= 0, valid_r = isfinite(r) && r >= 0;
    if (valid_l != valid_r)
        return valid_l ? -1 : 1;
    if (valid_l && l != r)
        return l > r ? -1 : 1;
    return strcmp(text(left, "name"), text(right, "name"));
}

static void show_applications(void)
{
    const cJSON *items[MAX_APPS], *item;
    unsigned count = 0;
    cJSON_ArrayForEach(item, field(snapshot, "applications")) {
        if (count == MAX_APPS)
            break;
        if (*text(item, "name"))
            items[count++] = item;
    }
    qsort(items, count, sizeof(items[0]), compare_apps);
    lv_obj_set_hidden(apps_empty, count != 0);
    for (unsigned i = 0; i < count; ++i) {
        AppRow *row = &apps[i];
        if (i >= app_count) {
            row->container = card(apps_box, LV_FLEX_FLOW_ROW, SURFACE);
            for (unsigned col = 0; col < 5; ++col) {
                row->cells[col] = label(row->container, "", col == 0 ? TEXT : MUTED);
                stretch_label(row->cells[col], col == 0 ? 2 : 1);
                if (col != 0)
                    lv_obj_set_style_text_font(row->cells[col], &lv_font_montserrat_16, 0);
            }
            ++app_count;
        }
        lv_obj_set_hidden(row->container, false);
        change_label(row->cells[0], text(items[i], "name"));
        for (unsigned col = 0; col < 4; ++col) {
            char value[24];
            app_value(value, sizeof(value), number(items[i], app_keys[col]), col);
            change_label(row->cells[col + 1], value);
        }
    }
    for (unsigned i = count; i < app_count; ++i)
        lv_obj_set_hidden(apps[i].container, true);
}

static void update_sort(void)
{
    static const char *const headings[] = {"CPU", "RAM", "I/O", "GPU"};
    for (unsigned i = 0; i < 4; ++i) {
        char heading[20];
        snprintf(heading, sizeof(heading), "%s%s", headings[i], i == sort_by ? " ↓" : "");
        change_label(sort_labels[i], heading);
        lv_obj_set_state(sort_buttons[i], LV_STATE_CHECKED, i == sort_by);
    }
}

static void sort_applications(lv_event_t *event)
{
    sort_by = *(const unsigned *)lv_event_get_user_data(event);
    update_sort();
    show_applications();
}

static void show_quota(QuotaRow *row, const cJSON *item, time_t now)
{
    const char *provider = text(item, "provider");
    if (strcmp(provider, "codex") == 0)
        provider = "Codex";
    else if (strcmp(provider, "claude") == 0)
        provider = "Claude Code";

    char name[88];
    const char *window = text(item, "label");
    snprintf(name, sizeof(name), "%s%s%s", provider, *window ? " · " : "", window);
    change_label(row->name, name);

    const double reset = number(item, "reset_at");
    const double observed = number(item, "observed_at");
    const double used = number(item, "used_percent");
    const bool clock_ready = now >= 1700000000;
    const bool reset_known = isfinite(reset) && reset > 0 && reset < 4102444800.;
    const bool expired = reset_known && clock_ready && reset <= (double)now;
    char usage[32] = "—";
    if (!expired && isfinite(used) && used >= 0)
        snprintf(usage, sizeof(usage), "%.0f%% used", used);
    change_label(row->used, usage);
    lv_bar_set_value(row->bar, !expired && isfinite(used) ? (int32_t)fmin(fmax(used, 0), 100) : 0, LV_ANIM_OFF);

    char info[100] = "Reset —";
    if (expired) {
        snprintf(info, sizeof(info), "Waiting for updated limits");
    } else if (reset_known && clock_ready) {
        const time_t when = (time_t)reset;
        struct tm limit;
        char at[32], in[24];
        if (localtime_r(&when, &limit) &&
            strftime(at, sizeof(at), reset - (double)now >= 86400 ? "%b %d %H:%M" : "%H:%M", &limit)) {
            elapsed(in, sizeof(in), reset - (double)now);
            snprintf(info, sizeof(info), "Resets %s · %s left", at, in);
        }
    }
    if (!expired && clock_ready && isfinite(observed) && observed > 0 && (double)now >= observed) {
        const double minutes = ((double)now - observed) / 60;
        size_t len = strlen(info);
        if (minutes < 1)
            snprintf(info + len, sizeof(info) - len, " · Updated now");
        else if (minutes < 1440)
            snprintf(info + len, sizeof(info) - len, " · %.0f min ago", minutes);
        else
            snprintf(info + len, sizeof(info) - len, " · %.0f day(s) ago", minutes / 1440);
    }
    change_label(row->reset, info);
}

static void show_quotas(time_t now)
{
    const cJSON *item;
    unsigned count = 0;
    cJSON_ArrayForEach(item, field(snapshot, "quotas")) {
        if (count == MAX_QUOTAS)
            break;
        if (!*text(item, "provider"))
            continue;
        QuotaRow *row = &quotas[count];
        if (count >= quota_count) {
            row->container = card(quotas_box, LV_FLEX_FLOW_COLUMN, SURFACE);
            lv_obj_set_flex_align(row->container, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
            row->name = label(row->container, "", TEXT);
            row->used = label(row->container, "", ACCENT);
            row->bar = lv_bar_create(row->container);
            lv_obj_set_size(row->bar, lv_pct(100), 9);
            row->reset = label(row->container, "", MUTED);
            lv_obj_set_width(row->reset, lv_pct(100));
            ++quota_count;
        }
        lv_obj_set_hidden(row->container, false);
        show_quota(row, item, now);
        ++count;
    }
    lv_obj_set_hidden(quotas_empty, count != 0);
    for (unsigned i = count; i < quota_count; ++i)
        lv_obj_set_hidden(quotas[i].container, true);
}

/** @brief Decode the small standard base64 PNG sent by the Windows companion. */
static size_t decode_cover(const char *encoded)
{
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const size_t len = strlen(encoded);
    if (len == 0 || len % 4 || len > 4 * ((sizeof(cover_bytes) + 2) / 3))
        return 0;
    size_t bytes = 0;
    for (size_t i = 0; i < len; i += 4) {
        const char *a = strchr(alphabet, encoded[i]), *b = strchr(alphabet, encoded[i + 1]);
        const char *c = strchr(alphabet, encoded[i + 2]), *d = strchr(alphabet, encoded[i + 3]);
        if (!a || !b || (!c && encoded[i + 2] != '=') || (!d && encoded[i + 3] != '=') ||
            (!c && d) || ((!c || !d) && i + 4 != len))
            return 0;
        if (bytes + 1u + (c != NULL) + (d != NULL) > sizeof(cover_bytes))
            return 0;
        cover_bytes[bytes++] = (uint8_t)(((a - alphabet) << 2) | ((b - alphabet) >> 4));
        if (c)
            cover_bytes[bytes++] = (uint8_t)(((b - alphabet) << 4) | ((c - alphabet) >> 2));
        if (d)
            cover_bytes[bytes++] = (uint8_t)(((c - alphabet) << 6) | (d - alphabet));
    }
    return bytes;
}

static uint32_t png_number(const uint8_t *bytes)
{
    return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
           ((uint32_t)bytes[2] << 8) | bytes[3];
}

/** @brief Reject oversized images and compressed profile or text metadata before decoding. */
static bool validate_png(size_t len, uint32_t *width, uint32_t *height)
{
    static const uint8_t magic[] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a};
    if (len < 33 || memcmp(cover_bytes, magic, sizeof(magic)) ||
        png_number(cover_bytes + 8) != 13 || memcmp(cover_bytes + 12, "IHDR", 4))
        return false;
    *width = png_number(cover_bytes + 16);
    *height = png_number(cover_bytes + 20);
    if (!*width || !*height || *width > COVER_EDGE || *height > COVER_EDGE)
        return false;
    for (size_t offset = 8; len - offset >= 12;) {
        const uint32_t size = png_number(cover_bytes + offset);
        const char *chunk = (const char *)cover_bytes + offset + 4;
        if (size > len - offset - 12 || !memcmp(chunk, "iCCP", 4) ||
            !memcmp(chunk, "zTXt", 4) || !memcmp(chunk, "iTXt", 4))
            return false;
        offset += (size_t)size + 12;
        if (!memcmp(chunk, "IEND", 4))
            return size == 0 && offset == len;
    }
    return false;
}

static void show_cover(const char *encoded)
{
    lv_image_cache_drop(&cover_image);
    lv_image_set_src(media_image, NULL);
    uint32_t width, height;
    const size_t len = decode_cover(encoded);
    const bool valid = validate_png(len, &width, &height);
    lv_obj_set_hidden(media_image, !valid);
    if (!valid)
        return;
    cover_image = (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RAW_ALPHA,
                   .w = (uint16_t)width, .h = (uint16_t)height},
        .data_size = (uint32_t)len, .data = cover_bytes,
    };
    lv_image_set_src(media_image, &cover_image);
}

static void media_enabled(bool available)
{
    for (unsigned i = 0; i < 3; ++i)
        lv_obj_set_state(media_buttons[i], LV_STATE_DISABLED, !available || media_request_pending);
}

static void request_media(lv_event_t *event)
{
    const char *action = lv_event_get_user_data(event);
    if (!send_media_action(action)) {
        change_label(media_feedback, "Media control unavailable");
        return;
    }
    media_request_tick = lv_tick_get();
    media_request_pending = true;
    change_label(media_feedback, "");
    media_enabled(true);
}

void companion_view_media_result(bool ok)
{
    if (!media_request_pending)
        return;
    media_request_pending = false;
    change_label(media_feedback, ok ? "" : "Media control unavailable");
    media_enabled(*text(field(snapshot, "media"), "title") != '\0');
}

static void show_position(void)
{
    const cJSON *media = field(snapshot, "media");
    if (!*text(media, "title"))
        return;
    double position = number(media, "position_s");
    const double duration = number(media, "duration_s");
    const bool have_position = isfinite(position) && position >= 0;
    const bool have_duration = isfinite(duration) && duration > 0;
    if (have_position && cJSON_IsTrue(field(media, "playing")))
        position += lv_tick_elaps(media_sample_tick) / 1000.0;
    if (have_duration)
        position = fmin(position, duration);
    char at[24] = "—", total[24] = "—", line[64];
    if (have_position)
        elapsed(at, sizeof(at), position);
    if (have_duration)
        elapsed(total, sizeof(total), duration);
    snprintf(line, sizeof(line), "%s / %s", at, total);
    change_label(media_position, line);
    lv_obj_set_hidden(media_progress, !(have_position && have_duration));
    if (have_position && have_duration)
        lv_bar_set_value(media_progress, (int32_t)(1000 * position / duration), LV_ANIM_OFF);
}

static void show_media(void)
{
    const cJSON *media = field(snapshot, "media");
    const char *title = text(media, "title");
    const char *artist = text(media, "artist");
    const char *source = text(media, "source");
    const bool available = *title != '\0';
    lv_obj_set_hidden(media_empty, available);
    lv_obj_set_hidden(media_card, !available);
    lv_obj_set_hidden(home_media, !available);
    media_enabled(available);
    if (!available)
        return;
    char line[280];
    snprintf(line, sizeof(line), "%s%s%s", artist, *artist && *source ? " · " : "", source);
    change_label(media_title, title);
    change_label(media_details, line);
    snprintf(line, sizeof(line), "%s  %s", cJSON_IsTrue(field(media, "playing")) ? "Playing" : "Paused", title);
    change_label(home_media, line);
    change_label(play_label, cJSON_IsTrue(field(media, "playing")) ? "Pause" : "Play");
    show_position();
}

/** @brief A compact token count such as 164k or 1.2M. */
static void tokens(char *out, size_t size, double value)
{
    if (value >= 1e6)
        snprintf(out, size, "%.1fM", value / 1e6);
    else if (value >= 1e3)
        snprintf(out, size, "%.0fk", value / 1e3);
    else
        snprintf(out, size, "%.0f", value);
}

static void show_rate(unsigned index, double value, bool live, const char *format, const char *idle_note)
{
    char line[32] = "-";
    if (isfinite(value) && value >= 0)
        snprintf(line, sizeof(line), format, value);
    change_label(llm_values[index], line);
    lv_obj_set_style_text_color(llm_values[index], lv_color_hex(live ? TEXT : MUTED), 0);
    change_label(llm_notes[index], live ? "live" : isfinite(value) ? idle_note : "");
}

static void show_llm_history(const cJSON *history)
{
    const int count = cJSON_GetArraySize(history);
    double top = 0;
    for (int i = 0; i < count; ++i)
        top = fmax(top, cJSON_GetNumberValue(cJSON_GetArrayItem(history, i)));
    lv_chart_set_axis_range(llm_chart, LV_CHART_AXIS_PRIMARY_Y, 0, (int32_t)fmax(100, ceil(top * 1.1 / 50) * 50));
    /* newest sample on the left, like the other Dashboard charts */
    for (int id = 0; id < LLM_POINTS; ++id) {
        const double v = id < count ? cJSON_GetNumberValue(cJSON_GetArrayItem(history, count - 1 - id)) : NAN;
        lv_chart_set_series_value_by_id(llm_chart, llm_series, (uint32_t)id,
                                        isfinite(v) && v >= 0 ? (int32_t)lround(v) : LV_CHART_POINT_NONE);
    }
    lv_chart_refresh(llm_chart);
}

/** @brief Offer Start (offline, PC has a start command) or Load (no model); hold it while the PC acts. */
static void show_llm_button(const cJSON *llm, const char *state)
{
    if (llm_waiting && strcmp(state, llm_from) != 0) {
        llm_waiting = false;
        change_label(llm_feedback, "");
    }
    const char *action = !strcmp(state, "offline") && cJSON_IsTrue(field(llm, "can_start")) ? "start"
                         : !strcmp(state, "unloaded")                                       ? "load"
                                                                                            : NULL;
    const bool busy = llm_pending || llm_waiting;
    lv_obj_set_hidden(llm_button, !action);
    if (!action)
        return;
    const bool start = !strcmp(busy && llm_requested ? llm_requested : action, "start");
    change_label(llm_button_label, busy ? (start ? "Starting Basalt..." : "Loading model...")
                                        : (start ? "Start Basalt" : "Load model"));
    lv_obj_set_state(llm_button, LV_STATE_DISABLED, busy);
}

static void request_llm(lv_event_t *event)
{
    (void)event;
    const cJSON *llm = field(snapshot, "llm");
    const char *state = text(llm, "state");
    const char *action = !strcmp(state, "offline") ? "start" : !strcmp(state, "unloaded") ? "load" : NULL;
    if (!action || llm_pending || llm_waiting)
        return;
    if (!send_llm_action(action)) {
        change_label(llm_feedback, "Request failed");
        return;
    }
    llm_requested = action;
    snprintf(llm_from, sizeof(llm_from), "%s", state);
    llm_pending = true;
    llm_request_tick = lv_tick_get();
    change_label(llm_feedback, "");
    show_llm_button(llm, state);
}

void companion_view_llm_result(bool ok)
{
    if (!llm_pending)
        return;
    llm_pending = false;
    llm_waiting = ok;
    llm_request_tick = lv_tick_get();
    change_label(llm_feedback, ok ? "" : "Request refused");
    const cJSON *llm = field(snapshot, "llm");
    show_llm_button(llm, text(llm, "state"));
}

/** @brief Two columns on a landscape screen (LLM left, limits right), stacked when portrait. */
static void layout_ai(bool wide)
{
    lv_obj_set_flex_flow(ai_body, wide ? LV_FLEX_FLOW_ROW : LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ai_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_width(llm_card, wide ? 0 : lv_pct(100));
    lv_obj_set_flex_grow(llm_card, wide ? 3 : 0);
    lv_obj_set_width(quota_column, wide ? 0 : lv_pct(100));
    lv_obj_set_flex_grow(quota_column, wide ? 2 : 0);
    lv_obj_set_height(llm_chart, wide ? 320 : 100);
    for (unsigned i = 0; i < 2; ++i)
        lv_obj_set_style_text_font(llm_values[i], wide ? &lv_font_montserrat_48 : &lv_font_montserrat_28, 0);
}

static void ai_resized(lv_event_t *event)
{
    lv_obj_t *page = lv_event_get_target(event);
    layout_ai(lv_obj_get_width(page) > lv_obj_get_height(page));
}

/** @brief Basalt state, speeds and the 60 s decode chart; speeds only while a model is up.
 *  ASCII separators only: the bundled fonts have no glyph for U+00B7 or U+2014. */
static void show_llm(void)
{
    const cJSON *llm = field(snapshot, "llm");
    const char *state = text(llm, "state"), *model = text(llm, "model");
    const bool down = !cJSON_IsObject(llm) || !strcmp(state, "offline") || !strcmp(state, "unloaded") ||
                      !strcmp(state, "loading") || !strcmp(state, "asleep");
    char heading[32], detail[200];
    unsigned color = MUTED;
    snprintf(detail, sizeof(detail), "%s", *model ? model : !strcmp(state, "loading") ? "Loading model" : "-");
    if (!cJSON_IsObject(llm)) {
        snprintf(heading, sizeof(heading), "No data");
        snprintf(detail, sizeof(detail), "Waiting for the PC companion");
    } else if (!strcmp(state, "offline")) {
        snprintf(heading, sizeof(heading), "Offline");
        snprintf(detail, sizeof(detail), cJSON_IsTrue(field(llm, "can_start"))
                                             ? "Basalt is not running"
                                             : "Basalt is not running; no start command set on the PC");
    } else if (!strcmp(state, "unloaded")) {
        snprintf(heading, sizeof(heading), "No model");
        snprintf(detail, sizeof(detail), "Basalt online, no model loaded");
    } else if (!strcmp(state, "loading")) {
        const double percent = number(llm, "load_percent");
        snprintf(heading, sizeof(heading), isfinite(percent) ? "Loading %.0f%%" : "Loading", percent);
        color = ALERT;
    } else if (!strcmp(state, "asleep")) {
        snprintf(heading, sizeof(heading), "Asleep");
    } else if (!strcmp(state, "generating")) {
        snprintf(heading, sizeof(heading), "Generating");
        color = ACCENT;
    } else if (!strcmp(state, "reading")) {
        snprintf(heading, sizeof(heading), "Prefill");
        color = ACCENT;
    } else {
        snprintf(heading, sizeof(heading), "%c%s", state[0] ? state[0] - 'a' + 'A' : '?', state[0] ? state + 1 : "");
    }
    change_label(llm_state, heading);
    lv_obj_set_style_text_color(llm_state, lv_color_hex(color), 0);
    change_label(llm_model, detail);
    show_llm_button(llm, state);
    lv_obj_set_hidden(llm_stats, down);
    lv_obj_set_hidden(llm_chart, down);
    lv_obj_set_hidden(llm_info, down);
    if (down)
        return;

    show_rate(0, number(llm, "decode_tok_s"), cJSON_IsTrue(field(llm, "decode_live")), "%.1f tok/s", "last request");
    show_rate(1, number(llm, "prefill_tok_s"), cJSON_IsTrue(field(llm, "prefill_live")), "%.0f tok/s", "last read");
    show_llm_history(field(llm, "decode_history"));

    char info[160] = "", part[48], used[16], limit[16];
    const double active = number(llm, "slots_active"), total = number(llm, "slots_total");
    const double queued = number(llm, "queued"), ttft = number(llm, "ttft_s");
    const double context = number(llm, "context_tokens"), context_max = number(llm, "context_max");
    if (isfinite(active) && isfinite(total)) {
        snprintf(part, sizeof(part), "Slots %.0f/%.0f", active, total);
        strncat(info, part, sizeof(info) - strlen(info) - 1);
    }
    if (isfinite(queued) && queued > 0) {
        snprintf(part, sizeof(part), "%sQueue %.0f", *info ? "  |  " : "", queued);
        strncat(info, part, sizeof(info) - strlen(info) - 1);
    }
    if (isfinite(ttft)) {
        snprintf(part, sizeof(part), "%sTTFT %.2f s", *info ? "  |  " : "", ttft);
        strncat(info, part, sizeof(info) - strlen(info) - 1);
    }
    if (isfinite(context) && isfinite(context_max) && context_max > 0) {
        tokens(used, sizeof(used), context);
        tokens(limit, sizeof(limit), context_max);
        snprintf(part, sizeof(part), "%sCtx %s / %s", *info ? "  |  " : "", used, limit);
        strncat(info, part, sizeof(info) - strlen(info) - 1);
    }
    change_label(llm_info, info);
}

void companion_view_update(const cJSON *message)
{
    const cJSON *previous = field(snapshot, "media");
    const cJSON *media = field(message, "media");
    const bool track_changed = strcmp(text(media, "id"), text(previous, "id")) != 0;
    const bool playback_changed = !cJSON_Compare(field(media, "playing"), field(previous, "playing"), true);
    const bool position_changed = !cJSON_Compare(field(media, "position_s"), field(previous, "position_s"), true);
    if (track_changed || playback_changed || position_changed)
        media_sample_tick = lv_tick_get();

    const cJSON *cover = field(media, "cover");
    if (track_changed || (cJSON_IsString(cover) && strcmp(text(media, "cover"), text(previous, "cover")) != 0))
        show_cover(text(media, "cover"));
    if (track_changed || !message) {
        media_request_pending = false;
        change_label(media_feedback, "");
    }

    cJSON *next = message ? cJSON_Duplicate(message, true) : NULL;
    if (message && !next)
        return;
    cJSON_Delete(snapshot);
    snapshot = next;
    show_applications();
    show_quotas(time(NULL));
    show_media();
    show_llm();
}

void companion_view_tick(lv_timer_t *timer)
{
    (void)timer;
    const time_t now = time(NULL);
    struct tm local;
    char at[12] = "—:—", date[48] = "Clock not synchronized";
    if (now >= 1700000000 && localtime_r(&now, &local)) {
        strftime(at, sizeof(at), "%H:%M", &local);
        strftime(date, sizeof(date), "%A · %B %d", &local);
    }
    change_label(clock_label, at);
    change_label(date_label, date);
    show_quotas(now);
    show_position();
    if (media_request_pending && lv_tick_elaps(media_request_tick) >= 5000)
        companion_view_media_result(false);
    if (llm_pending && lv_tick_elaps(llm_request_tick) >= 5000)
        companion_view_llm_result(false);
    if (llm_waiting && lv_tick_elaps(llm_request_tick) >= 300000) {
        llm_waiting = false;
        change_label(llm_feedback, "No response from Basalt");
        show_llm();
    }
}

void companion_view_create(lv_obj_t *home, lv_obj_t *ai, lv_obj_t *applications, lv_obj_t *media,
                           companion_media_action_fn media_action, companion_llm_action_fn llm_action)
{
    send_media_action = media_action;
    send_llm_action = llm_action;
    lv_obj_t *clock_card = card(home, LV_FLEX_FLOW_COLUMN, SURFACE);
    clock_label = label(clock_card, "", TEXT);
    lv_obj_set_style_text_font(clock_label, &lv_font_montserrat_48, 0);
    date_label = label(clock_card, "", ACCENT);
    home_media = label(home, "", MUTED);
    lv_obj_set_width(home_media, lv_pct(100));
    lv_label_set_long_mode(home_media, LV_LABEL_LONG_DOT);
    lv_obj_set_hidden(home_media, true);

    ai_body = card(ai, LV_FLEX_FLOW_ROW, SHELL);
    lv_obj_set_style_pad_all(ai_body, 0, 0);
    lv_obj_set_style_pad_gap(ai_body, 12, 0);
    llm_card = card(ai_body, LV_FLEX_FLOW_COLUMN, SURFACE);
    lv_obj_set_flex_align(llm_card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_t *llm_head = card(llm_card, LV_FLEX_FLOW_ROW, SURFACE);
    lv_obj_set_style_pad_all(llm_head, 0, 0);
    stretch_label(label(llm_head, "Local LLM", TEXT), 1);
    llm_state = label(llm_head, "", MUTED);
    llm_model = label(llm_card, "", MUTED);
    lv_obj_set_width(llm_model, lv_pct(100));
    lv_label_set_long_mode(llm_model, LV_LABEL_LONG_DOT);
    llm_button = button(llm_card, "", request_llm, NULL);
    llm_button_label = lv_obj_get_child(llm_button, 0);
    lv_obj_set_size(llm_button, LV_SIZE_CONTENT, 64);
    lv_obj_set_style_pad_hor(llm_button, 32, 0);
    lv_obj_set_hidden(llm_button, true);
    llm_feedback = label(llm_card, "", ALERT);
    llm_stats = card(llm_card, LV_FLEX_FLOW_ROW, SURFACE);
    lv_obj_set_style_pad_all(llm_stats, 0, 0);
    static const char *const rate_names[] = {"Decode", "Prefill"};
    for (unsigned i = 0; i < 2; ++i) {
        lv_obj_t *column = card(llm_stats, LV_FLEX_FLOW_COLUMN, SURFACE);
        lv_obj_set_flex_align(column, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_all(column, 0, 0);
        lv_obj_set_style_pad_gap(column, 2, 0);
        lv_obj_set_width(column, 0);
        lv_obj_set_flex_grow(column, 1);
        label(column, rate_names[i], MUTED);
        llm_values[i] = label(column, "", TEXT);
        lv_obj_set_style_text_font(llm_values[i], &lv_font_montserrat_28, 0);
        llm_notes[i] = label(column, "", MUTED);
        lv_obj_set_style_text_font(llm_notes[i], &lv_font_montserrat_16, 0);
    }
    llm_chart = lv_chart_create(llm_card);
    lv_obj_set_size(llm_chart, lv_pct(100), 80);
    lv_chart_set_type(llm_chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(llm_chart, LLM_POINTS);
    lv_chart_set_div_line_count(llm_chart, 3, 0);
    lv_obj_set_style_bg_color(llm_chart, lv_color_hex(SHELL), 0);
    lv_obj_set_style_border_width(llm_chart, 0, 0);
    lv_obj_set_style_line_color(llm_chart, lv_color_hex(SURFACE), LV_PART_MAIN);
    lv_obj_set_style_line_width(llm_chart, 2, LV_PART_ITEMS);
    lv_obj_set_style_size(llm_chart, 0, 0, LV_PART_INDICATOR);
    llm_series = lv_chart_add_series(llm_chart, lv_color_hex(ACCENT), LV_CHART_AXIS_PRIMARY_Y);
    llm_info = label(llm_card, "", MUTED);
    lv_obj_set_width(llm_info, lv_pct(100));
    lv_obj_set_style_text_font(llm_info, &lv_font_montserrat_16, 0);
    quota_column = card(ai_body, LV_FLEX_FLOW_COLUMN, SHELL);
    lv_obj_set_flex_align(quota_column, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_all(quota_column, 0, 0);
    layout_ai(lv_display_get_horizontal_resolution(NULL) > lv_display_get_vertical_resolution(NULL));
    lv_obj_add_event_cb(ai, ai_resized, LV_EVENT_SIZE_CHANGED, NULL);
    show_llm();

    quotas_empty = label(quota_column, "No AI limits available", MUTED);
    quotas_box = card(quota_column, LV_FLEX_FLOW_COLUMN, SHELL);
    lv_obj_set_style_pad_all(quotas_box, 0, 0);

    lv_obj_t *headings = card(applications, LV_FLEX_FLOW_ROW, SHELL);
    lv_obj_t *app_name = label(headings, "Application", TEXT);
    stretch_label(app_name, 2);
    static const unsigned columns[] = {0, 1, 2, 3};
    for (unsigned i = 0; i < 4; ++i) {
        sort_buttons[i] = button(headings, "", sort_applications, &columns[i]);
        lv_obj_set_size(sort_buttons[i], 0, 39);
        lv_obj_set_flex_grow(sort_buttons[i], 1);
        sort_labels[i] = lv_obj_get_child(sort_buttons[i], 0);
        lv_obj_set_style_text_font(sort_labels[i], &lv_font_montserrat_16, 0);
    }
    update_sort();
    apps_empty = label(applications, "No application data", MUTED);
    apps_box = card(applications, LV_FLEX_FLOW_COLUMN, SHELL);
    lv_obj_set_style_pad_all(apps_box, 0, 0);

    media_empty = label(media, "Nothing playing", MUTED);
    media_card = card(media, LV_FLEX_FLOW_COLUMN, SURFACE);
    media_image = lv_image_create(media_card);
    lv_obj_set_hidden(media_image, true);
    media_title = label(media_card, "", TEXT);
    lv_obj_set_style_text_font(media_title, &lv_font_montserrat_28, 0);
    lv_obj_set_width(media_title, lv_pct(100));
    lv_obj_set_style_text_align(media_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(media_title, LV_LABEL_LONG_DOT);
    media_details = label(media_card, "", MUTED);
    lv_obj_set_width(media_details, lv_pct(100));
    lv_obj_set_style_text_align(media_details, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(media_details, LV_LABEL_LONG_DOT);
    media_progress = lv_bar_create(media_card);
    lv_obj_set_size(media_progress, lv_pct(100), 7);
    lv_bar_set_range(media_progress, 0, 1000);
    media_position = label(media_card, "", MUTED);
    lv_obj_t *controls = card(media_card, LV_FLEX_FLOW_ROW, SURFACE);
    lv_obj_set_flex_align(controls, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    media_buttons[0] = button(controls, "Previous", request_media, "previous");
    media_buttons[1] = button(controls, "Play", request_media, "toggle");
    media_buttons[2] = button(controls, "Next", request_media, "next");
    play_label = lv_obj_get_child(media_buttons[1], 0);
    media_feedback = label(media_card, "", ALERT);
    lv_obj_set_hidden(media_card, true);
    companion_view_tick(NULL);
    lv_timer_create(companion_view_tick, 1000, NULL);
}
