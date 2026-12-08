/*
 * llm_view.c
 * Created on Dec 08, 2026
 * Author: @POEG1726
 *
 * Colours, type and layout follow Basalt's web page (basalt/serve/web/app.css): the basalt greys, the
 * ember accent, Geist for words and Geist Mono for figures, uppercase mono labels, a huge decode
 * figure. Sizes are about twice the web page's for a 1920x1080 panel a little further away.
 * Charts and the expert map are painted into canvases when the data changes, so swiping between
 * pages only copies pixels.
 */

#include "llm_view.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    BG = 0x0E1114, B900 = 0x151A1F, B800 = 0x1D242B, RAISED = 0x2A333C, LINE = 0x262E36, LINE_SOFT = 0x1C2329,
    FG = 0xE9ECEE, FG2 = 0xA7B0B8, FG3 = 0x7E8993, ACCENT = 0xFF7A3D, ACCENT_LINE = 0x7F4329,
    WARN = 0xE9C341, ERR = 0xD93A5B, OK = 0x5DBB8A, T_VRAM = 0xC2CAD0, T_PEER = 0x6E9CC9, T_CPU = 0x5E6A75,
    GUT = 48, POINTS = 60, GROUPS = 2, WINDOWS = 3, TIERS = 4, SLOT_CELLS = 4,
};

typedef void (*paint_fn)(lv_layer_t *layer, int32_t w, int32_t h, void *data);

/** A canvas that fills its container and is repainted only by surface_paint(). */
typedef struct {
    lv_obj_t *box, *canvas;
    lv_draw_buf_t *buf;
    paint_fn paint;
    void *data;
} Surface;

typedef struct {
    float v[POINTS];
    int n;
    bool live;
    double shown;
    lv_obj_t *tick;
} Series;

typedef struct {
    lv_obj_t *col, *k, *span, *value, *unit, *sub;
    Surface chart;
    Series series;
} Rate;

/** One limit window: "5 h [bar] 24%". */
typedef struct {
    lv_obj_t *line, *window, *bar, *used;
} Limit;

/** One provider's card: name and next reset, then its windows. */
typedef struct {
    lv_obj_t *card, *head, *name, *next, *rows;
    Limit w[WINDOWS];
    const char *provider;
    unsigned used;
    double soonest;
    bool waiting;
} LimitGroup;

static const unsigned tier_color[TIERS] = {T_VRAM, T_PEER, T_CPU, WARN};
static const char *const tier_name[TIERS] = {"VRAM", "Peer card", "CPU · RAM", "SSD"};
static const char *const tier_key[TIERS] = {"vram", "peer", "cpu", "ssd"};

static lv_obj_t *page, *header_model, *header_state, *header_meta, *hero, *limits_row, *limits_empty;
static lv_obj_t *exp_col, *exp_key_left, *exp_key_right, *legend_box[TIERS], *legend_pct[TIERS];
static Surface swatches[TIERS], map_surface;
static unsigned swatch_tier[TIERS] = {0, 1, 2, 3};
static Rate decode;

/** One Basalt slot: state, decode rate (live or its last request) and context in use. */
typedef struct {
    lv_obj_t *card, *name, *state, *value, *unit, *ctx, *bar;
} SlotCell;

static lv_obj_t *slots_col, *slots_span;
static lv_obj_t *toast, *toast_title, *toast_figure, *toast_value, *toast_model;
static char last_state[25];
static bool slept; /* the model was asleep and has not been up since */
static SlotCell slot_cells[SLOT_CELLS];
static LimitGroup limit_groups[GROUPS];
static lv_obj_t *none_box, *none_text, *none_title, *none_sub, *none_model, *none_ring, *none_ring_value, *none_button, *none_button_label, *none_feedback;
static char cells[1025], heat[1025];
static const cJSON *current;
static cJSON *snapshot_copy;
static llm_view_action_fn send_action;
static const char *requested;
static char requested_from[25];
static bool pending, waiting;
static uint32_t request_tick;

/* ---------- small helpers ---------- */

static const cJSON *field(const cJSON *o, const char *k) { return cJSON_GetObjectItemCaseSensitive(o, k); }

static const char *str(const cJSON *o, const char *k)
{
    const char *v = cJSON_GetStringValue(field(o, k));
    return v ? v : "";
}

/** A finite non-negative number, or NAN. */
static double num(const cJSON *o, const char *k)
{
    const cJSON *v = field(o, k);
    return cJSON_IsNumber(v) && isfinite(v->valuedouble) && v->valuedouble >= 0 ? v->valuedouble : NAN;
}

static void set_text(lv_obj_t *obj, const char *text)
{
    if (strcmp(lv_label_get_text(obj), text) != 0)
        lv_label_set_text(obj, text);
}

static void set_color(lv_obj_t *obj, unsigned color)
{
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
}

static lv_obj_t *text(lv_obj_t *parent, const lv_font_t *font, unsigned color, const char *value)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_style_text_font(obj, font, 0);
    set_color(obj, color);
    lv_label_set_text(obj, value);
    return obj;
}

/** An uppercase mono label with Basalt's .1em tracking. */
static lv_obj_t *key_label(lv_obj_t *parent, const char *value)
{
    lv_obj_t *obj = text(parent, &geist_mono_24, FG2, value);
    lv_obj_set_style_text_letter_space(obj, 2, 0);
    return obj;
}

static lv_obj_t *box(lv_obj_t *parent, lv_flex_flow_t flow)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_size(obj, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(obj, flow);
    lv_obj_set_scrollable(obj, false);
    return obj;
}

static void grow(lv_obj_t *obj, int32_t weight)
{
    lv_obj_set_flex_grow(obj, weight);
}

/** 195411 -> "195,411". */
static void thousands(char *out, size_t size, double value)
{
    char digits[32];
    snprintf(digits, sizeof(digits), "%.0f", value);
    const size_t len = strlen(digits);
    size_t o = 0;
    for (size_t i = 0; i < len && o + 2 < size; ++i) {
        out[o++] = digits[i];
        if ((len - i - 1) % 3 == 0 && i + 1 < len)
            out[o++] = ',';
    }
    out[o] = '\0';
}

/** 60418 -> "60k", 1200000 -> "1.2M". */
static void compact(char *out, size_t size, double value)
{
    if (value >= 1e6)
        snprintf(out, size, "%.1fM", value / 1e6);
    else if (value >= 1e3)
        snprintf(out, size, "%.0fk", value / 1e3);
    else
        snprintf(out, size, "%.0f", value);
}

static lv_color_t mix(unsigned a, unsigned b, double t)
{
    return lv_color_mix(lv_color_hex(b), lv_color_hex(a), (uint8_t)lround(fmin(fmax(t, 0), 1) * 255));
}

/** Basalt's heat scale for the live figures. */
static lv_color_t heat_at(double t)
{
    static const double stop[] = {0, .30, .48, .64, .82, 1};
    static const unsigned color[] = {0x2A333C, 0x5A2A1E, 0xB8401A, 0xF2662B, 0xFFB547, 0xFFF1D6};
    t = fmin(fmax(t, 0), 1);
    unsigned i = 1;
    while (i < 5 && stop[i] < t)
        ++i;
    return mix(color[i - 1], color[i], (t - stop[i - 1]) / (stop[i] - stop[i - 1]));
}

/* ---------- canvases ---------- */

static void surface_paint(Surface *s)
{
    if (!s->buf)
        return;
    lv_canvas_fill_bg(s->canvas, lv_color_hex(BG), LV_OPA_COVER);
    lv_layer_t layer;
    lv_canvas_init_layer(s->canvas, &layer);
    s->paint(&layer, s->buf->header.w, s->buf->header.h, s->data);
    lv_canvas_finish_layer(s->canvas, &layer);
}

static void surface_resized(lv_event_t *event)
{
    Surface *s = lv_event_get_user_data(event);
    const int32_t w = lv_obj_get_content_width(s->box), h = lv_obj_get_content_height(s->box);
    if (w <= 0 || h <= 0 || (s->buf && s->buf->header.w == w && s->buf->header.h == h))
        return;
    lv_draw_buf_t *next = lv_draw_buf_create((uint32_t)w, (uint32_t)h, LV_COLOR_FORMAT_XRGB8888, LV_STRIDE_AUTO);
    if (!next)
        return;
    lv_canvas_set_draw_buf(s->canvas, next);
    if (s->buf)
        lv_draw_buf_destroy(s->buf);
    s->buf = next;
    surface_paint(s);
}

static void surface_create(Surface *s, lv_obj_t *parent, paint_fn paint, void *data)
{
    s->paint = paint;
    s->data = data;
    s->box = box(parent, LV_FLEX_FLOW_ROW);
    s->canvas = lv_canvas_create(s->box);
    lv_obj_add_event_cb(s->box, surface_resized, LV_EVENT_SIZE_CHANGED, s);
}

/* ---------- area charts ---------- */

static double nice(double v)
{
    const double p = pow(10, floor(log10(v)));
    static const double steps[] = {1, 1.5, 2, 2.5, 3, 4, 5, 6, 8, 10};
    for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i)
        if (steps[i] * p >= v)
            return steps[i] * p;
    return 10 * p;
}

/** Newest sample on the left, as on the other Dashboard charts; the area is drawn as 2 px columns. */
static void paint_series(lv_layer_t *layer, int32_t w, int32_t h, void *data)
{
    Series *s = data;
    double top = fmax(40, isfinite(s->shown) ? s->shown : 0);
    for (int i = 0; i < s->n; ++i)
        top = fmax(top, s->v[i]);
    top = nice(top);
    char tick[16];
    compact(tick, sizeof(tick), top);
    set_text(s->tick, tick);

    const unsigned stroke = s->live ? ACCENT : FG2;
    const lv_color_t fill = s->live ? mix(BG, ACCENT, .16) : mix(BG, FG2, .08);
    const double base = h - 2, span = (h - 2) * .9;
#define Y(v) (base - fmin((v), top) / top * span - (h - 2) * .03)
    lv_draw_rect_dsc_t column;
    lv_draw_rect_dsc_init(&column);
    column.bg_color = fill;
    column.bg_opa = LV_OPA_COVER;
    const int count = s->n < POINTS ? s->n : POINTS;
    if (count >= 2) {
        const double step = (double)(w - 1) / (POINTS - 1);
        for (int32_t x = 0; x <= (int32_t)lround(step * (count - 1)); x += 2) {
            const double t = x / step;
            const int i = (int)t;
            const double f = t - i;
            const double a = s->v[s->n - 1 - i], b = i + 1 < count ? s->v[s->n - 2 - i] : a;
            lv_area_t area = {x, (int32_t)Y(a + (b - a) * f), x + 1, (int32_t)base};
            lv_draw_rect(layer, &column, &area);
        }
        lv_point_precise_t points[POINTS];
        for (int i = 0; i < count; ++i)
            points[i] = (lv_point_precise_t){(lv_value_precise_t)(i * step), (lv_value_precise_t)Y(s->v[s->n - 1 - i])};
        lv_draw_line_dsc_t line;
        lv_draw_line_dsc_init(&line);
        line.points = points;
        line.point_cnt = count;
        line.width = 3;
        line.color = lv_color_hex(stroke);
        line.round_start = line.round_end = 1;
        lv_draw_line(layer, &line);
    }
#undef Y
    lv_draw_line_dsc_t baseline;
    lv_draw_line_dsc_init(&baseline);
    baseline.p1 = (lv_point_precise_t){0, h - 1};
    baseline.p2 = (lv_point_precise_t){w, h - 1};
    baseline.width = 2;
    baseline.color = lv_color_hex(RAISED);
    lv_draw_line(layer, &baseline);
}

/* ---------- the expert map ---------- */

static void hexagon(lv_layer_t *layer, double cx, double cy, double h, lv_color_t color)
{
    lv_point_precise_t p[6];
    for (int k = 0; k < 6; ++k) {
        const double a = M_PI / 3 * k - M_PI / 2;
        p[k] = (lv_point_precise_t){(lv_value_precise_t)(cx + cos(a) * h / 2), (lv_value_precise_t)(cy + sin(a) * h / 2)};
    }
    lv_draw_triangle_dsc_t tri;
    lv_draw_triangle_dsc_init(&tri);
    tri.color = color;
    tri.opa = LV_OPA_COVER;
    static const int fan[4][3] = {{0, 1, 2}, {0, 2, 3}, {0, 3, 5}, {3, 4, 5}};
    for (int t = 0; t < 4; ++t) {
        tri.p[0] = p[fan[t][0]];
        tri.p[1] = p[fan[t][1]];
        tri.p[2] = p[fan[t][2]];
        lv_draw_triangle(layer, &tri);
    }
}

/** Basalt's mapLayout: the column count that gives the biggest cells that still fit. */
static void paint_map(lv_layer_t *layer, int32_t w, int32_t h, void *data)
{
    (void)data;
    const int n = (int)strlen(cells);
    if (!n)
        return;
    const double g = 3;
    int best_c = 40;
    double best_w = 0;
    for (int c = 8; c <= 90; ++c) {
        const double cw = w / (c + .5) - g, ch = cw * 1.1547;
        const int r = (n + c - 1) / c;
        if (cw > 3 && r * (ch * .75 + g * .87) + ch * .25 <= h && cw > best_w) {
            best_w = cw;
            best_c = c;
        }
    }
    if (best_w <= 0)
        best_w = 8;
    const double cw = best_w, ch = cw * 1.1547, sx = cw + g, sy = ch * .75 + g * .87;
    const int rows = (n + best_c - 1) / best_c;
    const double ox = (w - (best_c * sx + sx / 2 - g)) / 2, oy = (h - (rows * sy + ch * .25)) / 2;
    for (int i = 0; i < n; ++i) {
        const int code = cells[i] - '0', tier = code & 3, row = i / best_c, col = i % best_c;
        const double bright = heat[i] >= '0' && heat[i] <= '9' ? (heat[i] - '0') / 9.0 : 0;
        const double cx = ox + cw / 2 + col * sx + (row % 2 ? sx / 2 : 0), cy = oy + ch / 2 + row * sy;
        const lv_color_t fill = mix(BG, tier_color[tier], .3 + .7 * bright);
        if (code >= 4) {
            hexagon(layer, cx, cy, ch, lv_color_hex(ACCENT));
            hexagon(layer, cx, cy, ch - 5, fill);
        } else {
            hexagon(layer, cx, cy, ch, fill);
        }
    }
}

static void paint_swatch(lv_layer_t *layer, int32_t w, int32_t h, void *data)
{
    hexagon(layer, w / 2.0, h / 2.0, fmin(w, h), lv_color_hex(tier_color[*(unsigned *)data]));
}

/* ---------- the start/load button ---------- */

static const char *action_for(const cJSON *llm)
{
    const char *state = str(llm, "state");
    if (!strcmp(state, "offline") && cJSON_IsTrue(field(llm, "can_start")))
        return "start";
    return !strcmp(state, "unloaded") ? "load" : NULL;
}

static void show_button(const cJSON *llm)
{
    const char *state = str(llm, "state"), *action = action_for(llm);
    if (waiting && strcmp(state, requested_from) != 0) {
        waiting = false;
        set_text(none_feedback, "");
    }
    const bool busy = pending || waiting;
    lv_obj_set_hidden(none_button, !action);
    if (!action)
        return;
    const bool start = !strcmp(busy && requested ? requested : action, "start");
    set_text(none_button_label, busy ? (start ? "Starting Basalt…" : "Loading model…") : (start ? "Start Basalt" : "Load model"));
    lv_obj_set_state(none_button, LV_STATE_DISABLED, busy);
}

static void request_action(lv_event_t *event)
{
    (void)event;
    const cJSON *llm = field(current, "llm");
    const char *action = action_for(llm);
    if (!action || pending || waiting)
        return;
    if (!send_action(action)) {
        set_text(none_feedback, "Request failed");
        return;
    }
    requested = action;
    snprintf(requested_from, sizeof(requested_from), "%s", str(llm, "state"));
    pending = true;
    request_tick = lv_tick_get();
    set_text(none_feedback, "");
    show_button(llm);
}

void llm_view_action_result(bool ok)
{
    if (!pending)
        return;
    pending = false;
    waiting = ok;
    request_tick = lv_tick_get();
    set_text(none_feedback, ok ? "" : "Request refused");
    show_button(field(current, "llm"));
}

/* ---------- filling the page ---------- */

static void load_series(Series *s, const cJSON *array, bool live, double shown)
{
    s->n = 0;
    const cJSON *item;
    cJSON_ArrayForEach(item, array) {
        if (s->n == POINTS)
            break;
        const double v = cJSON_GetNumberValue(item);
        s->v[s->n++] = isfinite(v) && v > 0 ? (float)v : 0;
    }
    s->live = live;
    s->shown = shown;
}

/** The state word, with Basalt's phase annotation when exactly one request runs. */
static void state_word(const cJSON *llm, char *out, size_t size, unsigned *color)
{
    const char *state = str(llm, "state"), *phase = str(llm, "phase");
    *color = FG2;
    if (!cJSON_IsObject(llm)) {
        snprintf(out, size, "No data");
        *color = FG3;
    } else if (!strcmp(state, "offline")) {
        snprintf(out, size, "Offline");
        *color = ERR;
    } else if (!strcmp(state, "unloaded")) {
        snprintf(out, size, "Unloaded");
    } else if (!strcmp(state, "loading")) {
        const double p = num(llm, "load_percent");
        snprintf(out, size, isfinite(p) ? "Loading %.0f%%" : "Loading", p);
        *color = WARN;
    } else if (!strcmp(state, "asleep")) {
        snprintf(out, size, "Asleep");
    } else if (!strcmp(state, "generating")) {
        *color = ACCENT;
        if (!strcmp(phase, "thinking"))
            snprintf(out, size, "Thinking");
        else if (!strcmp(phase, "answering"))
            snprintf(out, size, "Answering");
        else if (!strncmp(phase, "writing a tool call: ", 21))
            snprintf(out, size, "Tool call: %s", phase + 21);
        else if (!strncmp(phase, "writing a tool call", 19) || !strcmp(phase, "tool call complete"))
            snprintf(out, size, "Tool call");
        else
            snprintf(out, size, "Generating");
    } else if (!strcmp(state, "reading")) {
        snprintf(out, size, "Reading");
        *color = ACCENT;
    } else {
        snprintf(out, size, "%c%s", state[0] >= 'a' && state[0] <= 'z' ? state[0] - 32 : state[0], state[0] ? state + 1 : "");
    }
}

static void show_header(const cJSON *llm)
{
    const char *model = str(llm, "model");
    set_text(header_model, *model ? model : "no model");
    set_color(header_model, *model ? FG : FG3);
    char word[64], meta[160] = "", part[64], a[16], b[16];
    unsigned color;
    state_word(llm, word, sizeof(word), &color);
    set_text(header_state, word);
    set_color(header_state, color);
    const double active = num(llm, "slots_active"), total = num(llm, "slots_total"), queued = num(llm, "queued");
    const double ctx = num(llm, "context_tokens"), ctx_max = num(llm, "context_max"), ttft = num(llm, "ttft_s");
    if (isfinite(active) && isfinite(total))
        snprintf(meta, sizeof(meta), "%.0f of %.0f slots", active, total);
    if (isfinite(queued) && queued > 0) {
        snprintf(part, sizeof(part), "%squeue %.0f", *meta ? " · " : "", queued);
        strncat(meta, part, sizeof(meta) - strlen(meta) - 1);
    }
    if (isfinite(ctx) && isfinite(ctx_max) && ctx_max > 0) {
        compact(a, sizeof(a), ctx);
        compact(b, sizeof(b), ctx_max);
        snprintf(part, sizeof(part), "%sctx %s / %s", *meta ? " · " : "", a, b);
        strncat(meta, part, sizeof(meta) - strlen(meta) - 1);
    }
    if (isfinite(ttft)) {
        snprintf(part, sizeof(part), "%sTTFT %.2f s", *meta ? " · " : "", ttft);
        strncat(meta, part, sizeof(meta) - strlen(meta) - 1);
    }
    set_text(header_meta, meta);
}

static void show_decode(const cJSON *llm)
{
    Rate *r = &decode;
    const double active = num(llm, "slots_active"), total = num(llm, "slots_total");
    const bool live = cJSON_IsTrue(field(llm, "decode_live"));
    const double v = num(llm, "decode_tok_s");
    char value[32], line[96], a[24];
    if (isfinite(v))
        snprintf(value, sizeof(value), v < 1000 ? "%.1f" : "%.0f", v); /* the 200 px face has no comma */
    else
        snprintf(value, sizeof(value), "-");
    set_text(r->value, value);
    set_text(r->span, live ? (isfinite(total) && total > 1 ? "all slots" : "live") : isfinite(v) ? "last request" : "");
    if (live) {
        const double best = num(llm, "best_decode_tok_s");
        const double top = fmax(400, ceil(fmax(isfinite(best) ? best : 0, v) * 1.1 / 100) * 100);
        lv_obj_set_style_text_color(r->value, heat_at(fmax(.56, v / top)), 0);
    } else {
        set_color(r->value, FG);
    }
    line[0] = '\0';
    snprintf(a, sizeof(a), isfinite(active) && active > 0 ? "%.0f busy" : "idle", active);
    if (isfinite(total) && total > 1)
        snprintf(line, sizeof(line), "%.0f slots · %s", total, a);
    else if (isfinite(total))
        snprintf(line, sizeof(line), "1 slot · %s", a);
    set_text(r->sub, line);
    load_series(&r->series, field(llm, "decode_history"), live, v);
    surface_paint(&r->chart);
}

static void show_slots(const cJSON *llm)
{
    const cJSON *list = field(llm, "slots");
    const int n = cJSON_IsArray(list) ? (int)fmin(cJSON_GetArraySize(list), SLOT_CELLS) : 0;
    int busy = 0;
    lv_obj_set_hidden(slots_col, n == 0);
    for (int i = 0; i < SLOT_CELLS; ++i) {
        SlotCell *c = &slot_cells[i];
        lv_obj_set_hidden(c->card, i >= n);
        if (i >= n)
            continue;
        const cJSON *slot = cJSON_GetArrayItem(list, i);
        const char *state = str(slot, "state");
        const bool decoding = !strcmp(state, "decoding"), reading = !strcmp(state, "reading");
        const bool live = cJSON_IsTrue(field(slot, "tok_s_live"));
        const double id = num(slot, "id"), rate = num(slot, "tok_s");
        const double used = num(slot, "ctx_used"), limit = num(slot, "n_ctx");
        char text_buf[48], a[16], b[16];
        busy += decoding || reading;
        snprintf(text_buf, sizeof(text_buf), "Slot %.0f", isfinite(id) ? id + 1 : i + 1);
        set_text(c->name, text_buf);
        set_text(c->state, decoding ? "Decoding" : reading ? "Reading" : "Idle");
        set_color(c->state, decoding ? ACCENT : reading ? FG : FG3);
        if (isfinite(rate))
            snprintf(text_buf, sizeof(text_buf), rate < 1000 ? "%.1f" : "%.0f", rate);
        else
            snprintf(text_buf, sizeof(text_buf), "-");
        set_text(c->value, text_buf);
        set_color(c->value, live ? ACCENT : isfinite(rate) ? FG : FG3);
        set_text(c->unit, live || !isfinite(rate) ? "tok/s" : "tok/s · last");
        text_buf[0] = '\0';
        if (isfinite(used) && isfinite(limit)) {
            compact(a, sizeof(a), used);
            compact(b, sizeof(b), limit);
            snprintf(text_buf, sizeof(text_buf), "%s / %s", a, b);
        }
        set_text(c->ctx, *text_buf ? text_buf : "-");
        const double share = isfinite(used) && isfinite(limit) && limit > 0 ? fmin(used / limit, 1) : 0;
        lv_bar_set_value(c->bar, (int32_t)lround(share * 1000), LV_ANIM_OFF);
        lv_obj_set_style_bg_color(c->bar, lv_color_hex(share >= .9 ? ERR : share >= .7 ? WARN : OK), LV_PART_INDICATOR);
    }
    char span[32] = "";
    if (n)
        snprintf(span, sizeof(span), busy ? "%d of %d busy" : "all idle", busy, n);
    set_text(slots_span, span);
}

static void show_experts(const cJSON *llm)
{
    const cJSON *experts = field(llm, "experts");
    lv_obj_set_hidden(exp_col, !cJSON_IsObject(experts));
    if (!cJSON_IsObject(experts))
        return;
    for (unsigned t = 0; t < TIERS; ++t) {
        const double share = num(experts, tier_key[t]);
        const bool optional = t == 1 || t == 3;
        lv_obj_set_hidden(legend_box[t], optional && !isfinite(share));
        char pct[16] = "-";
        if (isfinite(share))
            snprintf(pct, sizeof(pct), "%.1f%%", share);
        set_text(legend_pct[t], pct);
    }
    const double held = num(experts, "held"), total = num(experts, "total");
    char left[64] = "", a[24], b[24];
    if (isfinite(held) && isfinite(total)) {
        if (held >= total) {
            snprintf(left, sizeof(left), "All in VRAM");
        } else {
            thousands(a, sizeof(a), held);
            thousands(b, sizeof(b), total);
            snprintf(left, sizeof(left), "%s of %s in VRAM", a, b);
        }
    }
    set_text(exp_key_left, left);
    snprintf(cells, sizeof(cells), "%s", str(experts, "cells"));
    snprintf(heat, sizeof(heat), "%s", str(experts, "heat"));
    surface_paint(&map_surface);
}

static void show_down(const cJSON *llm)
{
    const char *state = str(llm, "state");
    char title[64], sub[96] = "";
    if (!cJSON_IsObject(llm)) {
        snprintf(title, sizeof(title), "No data from the PC");
        snprintf(sub, sizeof(sub), "Waiting for the KVMPanel companion");
    } else if (!strcmp(state, "offline")) {
        snprintf(title, sizeof(title), "Basalt is offline");
        snprintf(sub, sizeof(sub), cJSON_IsTrue(field(llm, "can_start"))
                                       ? "Start it from here"
                                       : "Set a start command in the PC companion to start it from here");
    } else if (!strcmp(state, "unloaded")) {
        snprintf(title, sizeof(title), "No model loaded");
        snprintf(sub, sizeof(sub), "Basalt is running");
    } else if (!strcmp(state, "loading")) {
        snprintf(title, sizeof(title), "Loading model");
        snprintf(sub, sizeof(sub), "%s", str(llm, "model"));
    } else {
        snprintf(title, sizeof(title), "Model asleep");
        snprintf(sub, sizeof(sub), "It wakes on the next request");
    }
    set_text(none_title, title);
    set_text(none_sub, sub);
    /* the model Start / Load brings up: the PC companion's default, else Basalt's own */
    const char *next = str(llm, "next_model");
    const bool offer = (!strcmp(state, "offline") && cJSON_IsTrue(field(llm, "can_start"))) || !strcmp(state, "unloaded");
    set_text(none_model, next);
    lv_obj_set_hidden(none_model, !offer || !*next);
    /* loading puts the progress ring to the left of the text, the rest stay centred */
    const bool loading = !strcmp(state, "loading");
    const double p = num(llm, "load_percent");
    char value[16] = "-";
    if (isfinite(p))
        snprintf(value, sizeof(value), "%.0f", fmin(p, 100));
    lv_obj_set_hidden(none_ring, !loading);
    lv_arc_set_value(none_ring, isfinite(p) ? (int32_t)lround(fmin(p, 100)) : 0);
    set_text(none_ring_value, value);
    lv_obj_set_flex_align(none_text, LV_FLEX_ALIGN_CENTER, loading ? LV_FLEX_ALIGN_START : LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    show_button(llm);
}

/** 9000 s -> "2 h 30 m", 390000 s -> "4 d 12 h". */
static void countdown(char *out, size_t size, double left)
{
    const unsigned s = (unsigned)left;
    if (s >= 86400)
        snprintf(out, size, "%u d %u h", s / 86400, s / 3600 % 24);
    else if (s >= 3600)
        snprintf(out, size, "%u h %02u m", s / 3600, s / 60 % 60);
    else
        snprintf(out, size, "%u m", (s + 59) / 60);
}

/** Show one window; *soonest collects the nearest future reset of the card, *waiting an expired one. */
static void show_limit(Limit *cell, const cJSON *item, time_t now, double *soonest, bool *waiting)
{
    set_text(cell->window, str(item, "label"));
    const double used = num(item, "used_percent"), reset = num(item, "reset_at"), observed = num(item, "observed_at");
    const bool clock = now >= 1700000000, known = isfinite(reset) && reset > 0;
    const bool expired = known && clock && reset <= (double)now;
    char value[16] = "-";
    *waiting |= expired;
    if (known && clock && !expired && !(reset - (double)now >= *soonest))
        *soonest = reset - (double)now;
    if (!expired && isfinite(used))
        snprintf(value, sizeof(value), "%.0f%%", used);
    set_text(cell->used, value);
    set_color(cell->used, !expired && isfinite(used) && used >= 90 ? ACCENT : FG);
    lv_bar_set_value(cell->bar, !expired && isfinite(used) ? (int32_t)fmin(used, 100) : 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(cell->bar, lv_color_hex(!expired && isfinite(used) && used >= 90 ? ACCENT : FG2),
                              LV_PART_INDICATOR);
    /* a reading older than ten minutes is dimmed rather than explained */
    const bool stale = clock && isfinite(observed) && observed > 0 && (double)now - observed >= 600;
    if (stale && !expired && isfinite(used) && used < 90)
        set_color(cell->used, FG3);
}

static void show_limits(time_t now)
{
    const cJSON *item;
    unsigned groups = 0;
    for (unsigned g = 0; g < GROUPS; ++g) {
        limit_groups[g].used = 0;
        limit_groups[g].soonest = INFINITY;
        limit_groups[g].waiting = false;
    }
    /* windows of the same provider share a card, cards in order of first appearance */
    cJSON_ArrayForEach(item, field(current, "quotas")) {
        const char *provider = str(item, "provider");
        if (!*provider)
            continue;
        unsigned g = 0;
        while (g < groups && strcmp(limit_groups[g].provider, provider))
            ++g;
        if (g == GROUPS)
            continue;
        LimitGroup *group = &limit_groups[g];
        if (g == groups) {
            ++groups;
            group->provider = provider;
            set_text(group->name, !strcmp(provider, "codex")    ? "Codex"
                                  : !strcmp(provider, "claude") ? "Claude Code"
                                                                : provider);
        }
        if (group->used == WINDOWS)
            continue;
        show_limit(&group->w[group->used++], item, now, &group->soonest, &group->waiting);
    }
    for (unsigned g = 0; g < GROUPS; ++g) {
        char next[48] = "", in[24];
        if (isfinite(limit_groups[g].soonest)) {
            countdown(in, sizeof(in), limit_groups[g].soonest);
            snprintf(next, sizeof(next), "resets in %s", in);
        } else if (limit_groups[g].waiting) {
            snprintf(next, sizeof(next), "waiting for new limits");
        }
        set_text(limit_groups[g].next, next);
        lv_obj_set_hidden(limit_groups[g].card, g >= groups);
        for (unsigned i = 0; i < WINDOWS; ++i)
            lv_obj_set_hidden(limit_groups[g].w[i].line, i >= limit_groups[g].used);
    }
    lv_obj_set_hidden(limits_empty, groups != 0);
}

/* ---------- the "model loaded" pop-up ---------- */

enum { TOAST_HOLD_MS = 3000, TOAST_FADE_MS = 250 };

static void toast_scale(void *obj, int32_t v) { lv_obj_set_style_transform_scale(obj, v, 0); }
static void toast_fade(void *obj, int32_t v) { lv_obj_set_style_opa(obj, (lv_opa_t)v, 0); }
static void hero_fade(void *obj, int32_t v) { lv_obj_set_style_opa(obj, (lv_opa_t)v, 0); }
static void toast_gone(lv_anim_t *a) { lv_obj_set_hidden(a->var, true); }

static void toast_hide(lv_event_t *event)
{
    (void)event;
    lv_anim_delete(toast, NULL);
    lv_anim_delete(hero, NULL);
    lv_obj_set_hidden(toast, true);
    lv_obj_set_style_opa(hero, LV_OPA_COVER, 0);
}

/**
 * The card pops up over an empty hero so it stands out; when it fades out the figures fade in
 * underneath. A tap dismisses it at once. Without a duration (NAN) the "in N s" line is left out.
 */
static void show_toast(const char *title, double seconds, const char *model)
{
    char value[16];
    snprintf(value, sizeof(value), "%.0f", seconds);
    set_text(toast_title, title);
    set_text(toast_value, value);
    lv_obj_set_hidden(toast_figure, !isfinite(seconds));
    set_text(toast_model, model);
    lv_anim_delete(toast, NULL);
    lv_anim_delete(hero, NULL);
    lv_obj_set_style_opa(toast, LV_OPA_COVER, 0);
    lv_obj_set_style_opa(hero, LV_OPA_TRANSP, 0);
    lv_obj_set_hidden(toast, false);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, toast);
    lv_anim_set_exec_cb(&a, toast_scale);
    lv_anim_set_values(&a, 200, 256);
    lv_anim_set_duration(&a, 260);
    lv_anim_set_path_cb(&a, lv_anim_path_overshoot);
    lv_anim_start(&a);
    lv_anim_set_exec_cb(&a, toast_fade);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
    lv_anim_set_delay(&a, TOAST_HOLD_MS);
    lv_anim_set_duration(&a, TOAST_FADE_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
    lv_anim_set_early_apply(&a, false);
    lv_anim_set_completed_cb(&a, toast_gone);
    lv_anim_start(&a);
    lv_anim_t b = a;
    lv_anim_set_var(&b, hero);
    lv_anim_set_exec_cb(&b, hero_fade);
    lv_anim_set_values(&b, LV_OPA_TRANSP, LV_OPA_COVER);
    lv_anim_set_path_cb(&b, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&b, NULL);
    lv_anim_start(&b);
}

static void build_toast(lv_obj_t *parent)
{
    toast = box(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_floating(toast, true);
    lv_obj_set_flex_align(toast, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_min_width(toast, 640, 0);
    lv_obj_set_style_bg_color(toast, lv_color_hex(B800), 0);
    lv_obj_set_style_bg_opa(toast, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(toast, 2, 0);
    lv_obj_set_style_border_color(toast, lv_color_hex(ACCENT_LINE), 0);
    lv_obj_set_style_radius(toast, 28, 0);
    lv_obj_set_style_shadow_width(toast, 80, 0);
    lv_obj_set_style_shadow_color(toast, lv_color_black(), 0);
    lv_obj_set_style_shadow_opa(toast, LV_OPA_60, 0);
    lv_obj_set_style_pad_hor(toast, 72, 0);
    lv_obj_set_style_pad_ver(toast, 48, 0);
    lv_obj_set_style_pad_row(toast, 14, 0);
    lv_obj_set_style_transform_pivot_x(toast, lv_pct(50), 0);
    lv_obj_set_style_transform_pivot_y(toast, lv_pct(50), 0);
    toast_title = key_label(toast, "MODEL LOADED");
    set_color(toast_title, ACCENT);
    lv_obj_t *figure = toast_figure = box(toast, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(figure, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(figure, 14, 0);
    text(figure, &geist_40, FG2, "in");
    toast_value = text(figure, &geist_mono_96, FG, "-");
    lv_obj_t *unit = text(figure, &geist_40, FG2, "s");
    lv_obj_set_style_pad_bottom(unit, 18, 0);
    toast_model = text(toast, &geist_mono_32, FG3, "");
    lv_obj_set_clickable(toast, true);
    lv_obj_add_event_cb(toast, toast_hide, LV_EVENT_CLICKED, NULL);
    lv_obj_align(toast, LV_ALIGN_CENTER, 0, -60);
    lv_obj_set_hidden(toast, true);
}

void llm_view_update(const cJSON *snapshot)
{
    cJSON *copy = snapshot ? cJSON_Duplicate(snapshot, true) : NULL;
    if (snapshot && !copy)
        return;
    cJSON_Delete(snapshot_copy);
    snapshot_copy = copy;
    current = copy;
    const cJSON *llm = field(current, "llm");
    const char *state = str(llm, "state");
    const bool down = !cJSON_IsObject(llm) || !strcmp(state, "offline") || !strcmp(state, "unloaded") ||
                      !strcmp(state, "loading") || !strcmp(state, "asleep");
    show_header(llm);
    lv_obj_set_hidden(decode.col, down);
    lv_obj_set_hidden(slots_col, down);
    lv_obj_set_hidden(none_box, !down);
    if (down) {
        lv_obj_set_hidden(exp_col, true);
        show_down(llm);
    } else {
        show_decode(llm);
        show_slots(llm);
        show_experts(llm);
    }
    /*
     * A load this page watched has just finished, or the model woke from Basalt's sleep. A wake shows as a
     * short load, or, when it takes under a poll, goes straight from asleep to up with no duration.
     */
    const double load_s = num(llm, "load_s");
    const bool was_loading = !strcmp(last_state, "loading");
    if (!strcmp(state, "asleep"))
        slept = true;
    else if (!cJSON_IsObject(llm) || !strcmp(state, "offline") || !strcmp(state, "unloaded"))
        slept = false;
    if (!down && slept && (was_loading || !strcmp(last_state, "asleep")))
        show_toast("MODEL AWAKE", was_loading ? load_s : NAN, str(llm, "model"));
    else if (!down && was_loading && isfinite(load_s))
        show_toast("MODEL LOADED", load_s, str(llm, "model"));
    if (!down)
        slept = false;
    snprintf(last_state, sizeof(last_state), "%s", state);
    show_limits(time(NULL));
}

void llm_view_tick(void)
{
    show_limits(time(NULL));
    if (pending && lv_tick_elaps(request_tick) >= 5000)
        llm_view_action_result(false);
    if (waiting && lv_tick_elaps(request_tick) >= 300000) {
        waiting = false;
        set_text(none_feedback, "No response from Basalt");
        show_button(field(current, "llm"));
    }
}

/* ---------- building the page ---------- */

static void build_rate(Rate *r, lv_obj_t *parent, const char *name, const lv_font_t *font, int32_t tracking)
{
    r->col = box(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_height(r->col, lv_pct(100));
    lv_obj_t *head = box(r->col, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(head, 16, 0);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    r->k = key_label(head, name);
    r->span = text(head, &geist_mono_24, FG3, "");
    lv_obj_t *figure = box(r->col, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(figure, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(figure, 20, 0);
    lv_obj_set_style_pad_top(figure, font == &geist_mono_200 ? 12 : 24, 0);
    r->value = text(figure, font, FG, "-");
    lv_obj_set_style_text_letter_space(r->value, tracking, 0);
    r->unit = text(figure, &geist_mono_32, FG3, "tok/s");
    lv_obj_set_style_pad_bottom(r->unit, font == &geist_mono_200 ? 30 : 14, 0);
    r->sub = text(r->col, &geist_mono_24, FG3, "");
    lv_obj_set_style_pad_top(r->sub, 14, 0);
    lv_obj_t *chart = box(r->col, LV_FLEX_FLOW_ROW);
    lv_obj_set_width(chart, lv_pct(100));
    lv_obj_set_style_pad_top(chart, 28, 0);
    grow(chart, 1);
    surface_create(&r->chart, chart, paint_series, &r->series);
    lv_obj_set_height(r->chart.box, lv_pct(100));
    grow(r->chart.box, 1);
    r->series.tick = text(chart, &geist_mono_24, FG3, "");
    lv_obj_set_style_pad_left(r->series.tick, 12, 0);
    lv_obj_set_width(r->series.tick, 72);
}

static void build_slots(lv_obj_t *parent)
{
    slots_col = box(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_size(slots_col, 0, lv_pct(100));
    grow(slots_col, 10);
    lv_obj_t *head = box(slots_col, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(head, 16, 0);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    key_label(head, "SLOTS");
    slots_span = text(head, &geist_mono_24, FG3, "");
    /* one wide card per slot: name and state, decode rate, context */
    lv_obj_t *list = box(slots_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_width(list, lv_pct(100));
    grow(list, 1);
    lv_obj_set_style_pad_top(list, 28, 0);
    lv_obj_set_style_pad_row(list, 14, 0);
    for (int i = 0; i < SLOT_CELLS; ++i) {
        SlotCell *c = &slot_cells[i];
        c->card = box(list, LV_FLEX_FLOW_ROW);
        lv_obj_set_size(c->card, lv_pct(100), 0);
        grow(c->card, 1);
        lv_obj_set_flex_align(c->card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_bg_color(c->card, lv_color_hex(B800), 0);
        lv_obj_set_style_bg_opa(c->card, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(c->card, 20, 0);
        lv_obj_set_style_pad_hor(c->card, 22, 0);
        lv_obj_set_style_pad_column(c->card, 16, 0);
        lv_obj_t *who = box(c->card, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_width(who, 118);
        lv_obj_set_style_pad_row(who, 6, 0);
        c->name = text(who, &geist_28, FG, "");
        c->state = text(who, &geist_mono_24, FG3, "");
        lv_obj_t *figure = box(c->card, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_width(figure, 0);
        grow(figure, 1);
        lv_obj_set_style_pad_row(figure, 2, 0);
        c->value = text(figure, &geist_mono_56, FG, "-");
        c->unit = text(figure, &geist_mono_24, FG3, "tok/s");
        lv_obj_t *ctx = box(c->card, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_width(ctx, 160);
        lv_obj_set_flex_align(ctx, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
        lv_obj_set_style_pad_row(ctx, 10, 0);
        c->ctx = text(ctx, &geist_mono_24, FG2, "-");
        c->bar = lv_bar_create(ctx);
        lv_obj_set_size(c->bar, lv_pct(100), 6);
        lv_bar_set_range(c->bar, 0, 1000);
        lv_obj_set_style_bg_color(c->bar, lv_color_hex(BG), 0);
        lv_obj_set_style_radius(c->bar, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_radius(c->bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    }
}

static void build_experts(lv_obj_t *parent)
{
    exp_col = box(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_size(exp_col, 480, lv_pct(100));
    key_label(exp_col, "EXPERTS");
    lv_obj_t *legend = box(exp_col, LV_FLEX_FLOW_ROW);
    lv_obj_set_width(legend, lv_pct(100));
    lv_obj_set_style_pad_top(legend, 28, 0);
    for (unsigned t = 0; t < TIERS; ++t) {
        legend_box[t] = box(legend, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_width(legend_box[t], 0);
        grow(legend_box[t], 1);
        lv_obj_set_style_pad_row(legend_box[t], 10, 0);
        lv_obj_t *name = box(legend_box[t], LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(name, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(name, 12, 0);
        surface_create(&swatches[t], name, paint_swatch, &swatch_tier[t]);
        lv_obj_set_size(swatches[t].box, 18, 20);
        text(name, &geist_22, FG2, tier_name[t]);
        legend_pct[t] = text(legend_box[t], &geist_mono_32, FG, "-");
    }
    lv_obj_t *map = box(exp_col, LV_FLEX_FLOW_ROW);
    lv_obj_set_width(map, lv_pct(100));
    lv_obj_set_style_pad_ver(map, 24, 0);
    grow(map, 1);
    surface_create(&map_surface, map, paint_map, NULL);
    lv_obj_set_size(map_surface.box, lv_pct(100), lv_pct(100));
    lv_obj_t *key = box(exp_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(key, 8, 0);
    exp_key_left = text(key, &geist_mono_24, FG3, "");
    exp_key_right = text(key, &geist_mono_24, FG3, "Bright: recent · #ff7a3d Outline:# from RAM");
    lv_label_set_recolor(exp_key_right, true);
}

static void build_none(lv_obj_t *parent)
{
    none_box = box(parent, LV_FLEX_FLOW_ROW);
    lv_obj_set_height(none_box, lv_pct(100));
    grow(none_box, 1);
    lv_obj_set_flex_align(none_box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(none_box, 96, 0);

    none_ring = lv_arc_create(none_box);
    lv_obj_set_size(none_ring, 440, 440);
    lv_obj_set_clickable(none_ring, false);
    lv_arc_set_rotation(none_ring, 270);
    lv_arc_set_bg_angles(none_ring, 0, 360);
    lv_arc_set_range(none_ring, 0, 100);
    lv_obj_set_style_arc_width(none_ring, 28, 0);
    lv_obj_set_style_arc_color(none_ring, lv_color_hex(B800), 0);
    lv_obj_set_style_arc_width(none_ring, 28, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(none_ring, lv_color_hex(WARN), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(none_ring, true, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(none_ring, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(none_ring, 0, LV_PART_KNOB);
    lv_obj_t *figure = box(none_ring, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(figure, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(figure, 8, 0);
    lv_obj_center(figure);
    none_ring_value = text(figure, &geist_mono_96, FG, "-");
    lv_obj_t *percent = text(figure, &geist_40, FG3, "%");
    lv_obj_set_style_pad_bottom(percent, 18, 0);

    none_text = box(none_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(none_text, 28, 0);
    none_title = text(none_text, &geist_bold_72, FG2, "");
    none_sub = text(none_text, &geist_40, FG3, "");
    none_model = text(none_text, &geist_mono_32, FG2, "");
    none_button = lv_button_create(none_text);
    lv_obj_remove_style_all(none_button);
    lv_obj_set_style_border_width(none_button, 3, 0);
    lv_obj_set_style_border_color(none_button, lv_color_hex(ACCENT_LINE), 0);
    lv_obj_set_style_radius(none_button, 22, 0);
    lv_obj_set_style_pad_hor(none_button, 96, 0);
    lv_obj_set_style_pad_ver(none_button, 36, 0);
    lv_obj_set_style_min_width(none_button, 520, 0);
    lv_obj_set_style_bg_color(none_button, lv_color_hex(ACCENT), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(none_button, LV_OPA_20, LV_STATE_PRESSED);
    lv_obj_set_style_opa(none_button, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_add_event_cb(none_button, request_action, LV_EVENT_CLICKED, NULL);
    lv_obj_set_style_margin_top(none_button, 36, 0);
    none_button_label = text(none_button, &geist_40, ACCENT, "");
    lv_obj_center(none_button_label);
    none_feedback = text(none_text, &geist_mono_32, WARN, "");
}

static void build_limits(lv_obj_t *parent)
{
    lv_obj_t *section = box(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_width(section, lv_pct(100));
    lv_obj_set_style_pad_hor(section, GUT, 0);
    lv_obj_set_style_pad_top(section, 20, 0);
    lv_obj_set_style_pad_bottom(section, 28, 0);
    lv_obj_set_style_pad_row(section, 16, 0);
    lv_obj_set_style_border_side(section, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(section, 2, 0);
    lv_obj_set_style_border_color(section, lv_color_hex(LINE), 0);
    lv_obj_t *head = box(section, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(head, 16, 0);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    key_label(head, "AI LIMITS");
    limits_empty = text(section, &geist_28, FG3, "No limits from the PC yet");
    limits_row = box(section, LV_FLEX_FLOW_ROW);
    lv_obj_set_width(limits_row, lv_pct(100));
    lv_obj_set_style_pad_column(limits_row, 32, 0);
    for (unsigned g = 0; g < GROUPS; ++g) {
        LimitGroup *group = &limit_groups[g];
        group->card = box(limits_row, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_width(group->card, 0);
        grow(group->card, 1);
        lv_obj_set_style_bg_color(group->card, lv_color_hex(B800), 0);
        lv_obj_set_style_bg_opa(group->card, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(group->card, 20, 0);
        lv_obj_set_style_pad_hor(group->card, 32, 0);
        lv_obj_set_style_pad_ver(group->card, 20, 0);
        lv_obj_set_style_pad_row(group->card, 14, 0);
        group->head = box(group->card, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(group->head, 20, 0);
        lv_obj_set_flex_align(group->head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
        group->name = text(group->head, &geist_28, FG, "");
        group->next = text(group->head, &geist_mono_24, FG3, "");
        lv_obj_set_style_pad_bottom(group->next, 2, 0);
        group->rows = box(group->card, LV_FLEX_FLOW_ROW);
        lv_obj_set_width(group->rows, lv_pct(100));
        lv_obj_set_style_pad_column(group->rows, 40, 0);
        for (unsigned i = 0; i < WINDOWS; ++i) {
            Limit *c = &group->w[i];
            c->line = box(group->rows, LV_FLEX_FLOW_ROW);
            lv_obj_set_width(c->line, 0);
            grow(c->line, 1);
            lv_obj_set_style_pad_column(c->line, 16, 0);
            lv_obj_set_flex_align(c->line, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            c->window = text(c->line, &geist_mono_24, FG3, "");
            c->bar = lv_bar_create(c->line);
            lv_obj_set_size(c->bar, 0, 8);
            grow(c->bar, 1);
            lv_obj_set_style_bg_color(c->bar, lv_color_hex(BG), 0);
            lv_obj_set_style_radius(c->bar, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_radius(c->bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
            c->used = text(c->line, &geist_mono_32, FG, "-");
            lv_obj_set_width(c->used, 96);
            lv_obj_set_style_text_align(c->used, LV_TEXT_ALIGN_RIGHT, 0);
            lv_obj_set_hidden(c->line, true);
        }
        lv_obj_set_hidden(group->card, true);
    }
}

void llm_view_create(lv_obj_t *target, llm_view_action_fn action)
{
    page = target;
    send_action = action;
    lv_obj_set_style_bg_color(page, lv_color_hex(BG), 0);
    lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(page, 0, 0);
    lv_obj_set_style_pad_row(page, 0, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(page, LV_DIR_NONE);

    lv_obj_t *header = box(page, LV_FLEX_FLOW_ROW);
    lv_obj_set_size(header, lv_pct(100), 96);
    lv_obj_set_style_pad_hor(header, GUT, 0);
    lv_obj_set_style_pad_column(header, 22, 0);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_border_side(header, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(header, 2, 0);
    lv_obj_set_style_border_color(header, lv_color_hex(LINE_SOFT), 0);
    text(header, &geist_bold_44, FG, "Basalt");
    text(header, &geist_28, RAISED, "/");
    header_model = text(header, &geist_mono_32, FG, "");
    lv_obj_set_width(header_model, 0);
    grow(header_model, 1);
    lv_label_set_long_mode(header_model, LV_LABEL_LONG_DOT);
    lv_obj_t *right = box(header, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(right, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_row(right, 8, 0);
    header_state = text(right, &geist_mono_32, FG2, "");
    header_meta = text(right, &geist_mono_24, FG3, "");

    hero = box(page, LV_FLEX_FLOW_ROW);
    lv_obj_set_width(hero, lv_pct(100));
    grow(hero, 1);
    lv_obj_set_style_pad_hor(hero, GUT, 0);
    lv_obj_set_style_pad_top(hero, 36, 0);
    lv_obj_set_style_pad_bottom(hero, 32, 0);
    lv_obj_set_style_pad_column(hero, 48, 0);
    build_rate(&decode, hero, "DECODE", &geist_mono_200, -12);
    lv_obj_set_width(decode.col, 0);
    grow(decode.col, 13);
    build_slots(hero);
    build_none(hero);
    build_experts(hero);
    build_limits(page);
    build_toast(page);
    llm_view_update(NULL);
}
