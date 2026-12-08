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

cJSON *local_llm_build(const cJSON *health, const cJSON *metrics, BOOL can_start)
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
              cJSON_AddBoolToObject(card, "can_start", can_start);
    cJSON *history = ok ? cJSON_AddArrayToObject(card, "decode_history") : NULL;
    const cJSON *samples = loaded ? item(item(metrics, "history"), "tok_s") : NULL;
    const int count = cJSON_GetArraySize(samples);
    for (int i = count > LOCAL_LLM_HISTORY ? count - LOCAL_LLM_HISTORY : 0; ok && history && i < count; ++i) {
        const double sample = cJSON_GetNumberValue(cJSON_GetArrayItem(samples, i));
        ok = cJSON_AddItemToArray(history, cJSON_CreateNumber(
                 isfinite(sample) && sample > 0 ? round(sample * 10) / 10 : 0));
    }
    if (!ok || !history) {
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
static DWORD WINAPI load_worker(void *unused)
{
    (void)unused;
    Target target;
    HINTERNET session = open_session(LOAD_TIMEOUT_MS);
    wchar_t path[300];
    if (session && parse_target(&target)) {
        swprintf_s(path, _countof(path), L"%s/v1/load", target.base);
        cJSON_Delete(request(session, &target.url, target.host, L"POST", path, "{}"));
    }
    if (session)
        WinHttpCloseHandle(session);
    InterlockedExchange(&load_running, 0);
    return 0;
}

static BOOL start_command(wchar_t command[COMMAND_LIMIT])
{
    const DWORD len = GetEnvironmentVariableW(L"KVMPANEL_LLM_START", command, COMMAND_LIMIT);
    return len > 0 && len < COMMAND_LIMIT;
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

/** Act on a queued request, but only in the state it was meant for. */
static void run_request(const char *state, ULONGLONG *last_start)
{
    char action[sizeof(requested)];
    AcquireSRWLockExclusive(&llm_lock);
    strcpy_s(action, sizeof(action), requested);
    requested[0] = '\0';
    ReleaseSRWLockExclusive(&llm_lock);
    const ULONGLONG now = GetTickCount64();
    if (!strcmp(action, "start") && !strcmp(state, "offline") && (!*last_start || now - *last_start >= START_GUARD_MS)) {
        *last_start = now;
        launch_start();
    } else if (!strcmp(action, "load") && !strcmp(state, "unloaded") &&
               InterlockedCompareExchange(&load_running, 1, 0) == 0) {
        HANDLE thread = CreateThread(NULL, 0, load_worker, NULL, 0, NULL);
        if (thread)
            CloseHandle(thread);
        else
            InterlockedExchange(&load_running, 0);
    }
}

static DWORD WINAPI poll_worker(void *unused)
{
    (void)unused;
    Target target;
    HINTERNET session = open_session(HTTP_TIMEOUT_MS);
    const BOOL usable = session && parse_target(&target);
    wchar_t health_path[300], metrics_path[300], command[COMMAND_LIMIT];
    swprintf_s(health_path, _countof(health_path), L"%s/health", usable ? target.base : L"");
    swprintf_s(metrics_path, _countof(metrics_path), L"%s/metrics", usable ? target.base : L"");
    ULONGLONG last_start = 0;
    HANDLE events[] = {stop_event, wake_event};
    do {
        cJSON *health = usable ? request(session, &target.url, target.host, L"GET", health_path, NULL) : NULL;
        cJSON *metrics = health && cJSON_IsTrue(item(health, "loaded"))
                             ? request(session, &target.url, target.host, L"GET", metrics_path, NULL)
                             : NULL;
        cJSON *card = local_llm_build(health, metrics, start_command(command));
        const char *state = cJSON_GetStringValue(item(card, "state"));
        run_request(state ? state : "", &last_start);
        publish(card);
        cJSON_Delete(health);
        cJSON_Delete(metrics);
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
