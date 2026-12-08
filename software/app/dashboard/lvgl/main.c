/*
 * main.c
 * Created on Nov 23, 2026
 * Author: @POEG1726
 */

#include "lvgl.h"
#include "companion_view.h"
#include "llm_view.h"
#include "panel_sock.h"
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { SHELL = 0x101722, SURFACE = 0x182331, TEXT = 0xf0f6fc, MUTED = 0x92a7ba,
       ACCENT = 0x77ddc2, ALERT = 0xffad76, MAX_METRICS = 768, CHANGE_ID = 2,
       MCP_STOP_ID = 5, MEDIA_CONTROL_ID = 6, USB_APPLY_ID = 7, LLM_CONTROL_ID = 8 };

typedef enum { HOME, AI, APPS, MEDIA, SETTINGS, PAGE_COUNT } Page;
static const char *const page_ids[SETTINGS] = {"home", "ai", "apps", "media"};
static const char *const page_names[PAGE_COUNT] = {"Home", "AI", "Apps", "Media", "Settings"};

typedef struct {
    char id[48];
    lv_obj_t *name;
    lv_obj_t *number;
} MetricRow;

static lv_display_t *display;
static lv_obj_t *tabs, *groups[4], *note, *power, *offline, *settings_list, *rotation, *sleep_mask;
static lv_obj_t *mcp_banner, *mcp_label, *mcp_button, *kvm_switch;
static lv_obj_t *usb_switch, *usb_button, *usb_status, *metric_details, *home_summary;
static lv_obj_t *pages[PAGE_COUNT];
static lv_obj_t *col[3], *title[4], *offline_row, *chart_cpu, *chart_gpu, *legend_cpu, *legend_gpu;
enum { CHART_POINTS = 60 };
static int32_t cpu_load_y[CHART_POINTS], cpu_temp_y[CHART_POINTS], gpu_load_y[CHART_POINTS], gpu_power_y[CHART_POINTS];
static uint32_t chart_sample_tick;
static Page tab_pages[PAGE_COUNT];
static unsigned tab_count;
static bool have_layout_config, usb_supported, usb_companion, usb_change_pending, usb_applying;
LV_FONT_DECLARE(mcp_font)
static lv_font_t mcp_display_font;
static MetricRow rows[MAX_METRICS];
static const char *const keys[] = {"cpu", "gpu", "mem", "sys"};
static const char *const directions[] = {"normal", "right", "inverted", "left"};
static const lv_display_rotation_t turns[] = {
    LV_DISPLAY_ROTATION_0, LV_DISPLAY_ROTATION_90, LV_DISPLAY_ROTATION_180, LV_DISPLAY_ROTATION_270,
};
static cJSON *hidden;
static unsigned row_count;
static bool requested_change;
static bool powering_on;
static bool mcp_active, display_asleep, kvm_enabled = true;
static Page last_page = HOME;
static uint32_t power_request_time;
static uint32_t last_telemetry;
static volatile sig_atomic_t stop;

static uint32_t ticks(void)
{
    struct timespec stamp;
    clock_gettime(CLOCK_MONOTONIC, &stamp);
    return (uint32_t)((uint64_t)stamp.tv_sec * 1000 + (unsigned long)stamp.tv_nsec / 1000000);
}

static const cJSON *field(const cJSON *value, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(value, key);
}

static const char *str(const cJSON *value, const char *key)
{
    const char *text = cJSON_GetStringValue(field(value, key));
    return text ? text : "";
}

static double number(const cJSON *value, const char *key)
{
    return cJSON_GetNumberValue(field(value, key));
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, unsigned color)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_label_set_text(obj, text);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    return obj;
}

static void vertical(lv_obj_t *object, unsigned color)
{
    lv_obj_set_flex_flow(object, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(object, 12, 0);
    lv_obj_set_style_pad_row(object, 8, 0);
    lv_obj_set_style_bg_color(object, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(object, 0, 0);
}

static bool send(const char *type, unsigned id, const char *key, cJSON *data)
{
    cJSON *request = cJSON_CreateObject();
    if (request) {
        cJSON_AddStringToObject(request, "t", type);
        cJSON_AddNumberToObject(request, "id", id);
        if (data)
            cJSON_AddItemToObject(request, key, data);
    } else {
        cJSON_Delete(data);
    }
    bool sent = panel_sock_send(request);
    cJSON_Delete(request);
    return sent;
}

/** Stop the current MCP operation via the trusted local panel socket. */
static void stop_mcp(lv_event_t *event)
{
    (void)event;
    if (send("mcp_stop", MCP_STOP_ID, NULL, NULL))
        lv_obj_add_state(mcp_button, LV_STATE_DISABLED);
    else
        lv_label_set_text(mcp_label, "无法发送停止请求");
}

/** Display the latest MCP activity and keep its stop control accessible while active. */
static void mcp_state(const cJSON *message)
{
    const bool active = cJSON_IsTrue(field(message, "active"));
    if (active && !mcp_active)
        lv_obj_remove_state(mcp_button, LV_STATE_DISABLED);
    mcp_active = active;
    lv_obj_set_hidden(mcp_banner, !active);
    lv_obj_set_hidden(sleep_mask, !display_asleep);
    if (active && !lv_obj_has_state(mcp_button, LV_STATE_DISABLED)) {
        const char *name = str(message, "key_name");
        lv_label_set_text_fmt(mcp_label, "%s%s%s", "AI 正在操作",
                              *name ? " · " : "", name);
    }
}

/** @brief Send a change to one section of the shared configuration. */
static bool patch(const char *section, const char *key, cJSON *value)
{
    if (requested_change || !value) {
        cJSON_Delete(value);
        return false;
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *part = root ? cJSON_AddObjectToObject(root, section) : NULL;
    if (!part) {
        cJSON_Delete(root);
        cJSON_Delete(value);
        return false;
    }
    cJSON_AddItemToObject(part, key, value);
    requested_change = send("patch_config", CHANGE_ID, "patch", root);
    return requested_change;
}

static void power_on(lv_event_t *event)
{
    (void)event;
    if (!powering_on && send("action", 3, "action", cJSON_CreateString("pc_power_on"))) {
        powering_on = true;
        power_request_time = lv_tick_get();
        lv_obj_add_state(power, LV_STATE_DISABLED);
        lv_label_set_text(note, "Starting the PC…");
    }
}

static void wake(lv_event_t *event)
{
    (void)event;
    send("action", 4, "action", cJSON_CreateString("wake_display"));
}

static void set_rotation(lv_event_t *event)
{
    const uint32_t index = lv_dropdown_get_selected(lv_event_get_target_obj(event));
    if (index < sizeof(directions) / sizeof(directions[0]))
        patch("panel", "orientation", cJSON_CreateString(directions[index]));
}

static Page active_page(void)
{
    const uint32_t tab = lv_tabview_get_tab_active(tabs);
    return tab < tab_count ? tab_pages[tab] : HOME;
}

/** @brief Select a logical page, falling back to Home if it is disabled. */
static void show_page(Page page)
{
    unsigned home = 0;
    for (unsigned i = 0; i < tab_count; ++i) {
        if (tab_pages[i] == page) {
            lv_tabview_set_active(tabs, i, LV_ANIM_OFF);
            return;
        }
        if (tab_pages[i] == HOME)
            home = i;
    }
    lv_tabview_set_active(tabs, home, LV_ANIM_OFF);
}

/** @brief Request metrics in settings and remember the previously visible page. */
static void settings_open(lv_event_t *event)
{
    (void)event;
    const Page page = active_page();
    if (page == SETTINGS)
        send("metric_catalogue", 1, NULL, NULL);
    else
        last_page = page;
}

static Page page_id(const char *id)
{
    if (id)
        for (unsigned i = 0; i < SETTINGS; ++i)
            if (strcmp(id, page_ids[i]) == 0)
                return (Page)i;
    return PAGE_COUNT;
}

/** @brief Rebuild tab shells while preserving the page controls and their scroll positions. */
static void layout_pages(const cJSON *list, Page current)
{
    static const Page defaults[] = {HOME, AI, APPS, MEDIA};
    Page ordered[PAGE_COUNT];
    bool present[SETTINGS] = {false};
    unsigned count = 0;
    if (cJSON_IsArray(list)) {
        const cJSON *item;
        cJSON_ArrayForEach(item, list) {
            const Page page = page_id(cJSON_GetStringValue(item));
            if (page < SETTINGS && !present[page]) {
                present[page] = true;
                ordered[count++] = page;
            }
        }
        if (!present[HOME]) {
            memmove(ordered + 1, ordered, count * sizeof(ordered[0]));
            ordered[0] = HOME;
            ++count;
        }
    } else {
        count = sizeof(defaults) / sizeof(defaults[0]);
        memcpy(ordered, defaults, sizeof(defaults));
    }
    ordered[count++] = SETTINGS;
    if (tabs && count == tab_count && memcmp(ordered, tab_pages, count * sizeof(ordered[0])) == 0) {
        if (current != active_page())
            show_page(current);
        return;
    }

    lv_obj_t *screen = lv_screen_active();
    for (unsigned i = 0; i < PAGE_COUNT; ++i) {
        lv_obj_set_hidden(pages[i], true);
        lv_obj_set_parent(pages[i], screen);
    }
    if (tabs)
        lv_obj_delete(tabs);
    tabs = lv_tabview_create(screen);
    lv_obj_set_width(tabs, lv_pct(100));
    lv_obj_set_flex_grow(tabs, 1);
    lv_obj_set_scroll_dir(lv_tabview_get_content(tabs), LV_DIR_HOR);
    lv_tabview_set_tab_bar_size(tabs, 48);
    lv_obj_set_style_text_font(lv_tabview_get_tab_bar(tabs), &geist_22, 0);
    for (unsigned i = 0; i < count; ++i) {
        const Page page = ordered[i];
        lv_obj_t *tab = lv_tabview_add_tab(tabs, page_names[page]);
        lv_obj_set_style_pad_all(tab, 0, 0);
        lv_obj_set_scrollable(tab, false);
        lv_obj_set_scroll_dir(tab, LV_DIR_NONE);
        lv_obj_set_parent(pages[page], tab);
        lv_obj_set_hidden(pages[page], false);
    }
    memcpy(tab_pages, ordered, count * sizeof(ordered[0]));
    tab_count = count;
    show_page(current);
    lv_obj_add_event_cb(tabs, settings_open, LV_EVENT_VALUE_CHANGED, NULL);
}

/** @brief Apply a physical FUNC action received from kvmd. */
static void function_key(const cJSON *message)
{
    const char *action = str(message, "action");
    if (strcmp(action, "toggle_settings") == 0) {
        const Page page = active_page();
        if (page != SETTINGS)
            last_page = page;
        show_page(page == SETTINGS ? last_page : SETTINGS);
        settings_open(NULL);
    } else if (strcmp(action, "toggle_screen") != 0) {
        return; /* Brightness is applied to the backlight by kvmd. */
    }
    display_asleep = cJSON_IsTrue(field(message, "display_asleep"));
    lv_obj_set_hidden(sleep_mask, !display_asleep);
}

/** @brief Update the switch from the authoritative configuration. */
static void update_kvm_switch(void)
{
    if (kvm_enabled)
        lv_obj_add_state(kvm_switch, LV_STATE_CHECKED);
    else
        lv_obj_remove_state(kvm_switch, LV_STATE_CHECKED);
}

/** @brief Allow remote KVM to be reenabled locally after a physical pause. */
static void change_kvm(lv_event_t *event)
{
    (void)event;
    const bool enabled = lv_obj_has_state(kvm_switch, LV_STATE_CHECKED);
    patch("kvm", "enabled", cJSON_CreateBool(enabled));
    update_kvm_switch();
}

static void update_usb_controls(void)
{
    lv_obj_set_state(usb_switch, LV_STATE_CHECKED, usb_companion);
    lv_obj_set_state(usb_switch, LV_STATE_DISABLED, !usb_supported || usb_applying);
    lv_obj_set_state(usb_button, LV_STATE_DISABLED, !usb_supported || usb_applying);
}

/** @brief Change the desired USB management setting. It takes effect on Apply. */
static void change_usb_management(lv_event_t *event)
{
    (void)event;
    const bool enabled = lv_obj_has_state(usb_switch, LV_STATE_CHECKED);
    if (patch("usb", "companion", cJSON_CreateBool(enabled))) {
        usb_change_pending = true;
        lv_label_set_text(usb_status, "Updating USB settings…");
    }
    update_usb_controls();
}

/** @brief Apply the desired gadget settings from the local screen. */
static void apply_usb(lv_event_t *event)
{
    (void)event;
    if (!requested_change && send("action", USB_APPLY_ID, "action", cJSON_CreateString("usb_apply"))) {
        usb_applying = true;
        lv_label_set_text(usb_status, "Applying USB settings…");
        update_usb_controls();
    }
}

/** @brief Request a Windows media action via kvmd. */
static bool send_media_action(const char *action)
{
    return send("media_control", MEDIA_CONTROL_ID, "action", cJSON_CreateString(action));
}

/** @brief Ask the Windows companion to start Basalt or load its model, via kvmd. */
static bool send_llm_action(const char *action)
{
    return send("llm_control", LLM_CONTROL_ID, "action", cJSON_CreateString(action));
}

static int hidden_index(const char *id)
{
    const cJSON *item;
    int index = 0;
    cJSON_ArrayForEach(item, hidden) {
        const char *old = cJSON_GetStringValue(item);
        if (old && strcmp(old, id) == 0)
            return index;
        ++index;
    }
    return -1;
}

/** Persist the checkbox selection through the same config used by the web UI. */
static void select_metric(lv_event_t *event)
{
    lv_obj_t *check = lv_event_get_target_obj(event);
    char *id = lv_event_get_user_data(event);
    if (lv_event_get_code(event) == LV_EVENT_DELETE) {
        free(id);
        return;
    }
    const int index = hidden_index(id);
    const bool visible = lv_obj_has_state(check, LV_STATE_CHECKED);
    cJSON *next = cJSON_Duplicate(hidden, true);
    if (next) {
        if (visible && index >= 0)
            cJSON_DeleteItemFromArray(next, index);
        if (!visible && index < 0)
            cJSON_AddItemToArray(next, cJSON_CreateString(id));
    }
    if (!patch("panel", "hidden_metrics", next)) {
        if (index < 0)
            lv_obj_add_state(check, LV_STATE_CHECKED);
        else
            lv_obj_remove_state(check, LV_STATE_CHECKED);
    }
}

static void inventory(const cJSON *list)
{
    const int32_t position = lv_obj_get_scroll_y(settings_list);
    lv_obj_clean(settings_list);
    const cJSON *item;
    unsigned count = 0;
    cJSON_ArrayForEach(item, list) {
        const char *id = str(item, "id");
        if (!id[0] || ++count > MAX_METRICS)
            continue;
        char *key = strdup(id);
        if (!key)
            continue;
        char text[180];
        snprintf(text, sizeof(text), "%s · %s", str(item, "label"), key);
        lv_obj_t *check = lv_checkbox_create(settings_list);
        lv_checkbox_set_text(check, text);
        lv_obj_set_style_text_color(check, lv_color_hex(TEXT), 0);
        if (hidden_index(key) < 0)
            lv_obj_add_state(check, LV_STATE_CHECKED);
        lv_obj_add_event_cb(check, select_metric, LV_EVENT_VALUE_CHANGED, key);
        lv_obj_add_event_cb(check, select_metric, LV_EVENT_DELETE, key);
    }
    if (!count)
        label(settings_list, "Connect the PC collector to choose metrics.", MUTED);
    lv_obj_update_layout(settings_list);
    lv_obj_scroll_to_y(settings_list, position, LV_ANIM_OFF);
}

static bool landscape(void)
{
    return lv_display_get_horizontal_resolution(display) > lv_display_get_vertical_resolution(display);
}

/** @brief Move a control under a parent and pin it to a fixed child index. */
static void place(lv_obj_t *object, lv_obj_t *parent, int32_t index)
{
    if (lv_obj_get_parent(object) != parent)
        lv_obj_set_parent(object, parent);
    lv_obj_move_to_index(object, index);
}

/** Keep the offline row hidden unless it actually holds a visible card or button. */
static void refresh_offline_row(void)
{
    const bool shown = !lv_obj_is_hidden(power) || !lv_obj_is_hidden(offline);
    lv_obj_set_hidden(offline_row, !landscape() || !shown);
}

/** @brief Lay out the Home metric area for the current orientation: stacked groups in portrait, three trend columns in landscape. */
static void apply_home_layout(void)
{
    lv_obj_t *home = pages[HOME];
    const bool wide = landscape();
    if (wide) {
        lv_obj_set_width(offline, 0);
        lv_obj_set_flex_grow(offline, 1);
        lv_obj_set_flex_flow(offline_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(offline_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        place(power, offline_row, 0);
        place(offline, offline_row, 1);
        place(offline_row, home, 4);
        place(metric_details, home, 5);
        lv_obj_set_flex_flow(metric_details, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(metric_details, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_column(metric_details, 8, 0);
        lv_obj_set_size(metric_details, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(metric_details, 1);
        for (unsigned i = 0; i < 3; ++i)
            lv_obj_set_hidden(col[i], false);
        lv_obj_set_flex_grow(col[0], 11);
        lv_obj_set_flex_grow(col[1], 10);
        lv_obj_set_flex_grow(col[2], 10);
        place(title[0], col[0], 0);
        place(groups[0], col[0], 1);
        place(chart_cpu, col[0], 2);
        place(legend_cpu, col[0], 3);
        place(title[1], col[1], 0);
        place(groups[1], col[1], 1);
        place(chart_gpu, col[1], 2);
        place(legend_gpu, col[1], 3);
        place(title[2], col[2], 0);
        place(groups[2], col[2], 1);
        place(title[3], col[2], 2);
        place(groups[3], col[2], 3);
    } else {
        lv_obj_set_width(offline, lv_pct(100));
        lv_obj_set_flex_grow(offline, 0);
        place(power, home, 4);
        place(offline, home, 5);
        place(metric_details, home, 6);
        place(offline_row, home, 7);
        lv_obj_set_hidden(offline_row, true);
        lv_obj_set_flex_flow(metric_details, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_column(metric_details, 0, 0);
        lv_obj_set_size(metric_details, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(metric_details, 0);
        for (unsigned i = 0; i < 3; ++i)
            lv_obj_set_hidden(col[i], true);
        place(title[0], metric_details, 0);
        place(groups[0], metric_details, 1);
        place(title[1], metric_details, 2);
        place(groups[1], metric_details, 3);
        place(title[2], metric_details, 4);
        place(groups[2], metric_details, 5);
        place(title[3], metric_details, 6);
        place(groups[3], metric_details, 7);
    }
    refresh_offline_row();
}

/** @brief Build a 60-point two-series trend chart whose newest sample sits at the left. */
static lv_obj_t *make_chart(lv_obj_t *parent, int32_t first_y[], int32_t second_y[], unsigned first_color,
                            unsigned second_color)
{
    for (unsigned i = 0; i < CHART_POINTS; ++i) {
        first_y[i] = LV_CHART_POINT_NONE;
        second_y[i] = LV_CHART_POINT_NONE;
    }
    lv_obj_t *chart = lv_chart_create(parent);
    lv_chart_set_type(chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(chart, CHART_POINTS);
    lv_chart_set_axis_range(chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
    lv_chart_set_div_line_count(chart, 3, 0);
    lv_obj_set_width(chart, lv_pct(100));
    lv_obj_set_flex_grow(chart, 1);
    /* Thin border, dark fill and faint grid as in the design; lines without point markers. */
    lv_obj_set_style_bg_color(chart, lv_color_hex(0x0b111a), 0);
    lv_obj_set_style_bg_opa(chart, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(chart, 1, 0);
    lv_obj_set_style_border_color(chart, lv_color_hex(SURFACE), 0);
    lv_obj_set_style_radius(chart, 8, 0);
    lv_obj_set_style_line_color(chart, lv_color_hex(SURFACE), LV_PART_MAIN);
    lv_obj_set_style_line_width(chart, 1, LV_PART_MAIN);
    lv_obj_set_style_line_width(chart, 3, LV_PART_ITEMS);
    lv_obj_set_style_size(chart, 0, 0, LV_PART_INDICATOR);
    lv_chart_series_t *first = lv_chart_add_series(chart, lv_color_hex(first_color), LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_series_t *second = lv_chart_add_series(chart, lv_color_hex(second_color), LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_set_series_ext_y_array(chart, first, first_y);
    lv_chart_set_series_ext_y_array(chart, second, second_y);
    return chart;
}

/** @brief Small centered legend naming each series and its fixed measurement range. */
static lv_obj_t *make_legend(lv_obj_t *parent, const char *first_text, const char *second_text,
                             unsigned first_color, unsigned second_color)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_scrollable(row, false);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 16, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    label(row, first_text, first_color);
    label(row, second_text, second_color);
    return row;
}

/** @brief Blank every trend chart and stop sampling so an offline gap is not filled in. */
static void clear_charts(void)
{
    for (unsigned i = 0; i < CHART_POINTS; ++i) {
        cpu_load_y[i] = LV_CHART_POINT_NONE;
        cpu_temp_y[i] = LV_CHART_POINT_NONE;
        gpu_load_y[i] = LV_CHART_POINT_NONE;
        gpu_power_y[i] = LV_CHART_POINT_NONE;
    }
    if (chart_cpu)
        lv_chart_refresh(chart_cpu);
    if (chart_gpu)
        lv_chart_refresh(chart_gpu);
    chart_sample_tick = 0;
}

/** @brief Drop the metric rows but keep the trend history so a rebuild does not reset the charts. */
static void reset_rows(void)
{
    for (unsigned i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i)
        lv_obj_clean(groups[i]);
    row_count = 0;
}

/** @brief Map a reading onto the chart's fixed 0-100 range, or mark it absent. */
static int32_t scaled(double value, double low, double high)
{
    if (!isfinite(value))
        return LV_CHART_POINT_NONE;
    const double norm = (value - low) / (high - low) * 100.0;
    if (norm <= 0)
        return 0;
    if (norm >= 100)
        return 100;
    return (int32_t)lround(norm);
}

/** @brief Insert the newest sample at index 0 so older points move to the right. */
static void push_sample(int32_t series[], lv_obj_t *chart, int32_t value)
{
    for (unsigned i = CHART_POINTS - 1; i > 0; --i)
        series[i] = series[i - 1];
    series[0] = value;
    lv_chart_refresh(chart);
}

static void configure(const cJSON *message)
{
    const cJSON *config = field(message, "config");
    const cJSON *enabled = field(field(config, "kvm"), "enabled");
    if (cJSON_IsBool(enabled)) {
        kvm_enabled = cJSON_IsTrue(enabled);
        update_kvm_switch();
    }
    const cJSON *companion = field(field(config, "usb"), "companion");
    usb_supported = cJSON_IsBool(companion);
    usb_companion = cJSON_IsTrue(companion);
    update_usb_controls();
    const cJSON *panel = field(config, "panel");
    const Page start = page_id(str(panel, "start_page"));
    const Page current = have_layout_config ? active_page() : start < SETTINGS ? start : HOME;
    layout_pages(field(panel, "pages"), current);
    have_layout_config = true;
    const cJSON *list = field(panel, "hidden_metrics");
    if (cJSON_IsArray(list)) {
        cJSON_Delete(hidden);
        hidden = cJSON_Duplicate(list, true);
    }
    const char *direction = str(panel, "orientation");
    for (unsigned i = 0; i < sizeof(directions) / sizeof(directions[0]); ++i) {
        if (strcmp(direction, directions[i]) == 0) {
            lv_dropdown_set_selected(rotation, i);
            lv_display_set_rotation(display, turns[i]);
            break;
        }
    }
    apply_home_layout();
    if (active_page() == SETTINGS)
        send("metric_catalogue", 1, NULL, NULL);
}

static void clear_metrics(void)
{
    reset_rows();
    clear_charts();
    lv_obj_set_hidden(home_summary, true);
    lv_obj_set_hidden(metric_details, true);
}

static MetricRow *new_row(const cJSON *metric)
{
    const char *id = str(metric, "id");
    const char *group = str(metric, "group");
    unsigned i = 0;
    while (i + 1 < sizeof(groups) / sizeof(groups[0]) && strcmp(group, keys[i]) != 0)
        ++i;
    lv_obj_t *row = lv_obj_create(groups[i]);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_color(row, lv_color_hex(SURFACE), 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 12, 0);
    lv_obj_set_style_pad_column(row, 8, 0);
    lv_obj_t *name = label(row, str(metric, "label"), MUTED);
    lv_obj_set_flex_grow(name, 1);
    lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
    MetricRow *item = &rows[row_count++];
    snprintf(item->id, sizeof(item->id), "%s", id);
    item->name = name;
    item->number = label(row, "", TEXT);
    return item;
}

static void telemetry(const cJSON *list)
{
    last_telemetry = lv_tick_get();
    const cJSON *metric;
    unsigned index = 0;
    bool rebuild = (unsigned)cJSON_GetArraySize(list) != row_count;
    cJSON_ArrayForEach(metric, list) {
        if (index >= row_count || strcmp(rows[index++].id, str(metric, "id")) != 0) {
            rebuild = true;
            break;
        }
    }
    int32_t offsets[4] = {0};
    if (rebuild) {
        for (unsigned i = 0; i < 4; ++i)
            offsets[i] = lv_obj_get_scroll_y(groups[i]);
        reset_rows();
    }
    index = 0;
    char cpu[24] = "—", gpu[24] = "—", ram[24] = "—";
    double cpu_load = NAN, cpu_tctl = NAN, gpu_load = NAN, gpu_power = NAN;
    cJSON_ArrayForEach(metric, list) {
        if (index >= MAX_METRICS)
            break;
        MetricRow *row = rebuild ? new_row(metric) : &rows[index];
        ++index;
        const cJSON *value = field(metric, "value");
        const double v = cJSON_GetNumberValue(value);
        const double warn = number(metric, "warn");
        const char *unit = str(metric, "unit");
        if (strcmp(row->id, "cpu.load") == 0)
            cpu_load = v;
        else if (strcmp(row->id, "cpu.tctl") == 0)
            cpu_tctl = v;
        else if (strcmp(row->id, "gpu.load") == 0)
            gpu_load = v;
        else if (strcmp(row->id, "gpu.power") == 0)
            gpu_power = v;
        if (isfinite(v)) {
            if (strcmp(row->id, "cpu.tctl") == 0)
                snprintf(cpu, sizeof(cpu), "%.0f °C", v);
            if (strcmp(row->id, "gpu.temp") == 0)
                snprintf(gpu, sizeof(gpu), "%.0f °C", v);
            if (strcmp(row->id, "mem.used") == 0)
                snprintf(ram, sizeof(ram), "%.1f GB", v);
        }
        char text[64];
        if (!isfinite(v))
            snprintf(text, sizeof(text), "—");
        else if ((strcmp(unit, "B/s") == 0 || strcmp(unit, "b/s") == 0) && v >= 1e6)
            snprintf(text, sizeof(text), "%.2f M%s", v / 1e6, unit);
        else
            snprintf(text, sizeof(text), "%.*f %s", fabs(v) >= 100 ? 0 : 2, v, unit);
        if (strcmp(lv_label_get_text(row->name), str(metric, "label")) != 0)
            lv_label_set_text(row->name, str(metric, "label"));
        lv_label_set_text(row->number, text);
        lv_obj_set_style_text_color(row->number, lv_color_hex(isfinite(warn) && v > warn ? ALERT : TEXT), 0);
    }
    const bool show_summary = strcmp(cpu, "—") || strcmp(gpu, "—") || strcmp(ram, "—");
    lv_obj_set_hidden(home_summary, !show_summary);
    if (show_summary) {
        char text[112];
        snprintf(text, sizeof(text), "CPU %s   GPU %s   RAM %s", cpu, gpu, ram);
        if (strcmp(lv_label_get_text(home_summary), text) != 0)
            lv_label_set_text(home_summary, text);
    }
    lv_obj_set_hidden(metric_details, row_count == 0);
    if (chart_sample_tick == 0 || lv_tick_elaps(chart_sample_tick) >= 1000) {
        chart_sample_tick = lv_tick_get();
        push_sample(cpu_load_y, chart_cpu, scaled(cpu_load, 0, 100));
        push_sample(cpu_temp_y, chart_cpu, scaled(cpu_tctl, 30, 95));
        push_sample(gpu_load_y, chart_gpu, scaled(gpu_load, 0, 100));
        push_sample(gpu_power_y, chart_gpu, scaled(gpu_power, 0, 600));
    }
    if (rebuild)
        for (unsigned i = 0; i < 4; ++i) {
            lv_obj_update_layout(groups[i]);
            lv_obj_scroll_to_y(groups[i], offsets[i], LV_ANIM_OFF);
        }
}

/** @brief Show the local USB audio bridge state when microphone mode is enabled. */
static const char *microphone_note(const cJSON *kvm)
{
    const char *status = str(kvm, "microphone_status");

    if (strcmp(status, "ready") == 0)
        return "\nUSB microphone ready";
    if (strcmp(status, "starting") == 0)
        return "\nUSB microphone starting";
    if (strcmp(status, "unavailable") == 0)
        return "\nUSB microphone unavailable";
    return "";
}

static void board_state(const cJSON *message)
{
    char text[192];
    const char *pc = str(message, "pc_power");
    display_asleep = cJSON_IsTrue(field(message, "display_asleep"));
    lv_obj_set_hidden(sleep_mask, !display_asleep);
    const bool pc_off = strcmp(pc, "off") == 0;
    const bool online = last_telemetry && lv_tick_elaps(last_telemetry) < 3000;
    const char *state = online ? "PC connected" : pc_off ? "PC is off" :
                        strcmp(pc, "on") == 0 ? "Waiting for PC collector" : "PC power unknown";
    if (!pc_off || (powering_on && lv_tick_elaps(power_request_time) >= 8000))
        powering_on = false;
    if (powering_on)
        state = "Starting the PC…";
    const cJSON *eth = field(message, "eth");
    const cJSON *access = field(message, "access");
    const cJSON *kvm = field(message, "kvm");
    const double speed = number(eth, "link_mbps");
    snprintf(text, sizeof(text), "%s · %s\n%s%s%s%s",
             state, speed > 0 ? "Ethernet linked" : "Ethernet down",
             str(access, "url"), *str(access, "tailscale_ip") ? " · " : "", str(access, "tailscale_ip"),
             microphone_note(kvm));
    lv_label_set_text(note, text);
    if (online) {
        lv_obj_set_hidden(offline, true);
    } else {
        const cJSON *ram = field(message, "mem");
        char temperature[24] = "—";
        const double soc = number(message, "soc_temp_c");
        if (isfinite(soc))
            snprintf(temperature, sizeof(temperature), "%.1f °C", soc);
        snprintf(text, sizeof(text),
                 "Board CPU %.0f%%  ·  SoC %s\nMemory %.0f / %.0f MiB  ·  Remote sessions %d\nEthernet ↓ %.2f / ↑ %.2f Mb/s",
                 number(message, "cpu_pct"), temperature, number(ram, "used") / 1048576.0,
                 number(ram, "total") / 1048576.0, cJSON_GetArraySize(field(kvm, "sessions")),
                 number(eth, "rx_bps") / 1e6, number(eth, "tx_bps") / 1e6);
        lv_label_set_text(offline, text);
        lv_obj_set_hidden(offline, false);
    }
    lv_obj_set_hidden(power, !pc_off || online);
    if (powering_on)
        lv_obj_add_state(power, LV_STATE_DISABLED);
    else
        lv_obj_remove_state(power, LV_STATE_DISABLED);
    if (!online && row_count)
        clear_metrics();
    refresh_offline_row();
}

/** Dispatch shared state and replies from the local kvmd service. */
static void on_message(const cJSON *message)
{
    if (!message) {
        requested_change = false;
        powering_on = false;
        usb_supported = usb_change_pending = usb_applying = false;
        update_usb_controls();
        lv_label_set_text(usb_status, "");
        companion_view_update(NULL);
        last_telemetry = 0;
        display_asleep = false;
        mcp_state(NULL);
        clear_metrics();
        lv_label_set_text(note, "Connecting to KVMPanel…");
        lv_obj_set_hidden(power, true);
        lv_obj_set_hidden(offline, true);
        refresh_offline_row();
        return;
    }
    const char *type = str(message, "t");
    if (strcmp(type, "config") == 0)
        configure(message);
    else if (strcmp(type, "board") == 0)
        board_state(message);
    else if (strcmp(type, "telemetry") == 0)
        telemetry(field(message, "metrics"));
    else if (strcmp(type, "companion") == 0)
        companion_view_update(message);
    else if (strcmp(type, "mcp") == 0)
        mcp_state(message);
    else if (strcmp(type, "function_key") == 0)
        function_key(message);
    else if (strcmp(type, "result") == 0) {
        const double id = number(message, "id");
        const bool ok = cJSON_IsTrue(field(message, "ok"));
        if (id == 1 && ok)
            inventory(field(message, "data"));
        if (id == CHANGE_ID) {
            requested_change = false;
            if (usb_change_pending) {
                usb_change_pending = false;
                lv_label_set_text(usb_status, ok ? "Apply to update USB" : "USB settings rejected");
            } else if (!ok) {
                send("metric_catalogue", 1, NULL, NULL);
            }
        }
        if (id == 3 && !ok) {
            powering_on = false;
            lv_label_set_text(note, "Power-on request refused");
            lv_obj_remove_state(power, LV_STATE_DISABLED);
        }
        if (id == MEDIA_CONTROL_ID)
            companion_view_media_result(ok);
        if (id == LLM_CONTROL_ID)
            llm_view_action_result(ok);
        if (id == USB_APPLY_ID) {
            usb_applying = false;
            lv_label_set_text(usb_status, ok ? "USB settings applied" : "USB apply failed");
            update_usb_controls();
        }
        if (id == MCP_STOP_ID) {
            if (ok) {
                mcp_state(NULL);
            } else {
                lv_obj_remove_state(mcp_button, LV_STATE_DISABLED);
                lv_label_set_text(mcp_label, "停止失败");
            }
        }
    }
}

static void create_screen(void)
{
    lv_obj_t *screen = lv_screen_active();
    vertical(screen, SHELL);
    lv_obj_set_scrollable(screen, false);
    mcp_display_font = geist_22;
    mcp_display_font.fallback = &mcp_font;
    lv_obj_set_style_text_font(screen, &mcp_display_font, 0);
    mcp_banner = lv_obj_create(screen);
    vertical(mcp_banner, SURFACE);
    lv_obj_set_size(mcp_banner, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_scrollable(mcp_banner, false);
    lv_obj_set_flex_flow(mcp_banner, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(mcp_banner, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(mcp_banner, 12, 0);
    mcp_label = label(mcp_banner, "", ALERT);
    lv_obj_set_style_text_font(mcp_label, &mcp_display_font, 0);
    lv_obj_set_flex_grow(mcp_label, 1);
    lv_label_set_long_mode(mcp_label, LV_LABEL_LONG_DOT);
    mcp_button = lv_button_create(mcp_banner);
    lv_obj_set_style_text_font(label(mcp_button, "停止", TEXT), &mcp_display_font, 0);
    lv_obj_add_event_cb(mcp_button, stop_mcp, LV_EVENT_CLICKED, NULL);
    lv_obj_set_hidden(mcp_banner, true);
    for (unsigned i = 0; i < PAGE_COUNT; ++i) {
        pages[i] = lv_obj_create(screen);
        vertical(pages[i], SHELL);
        lv_obj_set_size(pages[i], lv_pct(100), lv_pct(100));
        lv_obj_set_scroll_dir(pages[i], LV_DIR_VER);
        lv_obj_set_scroll_chain_hor(pages[i], true);
    }
    companion_view_create(pages[HOME], pages[AI], pages[APPS], pages[MEDIA], send_media_action,
                          send_llm_action);
    note = label(pages[HOME], "Connecting to KVMPanel…", MUTED);
    lv_obj_set_width(note, lv_pct(100));
    home_summary = label(pages[HOME], "", ACCENT);
    lv_obj_set_width(home_summary, lv_pct(100));
    lv_obj_set_hidden(home_summary, true);
    power = lv_button_create(pages[HOME]);
    label(power, "Power on PC", TEXT);
    lv_obj_set_hidden(power, true);
    lv_obj_add_event_cb(power, power_on, LV_EVENT_CLICKED, NULL);
    offline = label(pages[HOME], "", TEXT);
    lv_obj_set_width(offline, lv_pct(100));
    lv_obj_set_style_bg_color(offline, lv_color_hex(SURFACE), 0);
    lv_obj_set_style_bg_opa(offline, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(offline, 8, 0);
    lv_obj_set_style_pad_all(offline, 12, 0);
    lv_obj_set_hidden(offline, true);
    offline_row = lv_obj_create(pages[HOME]);
    lv_obj_set_flex_flow(offline_row, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(offline_row, 0, 0);
    lv_obj_set_style_pad_row(offline_row, 8, 0);
    lv_obj_set_style_bg_opa(offline_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(offline_row, 0, 0);
    lv_obj_set_size(offline_row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_scrollable(offline_row, false);
    lv_obj_set_hidden(offline_row, true);
    metric_details = lv_obj_create(pages[HOME]);
    vertical(metric_details, SHELL);
    lv_obj_set_scrollable(metric_details, false);
    lv_obj_set_size(metric_details, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_hidden(metric_details, true);
    static const char *const names[] = {"CPU", "GPU", "Memory", "System"};
    for (unsigned i = 0; i < 3; ++i) {
        col[i] = lv_obj_create(metric_details);
        vertical(col[i], SHELL);
        lv_obj_set_scrollable(col[i], false);
        lv_obj_set_size(col[i], 0, lv_pct(100));
        lv_obj_set_hidden(col[i], true);
    }
    chart_cpu = make_chart(col[0], cpu_load_y, cpu_temp_y, ACCENT, ALERT);
    legend_cpu = make_legend(col[0], "Load 0-100 %", "Temp 30-95 °C", ACCENT, ALERT);
    chart_gpu = make_chart(col[1], gpu_load_y, gpu_power_y, ACCENT, ALERT);
    legend_gpu = make_legend(col[1], "Load 0-100 %", "Power 0-600 W", ACCENT, ALERT);
    for (unsigned i = 0; i < 4; ++i) {
        title[i] = label(metric_details, names[i], ACCENT);
        groups[i] = lv_obj_create(metric_details);
        vertical(groups[i], SHELL);
        lv_obj_set_scrollable(groups[i], false);
        lv_obj_set_size(groups[i], lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_all(groups[i], 0, 0);
    }
    lv_obj_t *settings = pages[SETTINGS];
    label(settings, "Rotation", TEXT);
    rotation = lv_dropdown_create(settings);
    lv_dropdown_set_options(rotation, "Normal\n90° right\n180°\n90° left");
    lv_obj_add_event_cb(rotation, set_rotation, LV_EVENT_VALUE_CHANGED, NULL);
    label(settings, "Remote KVM", TEXT);
    kvm_switch = lv_switch_create(settings);
    update_kvm_switch();
    lv_obj_add_event_cb(kvm_switch, change_kvm, LV_EVENT_VALUE_CHANGED, NULL);
    label(settings, "USB management", TEXT);
    usb_switch = lv_switch_create(settings);
    lv_obj_add_event_cb(usb_switch, change_usb_management, LV_EVENT_VALUE_CHANGED, NULL);
    usb_button = lv_button_create(settings);
    label(usb_button, "Apply USB", TEXT);
    lv_obj_add_event_cb(usb_button, apply_usb, LV_EVENT_CLICKED, NULL);
    usb_status = label(settings, "", MUTED);
    update_usb_controls();
    label(settings, "Show metrics", TEXT);
    settings_list = lv_obj_create(settings);
    vertical(settings_list, SURFACE);
    lv_obj_set_width(settings_list, lv_pct(100));
    lv_obj_set_flex_grow(settings_list, 1);
    lv_obj_set_style_min_height(settings_list, 120, 0);
    lv_obj_set_scroll_dir(settings_list, LV_DIR_VER);
    lv_obj_set_scroll_chain_hor(settings_list, true);
    layout_pages(NULL, HOME);
    apply_home_layout();
    sleep_mask = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(sleep_mask);
    lv_obj_set_size(sleep_mask, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(sleep_mask, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(sleep_mask, LV_OPA_COVER, 0);
    lv_obj_set_hidden(sleep_mask, true);
    lv_obj_set_clickable(sleep_mask, true);
    lv_obj_set_scrollable(sleep_mask, false);
    lv_obj_add_event_cb(sleep_mask, wake, LV_EVENT_PRESSED, NULL);
}

static void discard_frame(lv_display_t *target, const lv_area_t *area, uint8_t *pixels)
{
    (void)area;
    (void)pixels;
    lv_display_flush_ready(target);
}

/** Open the board's framebuffer or a small framebuffer-free test surface. */
static lv_display_t *open_display(void)
{
    if (getenv("KVMPANEL_HEADLESS")) {
        static uint32_t pixels[1280 * 24];
        int width = 800, height = 480;
        const char *size = getenv("KVMPANEL_HEADLESS_SIZE");
        if (size && sscanf(size, "%dx%d", &width, &height) != 2)
            width = height = 0;
        if (width <= 0 || height <= 0) {
            fputs("kvmpanel-dashboard: bad KVMPANEL_HEADLESS_SIZE, using 800x480\n", stderr);
            width = 800;
            height = 480;
        }
        lv_display_t *target = lv_display_create(width, height);
        lv_display_set_flush_cb(target, discard_frame);
        lv_display_set_buffers(target, pixels, NULL, sizeof(pixels), LV_DISPLAY_RENDER_MODE_PARTIAL);
        return target;
    }
    lv_display_t *target = lv_linux_fbdev_create();
    const char *path = getenv("KVMPANEL_FRAMEBUFFER");
    return target && lv_linux_fbdev_set_file(target, path ? path : "/dev/fb0") == LV_RESULT_OK ? target : NULL;
}

/** Write an LVGL RGB888 draw buffer as a binary PPM; LVGL stores each pixel as B, G, R. */
static bool write_ppm(const char *path, const lv_draw_buf_t *buffer)
{
    FILE *file = fopen(path, "wb");
    if (!file) {
        fprintf(stderr, "kvmpanel-dashboard: cannot open %s\n", path);
        return false;
    }
    fprintf(file, "P6\n%u %u\n255\n", (unsigned)buffer->header.w, (unsigned)buffer->header.h);
    const uint32_t stride = buffer->header.stride;
    for (uint32_t y = 0; y < buffer->header.h; ++y) {
        const uint8_t *row = buffer->data + (size_t)y * stride;
        for (uint32_t x = 0; x < buffer->header.w; ++x) {
            const uint8_t *pixel = row + (size_t)x * 3;
            const uint8_t rgb[3] = {pixel[2], pixel[1], pixel[0]};
            fwrite(rgb, 1, sizeof(rgb), file);
        }
    }
    const bool written = ferror(file) == 0;
    fclose(file);
    return written;
}

/** Take a screenshot once the panel has settled, then exit; 0 when KVMPANEL_SNAPSHOT is unset. */
static bool take_snapshot(const char *path, uint32_t started, uint32_t delay)
{
    if (!path || !*path || lv_tick_elaps(started) < delay)
        return false;
    lv_draw_buf_t *shot = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB888);
    if (!shot) {
        fputs("kvmpanel-dashboard: snapshot capture failed\n", stderr);
        exit(1);
    }
    const bool ok = write_ppm(path, shot);
    lv_draw_buf_destroy(shot);
    if (!ok)
        exit(1);
    fprintf(stderr, "snapshot: %s\n", path);
    exit(0);
    return true;
}

static void interrupted(int sig)
{
    (void)sig;
    stop = 1;
}

int main(void)
{
    signal(SIGINT, interrupted);
    signal(SIGTERM, interrupted);
    lv_init();
    lv_tick_set_cb(ticks);
    display = open_display();
    if (!display) {
        fputs("kvmpanel-dashboard: framebuffer unavailable\n", stderr);
        return 1;
    }
    lv_display_set_theme(display, lv_theme_default_init(display, lv_color_hex(ACCENT),
                                                        lv_color_hex(SURFACE), true,
                                                        &geist_22));
    const char *touch = getenv("KVMPANEL_TOUCH");
    if (touch && *touch)
        lv_evdev_create(LV_INDEV_TYPE_POINTER, touch);
    create_screen();
    const char *socket = getenv("KVMPANEL_PANEL_SOCKET");
    if (!panel_sock_start(socket ? socket : "/run/kvmd/panel.sock", on_message))
        return 1;
    const char *snapshot = getenv("KVMPANEL_SNAPSHOT");
    uint32_t snapshot_delay = 3000;
    const char *delay_text = getenv("KVMPANEL_SNAPSHOT_MS");
    if (delay_text) {
        const long value = strtol(delay_text, NULL, 10);
        if (value > 0)
            snapshot_delay = (uint32_t)value;
    }
    const uint32_t started = lv_tick_get();
    while (!stop) {
        take_snapshot(snapshot, started, snapshot_delay);
        uint32_t delay = lv_timer_handler();
        usleep((delay > 50 ? 50 : delay ? delay : 1) * 1000);
    }
    cJSON_Delete(hidden);
    companion_view_update(NULL);
    return 0;
}
