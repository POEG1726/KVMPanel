/*
 * ai_quota.c
 * Created on Nov 24, 2026
 * Author: @POEG1726
 */

#include "ai_quota.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <wchar.h>

enum {
    JSON_LIMIT = 65536,
    QUOTA_PATH = 1024,
    CODEX_DEADLINE_MS = 4000,
    CODEX_REFRESH_MS = 180000,
    CODEX_RETRY_MS = 30000,
    STALE_SECONDS = 900,
};

typedef struct {
    char label[24];
    double used;
    int64_t reset_at, observed_at;
    BOOL has_used;
} Window;

typedef struct {
    HANDLE pipe;
    char bytes[JSON_LIMIT + 1];
    unsigned used;
} ResponseReader;

static const char *const claude_keys[] = {"five_hour", "seven_day"};
static const char *const claude_labels[] = {"5 h", "7 d"};
static HANDLE worker, refresh_event, stop_event;
static SRWLOCK quota_lock = SRWLOCK_INIT;
static Window codex_windows[2] = {{.label = "Primary"}, {0}};
static Window claude_windows[2] = {{.label = "5 h"}, {.label = "7 d"}};

static int64_t unix_time(void)
{
    return (int64_t)time(NULL);
}

static int64_t timestamp(const cJSON *value)
{
    const double n = cJSON_GetNumberValue(value);
    return isfinite(n) && n > 0 && n <= 9999999999.0 && n == floor(n) ? (int64_t)n : 0;
}

static Window get_window(const cJSON *value, const char *used_key, const char *reset_key, int64_t now)
{
    const cJSON *used = cJSON_GetObjectItemCaseSensitive(value, used_key);
    const double percent = cJSON_GetNumberValue(used);
    Window result = {
        .used = percent,
        .reset_at = timestamp(cJSON_GetObjectItemCaseSensitive(value, reset_key)),
        .has_used = cJSON_IsNumber(used) && isfinite(percent) && percent >= 0 && percent <= 100,
    };
    if (result.has_used || result.reset_at)
        result.observed_at = now;
    return result;
}

static BOOL add_number_or_null(cJSON *item, const char *name, BOOL available, double value)
{
    return available ? cJSON_AddNumberToObject(item, name, value) != NULL :
                       cJSON_AddNullToObject(item, name) != NULL;
}

static BOOL add_readings(cJSON *item, const Window *window)
{
    return add_number_or_null(item, "used_percent", window->has_used, window->used) &&
           add_number_or_null(item, "reset_at", window->reset_at > 0, (double)window->reset_at) &&
           add_number_or_null(item, "observed_at", window->observed_at > 0, (double)window->observed_at);
}

/** @brief Read a bounded object from a file or standard input and require complete JSON. */
static cJSON *read_document(HANDLE input)
{
    char bytes[JSON_LIMIT + 1];
    DWORD total = 0, length;
    while (total < JSON_LIMIT) {
        if (!ReadFile(input, bytes + total, JSON_LIMIT - total, &length, NULL)) {
            const DWORD error = GetLastError();
            if (error != ERROR_BROKEN_PIPE && error != ERROR_HANDLE_EOF)
                return NULL;
            break;
        }
        if (!length)
            break;
        total += length;
    }
    if (!total || total == JSON_LIMIT || memchr(bytes, '\0', total))
        return NULL;
    bytes[total] = '\0';
    return cJSON_ParseWithLengthOpts(bytes, (size_t)total + 1, NULL, TRUE);
}

static BOOL local_app_data(wchar_t path[QUOTA_PATH])
{
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", path, QUOTA_PATH);
    return length > 0 && length < QUOTA_PATH;
}

static BOOL cache_paths(wchar_t directory[QUOTA_PATH], wchar_t path[QUOTA_PATH])
{
    wchar_t base[QUOTA_PATH];
    return local_app_data(base) &&
           swprintf_s(directory, QUOTA_PATH, L"%ls\\KVMPanel", base) > 0 &&
           swprintf_s(path, QUOTA_PATH, L"%ls\\claude-quota.json", directory) > 0;
}

static BOOL read_claude(Window windows[2])
{
    wchar_t directory[QUOTA_PATH], path[QUOTA_PATH];
    if (!cache_paths(directory, path))
        return FALSE;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return FALSE;
    cJSON *document = read_document(file);
    CloseHandle(file);
    if (!cJSON_IsObject(document)) {
        cJSON_Delete(document);
        return FALSE;
    }
    for (unsigned i = 0; i < _countof(claude_keys); ++i) {
        const cJSON *item = cJSON_GetObjectItemCaseSensitive(document, claude_keys[i]);
        const int64_t observed = timestamp(cJSON_GetObjectItemCaseSensitive(item, "observed_at"));
        windows[i] = get_window(item, "used_percent", "reset_at", observed);
        strcpy_s(windows[i].label, sizeof(windows[i].label), claude_labels[i]);
    }
    cJSON_Delete(document);
    return TRUE;
}

/** @brief Atomically replace only the quota cache so readers never see partial samples. */
static BOOL write_claude(const Window windows[2])
{
    wchar_t directory[QUOTA_PATH], path[QUOTA_PATH], temporary[MAX_PATH];
    if (!cache_paths(directory, path) ||
        (!CreateDirectoryW(directory, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) ||
        !GetTempFileNameW(directory, L"KQP", 0, temporary))
        return FALSE;

    BOOL written = FALSE;
    cJSON *document = cJSON_CreateObject();
    if (document) {
        BOOL ready = TRUE;
        for (unsigned i = 0; i < _countof(claude_keys); ++i) {
            cJSON *item = cJSON_AddObjectToObject(document, claude_keys[i]);
            if (!item || !add_readings(item, &windows[i])) {
                ready = FALSE;
                break;
            }
        }
        char *json = ready ? cJSON_PrintUnformatted(document) : NULL;
        if (json) {
            HANDLE file = CreateFileW(temporary, GENERIC_WRITE, 0, NULL, TRUNCATE_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL, NULL);
            if (file != INVALID_HANDLE_VALUE) {
                const DWORD bytes = (DWORD)strlen(json);
                DWORD actual;
                written = WriteFile(file, json, bytes, &actual, NULL) && actual == bytes;
                CloseHandle(file);
            }
            cJSON_free(json);
        }
        cJSON_Delete(document);
    }
    if (written)
        written = MoveFileExW(temporary, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!written)
        DeleteFileW(temporary);
    return written;
}

int ai_quota_statusline(void)
{
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    if (!input || input == INVALID_HANDLE_VALUE)
        return 1;
    cJSON *document = read_document(input);
    if (!cJSON_IsObject(document)) {
        cJSON_Delete(document);
        return 1;
    }
    const cJSON *limits = cJSON_GetObjectItemCaseSensitive(document, "rate_limits");
    const int64_t now = unix_time();
    Window windows[2] = {0};
    read_claude(windows);
    BOOL updated = FALSE;
    for (unsigned i = 0; i < _countof(claude_keys); ++i) {
        Window sample = get_window(cJSON_GetObjectItemCaseSensitive(limits, claude_keys[i]),
                                   "used_percentage", "resets_at", now);
        if (sample.observed_at > 0 && (!sample.reset_at || sample.reset_at > now)) {
            windows[i] = sample;
            updated = TRUE;
        }
    }
    cJSON_Delete(document);
    return !updated || write_claude(windows) ? 0 : 1;
}

static BOOL absolute_drive_path(const wchar_t *path)
{
    return path[0] && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
}

static BOOL executable_exists(const wchar_t *path)
{
    if (!absolute_drive_path(path))
        return FALSE;
    const DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

/** @brief Locate the native executable from trusted, absolute PATH entries or the desktop install. */
static BOOL codex_executable(wchar_t path[QUOTA_PATH], const wchar_t *local)
{
    const DWORD override = GetEnvironmentVariableW(L"KVMPANEL_CODEX_EXE", path, QUOTA_PATH);
    if (override)
        return override < QUOTA_PATH && executable_exists(path);
    wchar_t directories[32768];
    const DWORD length = GetEnvironmentVariableW(L"PATH", directories, _countof(directories));
    if (length && length < _countof(directories)) {
        wchar_t *context;
        for (wchar_t *part = wcstok_s(directories, L";", &context); part;
             part = wcstok_s(NULL, L";", &context)) {
            const size_t chars = wcslen(part);
            if (part[0] == L'"' && chars > 2 && part[chars - 1] == L'"') {
                part[chars - 1] = L'\0';
                ++part;
            }
            if (absolute_drive_path(part) && wcslen(part) < QUOTA_PATH - 12 &&
                swprintf_s(path, QUOTA_PATH, L"%ls\\codex.exe", part) > 0 &&
                executable_exists(path))
                return TRUE;
        }
    }
    return swprintf_s(path, QUOTA_PATH, L"%ls\\Programs\\OpenAI\\Codex\\bin\\codex.exe", local) > 0 &&
           executable_exists(path);
}

/** @brief Give the child only the three intended standard handles. */
static HANDLE launch_codex(const wchar_t *path, const wchar_t *working_directory,
                           HANDLE input, HANDLE output, HANDLE error)
{
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
    LPPROC_THREAD_ATTRIBUTE_LIST attributes = HeapAlloc(GetProcessHeap(), 0, bytes);
    if (!attributes)
        return NULL;
    HANDLE child = NULL;
    if (InitializeProcThreadAttributeList(attributes, 1, 0, &bytes)) {
        HANDLE handles[] = {input, output, error};
        if (UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                      handles, sizeof(handles), NULL, NULL)) {
            STARTUPINFOEXW startup = {
                .StartupInfo = {
                    .cb = sizeof(startup),
                    .dwFlags = STARTF_USESTDHANDLES,
                    .hStdInput = input,
                    .hStdOutput = output,
                    .hStdError = error,
                },
                .lpAttributeList = attributes,
            };
            PROCESS_INFORMATION process;
            wchar_t args[] = L"codex.exe app-server --listen stdio://";
            if (CreateProcessW(path, args, NULL, NULL, TRUE,
                               CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
                               NULL, working_directory, &startup.StartupInfo, &process)) {
                CloseHandle(process.hThread);
                child = process.hProcess;
            }
        }
        DeleteProcThreadAttributeList(attributes);
    }
    HeapFree(GetProcessHeap(), 0, attributes);
    return child;
}

static BOOL send_rpc(HANDLE pipe, const char *json)
{
    const DWORD size = (DWORD)strlen(json);
    DWORD written;
    return WriteFile(pipe, json, size, &written, NULL) && written == size;
}

/** @brief Consume newline-delimited JSON-RPC until the matching response or timeout. */
static cJSON *wait_rpc(ResponseReader *reader, int id, ULONGLONG deadline)
{
    while (GetTickCount64() < deadline && WaitForSingleObject(stop_event, 0) == WAIT_TIMEOUT) {
        char *newline = memchr(reader->bytes, '\n', reader->used);
        if (newline) {
            const unsigned line = (unsigned)(newline - reader->bytes);
            *newline = '\0';
            cJSON *result = memchr(reader->bytes, '\0', line) ? NULL :
                cJSON_ParseWithLengthOpts(reader->bytes, (size_t)line + 1, NULL, TRUE);
            reader->used -= line + 1;
            memmove(reader->bytes, newline + 1, reader->used);
            const cJSON *message_id = cJSON_GetObjectItemCaseSensitive(result, "id");
            if (cJSON_IsNumber(message_id) && message_id->valuedouble == (double)id)
                return result;
            cJSON_Delete(result);
            continue;
        }
        DWORD available;
        if (reader->used == JSON_LIMIT ||
            !PeekNamedPipe(reader->pipe, NULL, 0, NULL, &available, NULL))
            break;
        if (!available) {
            if (WaitForSingleObject(stop_event, 20) != WAIT_TIMEOUT)
                break;
            continue;
        }
        const DWORD room = JSON_LIMIT - reader->used;
        DWORD amount;
        if (!ReadFile(reader->pipe, reader->bytes + reader->used, min(available, room), &amount, NULL) ||
            !amount)
            break;
        reader->used += amount;
    }
    return NULL;
}

static void codex_window_label(Window *window, const cJSON *value, const char *fallback)
{
    const double minutes = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(value, "windowDurationMins"));
    if (!isfinite(minutes) || minutes <= 0 || minutes > 525600 || minutes != floor(minutes)) {
        strcpy_s(window->label, sizeof(window->label), fallback);
        return;
    }
    const unsigned duration = (unsigned)minutes;
    if (!(duration % 1440))
        sprintf_s(window->label, sizeof(window->label), "%u d", duration / 1440);
    else if (!(duration % 60))
        sprintf_s(window->label, sizeof(window->label), "%u h", duration / 60);
    else
        sprintf_s(window->label, sizeof(window->label), "%u min", duration);
}

static BOOL read_codex_windows(const cJSON *response, Window windows[2])
{
    const cJSON *result = cJSON_GetObjectItemCaseSensitive(response, "result");
    const cJSON *buckets = cJSON_GetObjectItemCaseSensitive(result, "rateLimitsByLimitId");
    const cJSON *limits = cJSON_GetObjectItemCaseSensitive(buckets, "codex");
    if (!cJSON_IsObject(limits))
        limits = cJSON_GetObjectItemCaseSensitive(result, "rateLimits");
    if (!cJSON_IsObject(limits))
        return FALSE;

    const cJSON *primary = cJSON_GetObjectItemCaseSensitive(limits, "primary");
    const cJSON *secondary = cJSON_GetObjectItemCaseSensitive(limits, "secondary");
    const int64_t now = unix_time();
    windows[0] = get_window(primary, "usedPercent", "resetsAt", now);
    codex_window_label(&windows[0], primary, "Primary");
    windows[1] = get_window(secondary, "usedPercent", "resetsAt", now);
    if (cJSON_IsObject(secondary))
        codex_window_label(&windows[1], secondary, "Secondary");
    return windows[0].observed_at > 0 || windows[1].observed_at > 0;
}

/** @brief Query the documented read-only quota RPC over a bounded private stdio connection. */
static BOOL query_codex(Window windows[2])
{
    wchar_t local[QUOTA_PATH], path[QUOTA_PATH];
    if (!local_app_data(local) || !codex_executable(path, local))
        return FALSE;

    HANDLE child_input = NULL, to_child = NULL, child_output = NULL, from_child = NULL;
    HANDLE child_error = INVALID_HANDLE_VALUE, child = NULL;
    SECURITY_ATTRIBUTES security = {.nLength = sizeof(security), .bInheritHandle = TRUE};
    BOOL success = FALSE;
    if (!CreatePipe(&child_input, &to_child, &security, 0) ||
        !CreatePipe(&from_child, &child_output, &security, 0) ||
        !SetHandleInformation(to_child, HANDLE_FLAG_INHERIT, 0) ||
        !SetHandleInformation(from_child, HANDLE_FLAG_INHERIT, 0))
        goto done;
    child_error = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (child_error == INVALID_HANDLE_VALUE)
        goto done;
    child = launch_codex(path, local, child_input, child_output, child_error);
    CloseHandle(child_input);
    CloseHandle(child_output);
    child_input = child_output = NULL;
    if (!child)
        goto done;

    ResponseReader reader;
    reader.pipe = from_child;
    reader.used = 0;
    const ULONGLONG deadline = GetTickCount64() + CODEX_DEADLINE_MS;
    if (!send_rpc(to_child, "{\"id\":1,\"method\":\"initialize\",\"params\":{\"clientInfo\":"
                            "{\"name\":\"kvmpanel\",\"title\":\"KVMPanel\",\"version\":\"1.0\"}}}\n"))
        goto done;
    cJSON *reply = wait_rpc(&reader, 1, deadline);
    const BOOL initialized = cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(reply, "result"));
    cJSON_Delete(reply);
    if (!initialized ||
        !send_rpc(to_child, "{\"method\":\"initialized\",\"params\":{}}\n") ||
        !send_rpc(to_child, "{\"id\":2,\"method\":\"account/rateLimits/read\"}\n"))
        goto done;
    reply = wait_rpc(&reader, 2, deadline);
    success = read_codex_windows(reply, windows);
    cJSON_Delete(reply);

done:
    if (child_input)
        CloseHandle(child_input);
    if (to_child)
        CloseHandle(to_child);
    if (child_output)
        CloseHandle(child_output);
    if (from_child)
        CloseHandle(from_child);
    if (child_error != INVALID_HANDLE_VALUE)
        CloseHandle(child_error);
    if (child) {
        if (WaitForSingleObject(child, 250) == WAIT_TIMEOUT) {
            TerminateProcess(child, 1);
            WaitForSingleObject(child, 250);
        }
        CloseHandle(child);
    }
    return success;
}

static DWORD WINAPI provider_worker(void *unused)
{
    (void)unused;
    ULONGLONG next_codex = 0;
    HANDLE events[] = {stop_event, refresh_event};
    while (WaitForMultipleObjects(_countof(events), events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
        Window claude[2];
        if (read_claude(claude)) {
            AcquireSRWLockExclusive(&quota_lock);
            memcpy(claude_windows, claude, sizeof(claude_windows));
            ReleaseSRWLockExclusive(&quota_lock);
        }
        if (GetTickCount64() >= next_codex) {
            Window codex[2] = {0};
            const BOOL ok = query_codex(codex);
            next_codex = GetTickCount64() + (ok ? CODEX_REFRESH_MS : CODEX_RETRY_MS);
            if (ok) {
                AcquireSRWLockExclusive(&quota_lock);
                if (!codex[1].label[0])
                    strcpy_s(codex[1].label, sizeof(codex[1].label), codex_windows[1].label);
                memcpy(codex_windows, codex, sizeof(codex_windows));
                ReleaseSRWLockExclusive(&quota_lock);
            }
        }
    }
    return 0;
}

BOOL ai_quota_start(void)
{
    if (worker)
        return TRUE;
    refresh_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (refresh_event && stop_event)
        worker = CreateThread(NULL, 0, provider_worker, NULL, 0, NULL);
    if (!worker)
        ai_quota_stop();
    return worker != NULL;
}

void ai_quota_stop(void)
{
    if (worker) {
        SetEvent(stop_event);
        WaitForSingleObject(worker, INFINITE);
        CloseHandle(worker);
        worker = NULL;
    }
    if (refresh_event) {
        CloseHandle(refresh_event);
        refresh_event = NULL;
    }
    if (stop_event) {
        CloseHandle(stop_event);
        stop_event = NULL;
    }
}

static BOOL append_window(cJSON *array, const char *provider, Window window, int64_t now)
{
    if (!window.label[0])
        return TRUE;
    if (!window.observed_at || now - window.observed_at > STALE_SECONDS ||
        window.observed_at > now + 60 || (window.reset_at > 0 && window.reset_at <= now)) {
        window.has_used = FALSE;
        window.reset_at = 0;
    }
    cJSON *item = cJSON_CreateObject();
    if (!item || !cJSON_AddStringToObject(item, "provider", provider) ||
        !cJSON_AddStringToObject(item, "label", window.label) || !add_readings(item, &window) ||
        !cJSON_AddItemToArray(array, item)) {
        cJSON_Delete(item);
        return FALSE;
    }
    return TRUE;
}

cJSON *ai_quota_snapshot(void)
{
    if (refresh_event)
        SetEvent(refresh_event);
    Window codex[2], claude[2];
    AcquireSRWLockShared(&quota_lock);
    memcpy(codex, codex_windows, sizeof(codex));
    memcpy(claude, claude_windows, sizeof(claude));
    ReleaseSRWLockShared(&quota_lock);

    cJSON *array = cJSON_CreateArray();
    if (!array)
        return NULL;
    const int64_t now = unix_time();
    for (unsigned i = 0; i < _countof(codex); ++i) {
        if (!append_window(array, "codex", codex[i], now)) {
            cJSON_Delete(array);
            return NULL;
        }
    }
    for (unsigned i = 0; i < _countof(claude); ++i) {
        if (!append_window(array, "claude", claude[i], now)) {
            cJSON_Delete(array);
            return NULL;
        }
    }
    return array;
}
