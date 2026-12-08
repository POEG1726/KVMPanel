/*
 * local_llm.c
 * Created on Dec 08, 2026
 * Author: @POEG1726
 */

#include "local_llm.h"
#include <winhttp.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    POLL_MS = 1000, HTTP_TIMEOUT_MS = 800, BODY_LIMIT = 512 * 1024, MIN_READ = 512, NAME_LIMIT = 128,
    START_GUARD_MS = 30000, LOAD_TIMEOUT_MS = 900000, ADDRESS_LIMIT = 512, COMMAND_LIMIT = 2048,
};

static HANDLE worker, stop_event, wake_event;
static SRWLOCK llm_lock = SRWLOCK_INIT;
static cJSON *latest;
static char requested[8];          /* guarded by llm_lock */
static char model_ids[LOCAL_LLM_MODELS][LOCAL_LLM_NAME]; /* guarded by llm_lock */
static int model_count;                                  /* guarded by llm_lock */
static volatile LONG load_running; /* one /v1/load at a time */
static wchar_t address[ADDRESS_LIMIT];

static const cJSON *item(const cJSON *object, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(object, key);
}

/** Return a finite non-negative number or NAN. */
static double number(const cJSON *object, const char *key)
{
    const cJSON *value = item(object, key);
    const double n = cJSON_IsNumber(value) ? value->valuedouble : NAN;
    return isfinite(n) && n >= 0 ? n : NAN;
}

static BOOL add_rate(cJSON *card, const char *key, double value)
{
    return isfinite(value) ? cJSON_AddNumberToObject(card, key, round(value * 10) / 10) != NULL
                           : cJSON_AddNullToObject(card, key) != NULL;
}

static BOOL add_count(cJSON *card, const char *key, double value)
{
    return isfinite(value) && value < 9007199254740992.0
               ? cJSON_AddNumberToObject(card, key, floor(value)) != NULL
               : cJSON_AddNullToObject(card, key) != NULL;
}

/** Keep Basalt's state names short and lowercase; anything odd becomes "idle". */
static void state_name(char out[25], const char *state)
{
    size_t len = 0;
    for (; state && state[len] && len < 24; ++len) {
        const char c = state[len];
        if (!((c >= 'a' && c <= 'z') || c == '_'))
            break;
        out[len] = c;
    }
    out[len] = '\0';
    if (!len || (state && state[len]))
        strcpy_s(out, 25, "idle");
}

static BOOL model_asleep(const cJSON *metrics)
{
    const cJSON *model;
    cJSON_ArrayForEach(model, item(metrics, "models")) {
        const char *status = cJSON_GetStringValue(item(item(model, "status"), "value"));
        if (status && strcmp(status, "loaded") == 0 && !cJSON_IsTrue(item(model, "asleep")))
            return FALSE;
    }
    cJSON_ArrayForEach(model, item(metrics, "models")) {
        if (cJSON_IsTrue(item(model, "asleep")))
            return TRUE;
    }
    return FALSE;
}

/** Rate of the newest request that read enough new prompt tokens, as Basalt's own page shows it. */
static double last_prefill(const cJSON *requests)
{
    const cJSON *request;
    cJSON_ArrayForEach(request, requests) {
        const double prompt = number(request, "prompt_tokens"), ms = number(request, "prompt_ms");
        double reused = number(request, "reused");
        if (!isfinite(reused))
            reused = 0;
        if (isfinite(prompt) && isfinite(ms) && ms > 0 && prompt - reused >= MIN_READ)
            return (prompt - reused) / (ms / 1000);
    }
    return NAN;
}

static double last_decode(const cJSON *requests)
{
    const cJSON *request;
    cJSON_ArrayForEach(request, requests) {
        const double rate = number(request, "decode_tok_s");
        if (isfinite(rate))
            return rate;
    }
    return NAN;
}

/** Copy the newest LOCAL_LLM_HISTORY samples of one Basalt history series, 0 for gaps. */
static BOOL add_history(cJSON *card, const char *key, const cJSON *samples)
{
    cJSON *history = cJSON_AddArrayToObject(card, key);
    const int count = cJSON_GetArraySize(samples);
    for (int i = count > LOCAL_LLM_HISTORY ? count - LOCAL_LLM_HISTORY : 0; history && i < count; ++i) {
        const double sample = cJSON_GetNumberValue(cJSON_GetArrayItem(samples, i));
        if (!cJSON_AddItemToArray(history, cJSON_CreateNumber(isfinite(sample) && sample > 0 ? round(sample * 10) / 10 : 0)))
            return FALSE;
    }
    return history != NULL;
}

/** Printable ASCII only, at most limit (<= 128) characters; NULL when nothing is left. */
static BOOL add_text(cJSON *card, const char *key, const char *value, size_t limit)
{
    char out[129];
    size_t len = 0;
    for (; value && value[len] && len < limit && len < sizeof(out) - 1; ++len)
        out[len] = value[len] >= 0x20 && value[len] < 0x7f ? value[len] : ' ';
    out[len] = '\0';
    return len ? cJSON_AddStringToObject(card, key, out) != NULL : cJSON_AddNullToObject(card, key) != NULL;
}

/**
 * Where the last request's expert lookups were served, and the sampled expert map as two digit strings:
 * cells[i] = tier (0 VRAM, 1 peer card, 2 CPU RAM, 3 SSD) plus 4 when looked up off the GPU in the last
 * second; heat[i] = brightness 0-9 from recent lookups, Basalt's 0.3 + 0.7 * (1 - exp(-v / 8)).
 */
static BOOL add_experts(cJSON *card, const cJSON *metrics, const cJSON *last)
{
    const cJSON *engine = item(metrics, "engine"), *map = item(metrics, "experts_map");
    const double held = number(engine, "expert_slots"), total = number(engine, "expert_total");
    if (!isfinite(total) || total <= 0)
        return cJSON_AddNullToObject(card, "experts") != NULL;
    const BOOL spill = cJSON_IsObject(item(engine, "spill"));
    const BOOL resident = !spill && isfinite(held) && held >= total;
    const double peer = number(last, "pcie_share");
    const double hit = resident ? 1 : number(last, "hit_rate");
    double ssd = spill ? number(last, "ssd_share") : 0;
    if (spill && !isfinite(ssd) && isfinite(hit))
        ssd = 0;
    const double other = isfinite(peer) ? peer : 0;
    cJSON *experts = cJSON_AddObjectToObject(card, "experts");
    BOOL ok = experts && add_rate(experts, "vram", isfinite(hit) ? round(hit * (1 - other) * 1000) / 10 : NAN) &&
              add_rate(experts, "peer", isfinite(peer) ? round(peer * 1000) / 10 : NAN) &&
              add_rate(experts, "cpu", isfinite(hit) ? round(fmax(0, (1 - hit) * (1 - other) - (isfinite(ssd) ? ssd : 0)) * 1000) / 10 : NAN) &&
              add_rate(experts, "ssd", spill && isfinite(ssd) ? round(ssd * 1000) / 10 : NAN) &&
              add_count(experts, "held", held) && add_count(experts, "total", total);
    const cJSON *tiers = item(map, "tier"), *recent = item(map, "recent"), *routed = item(map, "routed");
    const int count = min(cJSON_GetArraySize(tiers), LOCAL_LLM_CELLS);
    char cells[LOCAL_LLM_CELLS + 1], heat[LOCAL_LLM_CELLS + 1];
    for (int i = 0; i < count; ++i) {
        const double tier = cJSON_GetNumberValue(cJSON_GetArrayItem(tiers, i));
        const int t = isfinite(tier) && tier >= 0 && tier <= 3 ? (int)tier : 2;
        const double hits = cJSON_GetNumberValue(cJSON_GetArrayItem(routed, i));
        const double v = cJSON_GetNumberValue(cJSON_GetArrayItem(recent, i));
        const double bright = 1 - exp(-(isfinite(v) && v > 0 ? v : 0) / 8);
        cells[i] = (char)('0' + t + (isfinite(hits) && hits > 0 && t >= 2 ? 4 : 0));
        heat[i] = (char)('0' + (int)lround(bright * 9));
    }
    cells[count] = heat[count] = '\0';
    return ok && cJSON_AddStringToObject(experts, "cells", cells) && cJSON_AddStringToObject(experts, "heat", heat);
}

/** A slot's newest request; one the server did not place in a slot ran in slot 0 (Basalt's own rule). */
static const cJSON *slot_last(const cJSON *requests, double id)
{
    const cJSON *request;
    cJSON_ArrayForEach(request, requests) {
        const cJSON *slot = item(request, "slot");
        if (cJSON_IsNumber(slot) ? slot->valuedouble == id : id == 0)
            return request;
    }
    return NULL;
}

/**
 * The first LOCAL_LLM_SLOTS slots: idle / reading / decoding, the decode rate (live while decoding,
 * otherwise the slot's last request) and the context in use.
 */
static BOOL add_slots(cJSON *card, const cJSON *slots, const cJSON *metrics)
{
    cJSON *list = cJSON_AddArrayToObject(card, "slots");
    const cJSON *requests = item(metrics, "requests");
    const cJSON *slot;
    int index = 0;
    cJSON_ArrayForEach(slot, slots) {
        if (!list || index == LOCAL_LLM_SLOTS)
            break;
        const double id = number(slot, "id");
        const BOOL run = cJSON_IsTrue(item(slot, "is_processing"));
        const char *state = cJSON_GetStringValue(item(slot, "state"));
        const BOOL decoding = run && !(state && strcmp(state, "prefill") == 0);
        const double live = decoding ? number(slot, "tok_s") : NAN;
        cJSON *entry = cJSON_CreateObject();
        if (!cJSON_AddItemToArray(list, entry))
            return FALSE;
        if (!add_count(entry, "id", isfinite(id) ? id : index) ||
            !cJSON_AddStringToObject(entry, "state", !run ? "idle" : decoding ? "decoding" : "reading") ||
            !add_rate(entry, "tok_s", isfinite(live) ? live
                                                     : number(slot_last(requests, isfinite(id) ? id : index), "decode_tok_s")) ||
            !cJSON_AddBoolToObject(entry, "tok_s_live", isfinite(live)) ||
            !add_count(entry, "ctx_used", number(slot, "ctx_used")) || !add_count(entry, "n_ctx", number(slot, "n_ctx")))
            return FALSE;
        ++index;
    }
    return list != NULL;
}

cJSON *local_llm_build(const cJSON *health, const cJSON *metrics, const cJSON *slot_list, const LocalLlmHost *host)
{
    cJSON *card = cJSON_CreateObject();
    if (!card)
        return NULL;
    const cJSON *live = item(metrics, "live"), *requests = item(metrics, "requests");
    char state[25] = "offline";
    double percent = NAN;
    if (health) {
        if (cJSON_IsTrue(item(health, "loading"))) {
            strcpy_s(state, sizeof(state), "loading");
            percent = number(health, "percent");
        } else if (!cJSON_IsTrue(item(health, "loaded"))) {
            strcpy_s(state, sizeof(state), "unloaded");
        } else if (model_asleep(metrics)) {
            strcpy_s(state, sizeof(state), "asleep");
        } else {
            state_name(state, cJSON_GetStringValue(item(live, "state")));
        }
    }
    const BOOL loaded = health && strcmp(state, "loading") && strcmp(state, "unloaded") &&
                        strcmp(state, "asleep");
    const BOOL generating = loaded && strcmp(state, "generating") == 0;
    const BOOL reading = loaded && strcmp(state, "reading") == 0;

    char model[NAME_LIMIT + 1] = "";
    const char *name = cJSON_GetStringValue(item(health, "model"));
    if (name)
        strncpy_s(model, sizeof(model), name, _TRUNCATE);

    const double live_decode = generating ? number(live, "tok_s") : NAN;
    const double live_prefill = reading ? number(live, "prefill_tok_s_mean") : NAN;
    const BOOL decode_live = isfinite(live_decode);
    const BOOL prefill_live = isfinite(live_prefill) && live_prefill > 0;
    const double decode = !loaded ? NAN : decode_live ? live_decode : last_decode(requests);
    const double prefill = !loaded ? NAN : prefill_live ? live_prefill : last_prefill(requests);
    const double ttft = loaded ? number(cJSON_GetArrayItem(requests, 0), "ttft_s") : NAN;
    const cJSON *slots = item(live, "slots");
    double context = NAN;
    if (generating || reading) {
        const double generated = number(live, "generated");
        context = number(live, "prompt_tokens") + (isfinite(generated) ? generated : 0);
    }
    double context_max = number(item(metrics, "engine"), "context");
    if (!isfinite(context_max))
        context_max = number(health, "max_context");

    BOOL ok = cJSON_AddStringToObject(card, "state", state) &&
              (*model ? cJSON_AddStringToObject(card, "model", model) != NULL
                      : cJSON_AddNullToObject(card, "model") != NULL) &&
              add_rate(card, "load_percent", isfinite(percent) ? fmin(percent, 100) : NAN) &&
              add_rate(card, "decode_tok_s", decode) &&
              cJSON_AddBoolToObject(card, "decode_live", decode_live) &&
              add_rate(card, "prefill_tok_s", prefill) &&
              cJSON_AddBoolToObject(card, "prefill_live", prefill_live) &&
              add_rate(card, "ttft_s", ttft) &&
              add_count(card, "slots_active", loaded ? number(slots, "active") : NAN) &&
              add_count(card, "slots_total", loaded ? number(slots, "total") : NAN) &&
              add_count(card, "queued", loaded ? number(live, "queued") : NAN) &&
              add_count(card, "context_tokens", context) &&
              add_count(card, "context_max", loaded ? context_max : NAN) &&
              cJSON_AddBoolToObject(card, "can_start", host->can_start) &&
              add_rate(card, "load_s", host->load_s) &&
              add_text(card, "next_model", host->next_model, NAME_LIMIT);
    /* the newest request, for the expert split */
    const cJSON *last = loaded ? cJSON_GetArrayItem(requests, 0) : NULL;
    const cJSON *best = item(item(metrics, "best"), "decode");
    const BOOL one_running = generating && number(item(live, "slots"), "active") == 1;
    ok = ok && add_history(card, "decode_history", loaded ? item(item(metrics, "history"), "tok_s") : NULL) &&
         add_text(card, "phase", one_running ? cJSON_GetStringValue(item(live, "phase")) : NULL, 32) &&
         add_rate(card, "best_decode_tok_s", loaded ? number(best, "tok_s") : NAN) &&
         add_slots(card, loaded ? slot_list : NULL, metrics) &&
         (loaded ? add_experts(card, metrics, last) : cJSON_AddNullToObject(card, "experts") != NULL);
    if (!ok) {
        cJSON_Delete(card);
        return NULL;
    }
    return card;
}

/** Send one request and parse the JSON reply; NULL on any failure. */
static cJSON *request(HINTERNET session, const URL_COMPONENTS *url, const wchar_t *host, const wchar_t *method,
                      const wchar_t *path, const char *payload)
{
    cJSON *document = NULL;
    char *body = NULL;
    HINTERNET connection = WinHttpConnect(session, host, url->nPort, 0);
    HINTERNET call = connection ? WinHttpOpenRequest(connection, method, path, NULL, WINHTTP_NO_REFERER,
                                                        WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                        url->nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                                   : NULL;
    DWORD status = 0, size = sizeof(status), used = 0;
    const DWORD length = payload ? (DWORD)strlen(payload) : 0;
    if (!call ||
        !WinHttpSendRequest(call, payload ? L"Content-Type: application/json" : WINHTTP_NO_ADDITIONAL_HEADERS,
                            payload ? (DWORD)-1L : 0, (void *)payload, length, length, 0) ||
        !WinHttpReceiveResponse(call, NULL) ||
        !WinHttpQueryHeaders(call, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                             &status, &size, WINHTTP_NO_HEADER_INDEX) ||
        status != 200 || !(body = malloc(BODY_LIMIT + 1)))
        goto done;
    for (;;) {
        DWORD got = 0;
        if (!WinHttpReadData(call, body + used, BODY_LIMIT - used, &got))
            goto done;
        if (!got)
            break;
        used += got;
        if (used == BODY_LIMIT)
            goto done;
    }
    body[used] = '\0';
    document = cJSON_ParseWithLength(body, used);
done:
    free(body);
    if (call)
        WinHttpCloseHandle(call);
    if (connection)
        WinHttpCloseHandle(connection);
    return document;
}

static void publish(cJSON *card)
{
    if (!card)
        return;
    AcquireSRWLockExclusive(&llm_lock);
    cJSON_Delete(latest);
    latest = card;
    ReleaseSRWLockExclusive(&llm_lock);
}

typedef struct {
    URL_COMPONENTS url;
    wchar_t host[256], base[256];
} Target;

static BOOL parse_target(Target *t)
{
    *t = (Target){.url = {.dwStructSize = sizeof(t->url), .lpszHostName = t->host, .dwHostNameLength = _countof(t->host),
                          .lpszUrlPath = t->base, .dwUrlPathLength = _countof(t->base)}};
    if (!WinHttpCrackUrl(address, 0, 0, &t->url))
        return FALSE;
    size_t len = wcslen(t->base);
    while (len && t->base[len - 1] == L'/')
        t->base[--len] = L'\0';
    return TRUE;
}

static HINTERNET open_session(DWORD timeout)
{
    HINTERNET session = WinHttpOpen(L"KVMPanelTelemetry", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    if (session && !WinHttpSetTimeouts(session, HTTP_TIMEOUT_MS, HTTP_TIMEOUT_MS, HTTP_TIMEOUT_MS, timeout)) {
        WinHttpCloseHandle(session);
        session = NULL;
    }
    return session;
}

/** POST /v1/load on its own thread: loading can take minutes and must not stall polling. */
static DWORD WINAPI load_worker(void *payload)
{
    Target target;
    HINTERNET session = open_session(LOAD_TIMEOUT_MS);
    wchar_t path[300];
    if (session && parse_target(&target)) {
        swprintf_s(path, _countof(path), L"%s/v1/load", target.base);
        cJSON_Delete(request(session, &target.url, target.host, L"POST", path, payload));
    }
    if (session)
        WinHttpCloseHandle(session);
    free(payload);
    InterlockedExchange(&load_running, 0);
    return 0;
}

/** Load model (Basalt's own choice when empty), one load at a time. */
static void start_load(const char *model)
{
    if (InterlockedCompareExchange(&load_running, 1, 0) != 0)
        return;
    cJSON *body = cJSON_CreateObject();
    if (body && *model)
        cJSON_AddStringToObject(body, "model", model);
    char *payload = body ? cJSON_PrintUnformatted(body) : NULL;
    cJSON_Delete(body);
    HANDLE thread = payload ? CreateThread(NULL, 0, load_worker, payload, 0, NULL) : NULL;
    if (thread) {
        CloseHandle(thread);
    } else {
        free(payload);
        InterlockedExchange(&load_running, 0);
    }
}

static BOOL read_setting(const wchar_t *name, wchar_t *value, DWORD count)
{
    DWORD size = count * sizeof(wchar_t);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\KVMPanel\\Telemetry", name, RRF_RT_REG_SZ, NULL, value, &size) !=
        ERROR_SUCCESS)
        value[0] = L'\0';
    while (*value == L' ')
        memmove(value, value + 1, wcslen(value) * sizeof(wchar_t));
    return value[0] != L'\0';
}

/** The start command saved by the settings window (HKCU\Software\KVMPanel\Telemetry, BasaltStart). */
static BOOL start_command(wchar_t command[COMMAND_LIMIT]) { return read_setting(L"BasaltStart", command, COMMAND_LIMIT); }

/**
 * The default model saved by the settings window (BasaltModel), as UTF-8. Empty when none is saved, or
 * when Basalt lists its models and this one is not among them: then Basalt picks its own.
 */
static void default_model(char model[LOCAL_LLM_NAME])
{
    wchar_t wide[LOCAL_LLM_NAME];
    model[0] = '\0';
    if (!read_setting(L"BasaltModel", wide, _countof(wide)) ||
        !WideCharToMultiByte(CP_UTF8, 0, wide, -1, model, LOCAL_LLM_NAME, NULL, NULL)) {
        model[0] = '\0';
        return;
    }
    BOOL listed = FALSE;
    AcquireSRWLockShared(&llm_lock);
    for (int i = 0; i < model_count && !listed; ++i)
        listed = strcmp(model_ids[i], model) == 0;
    const BOOL known = model_count > 0;
    ReleaseSRWLockShared(&llm_lock);
    if (known && !listed)
        model[0] = '\0';
}

/** Keep the ids from GET /v1/models; an unreachable Basalt keeps the last list. */
static void remember_models(const cJSON *models)
{
    const cJSON *entry;
    int count = 0;
    char ids[LOCAL_LLM_MODELS][LOCAL_LLM_NAME];
    cJSON_ArrayForEach(entry, item(models, "data")) {
        const char *id = cJSON_GetStringValue(item(entry, "id"));
        if (id && *id && count < LOCAL_LLM_MODELS)
            strncpy_s(ids[count++], LOCAL_LLM_NAME, id, _TRUNCATE);
    }
    if (!cJSON_IsArray(item(models, "data")))
        return;
    AcquireSRWLockExclusive(&llm_lock);
    memcpy(model_ids, ids, sizeof(ids[0]) * count);
    model_count = count;
    ReleaseSRWLockExclusive(&llm_lock);
}

int local_llm_models(wchar_t ids[][LOCAL_LLM_NAME], int max)
{
    int count = 0;
    AcquireSRWLockShared(&llm_lock);
    for (int i = 0; i < model_count && count < max; ++i)
        if (MultiByteToWideChar(CP_UTF8, 0, model_ids[i], -1, ids[count], LOCAL_LLM_NAME))
            ++count;
    ReleaseSRWLockShared(&llm_lock);
    return count;
}

/** Launch the configured start command detached and without a console window. */
static void launch_start(void)
{
    wchar_t command[COMMAND_LIMIT];
    STARTUPINFOW startup = {.cb = sizeof(startup)};
    PROCESS_INFORMATION process;
    if (start_command(command) &&
        CreateProcessW(NULL, command, NULL, NULL, FALSE, CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP, NULL, NULL,
                       &startup, &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
}

/** After a start: the default model to bring up once Basalt answers, and until when to keep trying. */
typedef struct {
    char model[LOCAL_LLM_NAME];
    ULONGLONG until;
} Pending;

/** Act on a queued request, but only in the state it was meant for. */
static void run_request(const char *state, ULONGLONG *last_start, Pending *pending)
{
    char action[sizeof(requested)], model[LOCAL_LLM_NAME];
    AcquireSRWLockExclusive(&llm_lock);
    strcpy_s(action, sizeof(action), requested);
    requested[0] = '\0';
    ReleaseSRWLockExclusive(&llm_lock);
    const ULONGLONG now = GetTickCount64();
    if (!strcmp(action, "start") && !strcmp(state, "offline") && (!*last_start || now - *last_start >= START_GUARD_MS)) {
        *last_start = now;
        default_model(pending->model);
        pending->until = now + LOAD_TIMEOUT_MS;
        launch_start();
    } else if (!strcmp(action, "load") && !strcmp(state, "unloaded")) {
        default_model(model);
        start_load(model);
    }
}

/**
 * Basalt loads its first configured model at start. When the default is another one, ask for it once
 * Basalt has settled: after its own load, or at once if it started without loading anything.
 */
static void follow_start(Pending *pending, const cJSON *health)
{
    if (!pending->model[0])
        return;
    const char *shown = cJSON_GetStringValue(item(health, "model"));
    const BOOL same = shown && strcmp(shown, pending->model) == 0;
    if (GetTickCount64() >= pending->until || (health && same && !cJSON_IsFalse(item(health, "loaded")))) {
        pending->model[0] = '\0';
    } else if (health && !cJSON_IsTrue(item(health, "loading"))) {
        start_load(pending->model);
        pending->model[0] = '\0';
    }
}

static DWORD WINAPI poll_worker(void *unused)
{
    (void)unused;
    Target target;
    HINTERNET session = open_session(HTTP_TIMEOUT_MS);
    const BOOL usable = session && parse_target(&target);
    wchar_t health_path[300], metrics_path[300], slots_path[300], models_path[300], command[COMMAND_LIMIT];
    swprintf_s(health_path, _countof(health_path), L"%s/health", usable ? target.base : L"");
    swprintf_s(metrics_path, _countof(metrics_path), L"%s/metrics", usable ? target.base : L"");
    swprintf_s(slots_path, _countof(slots_path), L"%s/slots", usable ? target.base : L"");
    swprintf_s(models_path, _countof(models_path), L"%s/v1/models", usable ? target.base : L"");
    ULONGLONG last_start = 0, loading_since = 0;
    double load_s = NAN;
    Pending pending = {0};
    HANDLE events[] = {stop_event, wake_event};
    do {
        cJSON *health = usable ? request(session, &target.url, target.host, L"GET", health_path, NULL) : NULL;
        cJSON *metrics = health && cJSON_IsTrue(item(health, "loaded"))
                             ? request(session, &target.url, target.host, L"GET", metrics_path, NULL)
                             : NULL;
        cJSON *slots = metrics ? request(session, &target.url, target.host, L"GET", slots_path, NULL) : NULL;
        cJSON *models = health ? request(session, &target.url, target.host, L"GET", models_path, NULL) : NULL;
        remember_models(models);
        /* time a load from the first poll that sees it to the first that sees the model up; 1 s resolution */
        const ULONGLONG now = GetTickCount64();
        if (cJSON_IsTrue(item(health, "loading"))) {
            if (!loading_since) {
                loading_since = now;
                load_s = NAN;
            }
        } else {
            if (loading_since && cJSON_IsTrue(item(health, "loaded")))
                load_s = (double)(now - loading_since) / 1000;
            loading_since = 0;
        }
        char next[LOCAL_LLM_NAME];
        default_model(next);
        const char *own = cJSON_GetStringValue(item(health, "model"));
        const LocalLlmHost host = {.can_start = start_command(command), .load_s = load_s,
                                   .next_model = *next ? next : own};
        cJSON *card = local_llm_build(health, metrics, slots, &host);
        const char *state = cJSON_GetStringValue(item(card, "state"));
        run_request(state ? state : "", &last_start, &pending);
        follow_start(&pending, health);
        publish(card);
        cJSON_Delete(health);
        cJSON_Delete(metrics);
        cJSON_Delete(slots);
        cJSON_Delete(models);
    } while (WaitForMultipleObjects(_countof(events), events, FALSE, POLL_MS) != WAIT_OBJECT_0);
    if (session)
        WinHttpCloseHandle(session);
    return 0;
}

void local_llm_action(const char *action)
{
    if (!action || (strcmp(action, "start") && strcmp(action, "load")))
        return;
    AcquireSRWLockExclusive(&llm_lock);
    strcpy_s(requested, sizeof(requested), action);
    ReleaseSRWLockExclusive(&llm_lock);
    if (wake_event)
        SetEvent(wake_event);
}

BOOL local_llm_start(void)
{
    if (worker)
        return TRUE;
    const DWORD custom = GetEnvironmentVariableW(L"KVMPANEL_LLM_URL", address, _countof(address));
    if (custom == 0 || custom >= _countof(address))
        wcscpy_s(address, _countof(address), L"http://127.0.0.1:8080");
    stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    wake_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (stop_event && wake_event)
        worker = CreateThread(NULL, 0, poll_worker, NULL, 0, NULL);
    if (!worker)
        local_llm_stop();
    return worker != NULL;
}

void local_llm_stop(void)
{
    if (worker) {
        SetEvent(stop_event);
        WaitForSingleObject(worker, INFINITE);
        CloseHandle(worker);
        worker = NULL;
    }
    if (stop_event) {
        CloseHandle(stop_event);
        stop_event = NULL;
    }
    if (wake_event) {
        CloseHandle(wake_event);
        wake_event = NULL;
    }
    AcquireSRWLockExclusive(&llm_lock);
    cJSON_Delete(latest);
    latest = NULL;
    ReleaseSRWLockExclusive(&llm_lock);
}

cJSON *local_llm_snapshot(void)
{
    AcquireSRWLockShared(&llm_lock);
    cJSON *copy = latest ? cJSON_Duplicate(latest, TRUE) : NULL;
    ReleaseSRWLockShared(&llm_lock);
    return copy;
}
