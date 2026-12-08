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

enum { POLL_MS = 1000, HTTP_TIMEOUT_MS = 800, BODY_LIMIT = 512 * 1024, MIN_READ = 512, NAME_LIMIT = 128 };

static HANDLE worker, stop_event;
static SRWLOCK llm_lock = SRWLOCK_INIT;
static cJSON *latest;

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

cJSON *local_llm_build(const cJSON *health, const cJSON *metrics)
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
              add_count(card, "context_max", loaded ? context_max : NAN);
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

/** GET one path and parse it; NULL on any failure. */
static cJSON *fetch(HINTERNET session, const URL_COMPONENTS *url, const wchar_t *host, const wchar_t *path)
{
    cJSON *document = NULL;
    char *body = NULL;
    HINTERNET connection = WinHttpConnect(session, host, url->nPort, 0);
    HINTERNET request = connection ? WinHttpOpenRequest(connection, L"GET", path, NULL, WINHTTP_NO_REFERER,
                                                        WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                        url->nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                                   : NULL;
    DWORD status = 0, size = sizeof(status), used = 0;
    if (!request || !WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, NULL) ||
        !WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                             &status, &size, WINHTTP_NO_HEADER_INDEX) ||
        status != 200 || !(body = malloc(BODY_LIMIT + 1)))
        goto done;
    for (;;) {
        DWORD got = 0;
        if (!WinHttpReadData(request, body + used, BODY_LIMIT - used, &got))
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
    if (request)
        WinHttpCloseHandle(request);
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

static DWORD WINAPI poll_worker(void *unused)
{
    (void)unused;
    wchar_t address[512] = L"http://127.0.0.1:8080", host[256] = L"", base[256] = L"";
    const DWORD custom = GetEnvironmentVariableW(L"KVMPANEL_LLM_URL", address, _countof(address));
    if (custom == 0 || custom >= _countof(address))
        wcscpy_s(address, _countof(address), L"http://127.0.0.1:8080");
    URL_COMPONENTS url = {.dwStructSize = sizeof(url), .lpszHostName = host, .dwHostNameLength = _countof(host),
                          .lpszUrlPath = base, .dwUrlPathLength = _countof(base)};
    HINTERNET session = WinHttpOpen(L"KVMPanelTelemetry", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    const BOOL usable = session && WinHttpCrackUrl(address, 0, 0, &url) &&
                        WinHttpSetTimeouts(session, HTTP_TIMEOUT_MS, HTTP_TIMEOUT_MS, HTTP_TIMEOUT_MS, HTTP_TIMEOUT_MS);
    size_t len = wcslen(base);
    while (len && base[len - 1] == L'/')
        base[--len] = L'\0';
    wchar_t health_path[300], metrics_path[300];
    swprintf_s(health_path, _countof(health_path), L"%s/health", base);
    swprintf_s(metrics_path, _countof(metrics_path), L"%s/metrics", base);
    do {
        cJSON *health = usable ? fetch(session, &url, host, health_path) : NULL;
        cJSON *metrics = health && cJSON_IsTrue(item(health, "loaded")) ? fetch(session, &url, host, metrics_path) : NULL;
        publish(local_llm_build(health, metrics));
        cJSON_Delete(health);
        cJSON_Delete(metrics);
    } while (WaitForSingleObject(stop_event, POLL_MS) == WAIT_TIMEOUT);
    if (session)
        WinHttpCloseHandle(session);
    return 0;
}

BOOL local_llm_start(void)
{
    if (worker)
        return TRUE;
    stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (stop_event)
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
