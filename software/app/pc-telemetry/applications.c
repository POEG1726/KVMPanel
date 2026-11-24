/*
 * applications.c
 * Created on Nov 24, 2026
 * Author: @POEG1726
 */

#include "applications.h"
#include <math.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <tlhelp32.h>
#include <wchar.h>

enum {
    APPLICATION_LIMIT = 12,
    PROCESS_LIMIT = 4096,
    GPU_READING_LIMIT = 16384,
    GPU_ENGINE_LIMIT = 256,
    PDH_SIZE_LIMIT = 2 * 1024 * 1024,
    SAMPLE_PERIOD_MS = 1000,
    SAMPLE_EXPIRY_MS = 5000,
};

enum { APP_CPU, APP_MEMORY, APP_IO, APP_GPU, APP_FIELDS };

typedef struct {
    DWORD pid;
    uint64_t birth, cpu, read, written;
    BOOL has_cpu, has_io;
} ProcessCounters;

typedef struct {
    wchar_t path[MAX_PATH];
    wchar_t name[33];
    DWORD pid;
    double cpu, memory, io;
} ProcessRow;

typedef struct {
    char name[49];
    double readings[APP_FIELDS];
} Application;

typedef struct {
    Application rows[APPLICATION_LIMIT];
    size_t count;
    ULONGLONG sampled_at;
} ApplicationList;

/* SDK 22621 omits EX2. Its documented layout extends EX with these two fields. */
typedef struct {
    PROCESS_MEMORY_COUNTERS_EX base;
    SIZE_T private_resident;
    ULONG64 shared_commit;
} PrivateWorkingSetCounters;

typedef struct {
    DWORD pid;
    const wchar_t *engine;
    size_t engine_length;
    double usage;
} GpuReading;

typedef struct {
    PDH_HQUERY query;
    PDH_HCOUNTER counter;
    PDH_FMT_COUNTERVALUE_ITEM_W *buffer;
    DWORD capacity;
    GpuReading readings[GPU_READING_LIMIT];
    size_t count;
} GpuCounters;

typedef struct {
    ProcessCounters previous[PROCESS_LIMIT], current[PROCESS_LIMIT];
    ProcessRow processes[PROCESS_LIMIT];
    Application groups[PROCESS_LIMIT];
    size_t previous_count;
    ULONGLONG sample_at;
    GpuCounters gpu;
} Sampler;

static SRWLOCK sample_lock = SRWLOCK_INIT;
static HANDLE worker, refresh_event, stop_event;
static ApplicationList latest;

static uint64_t ticks(FILETIME time)
{
    return ((uint64_t)time.dwHighDateTime << 32) | time.dwLowDateTime;
}

static int compare_pid(DWORD a, DWORD b)
{
    return a < b ? -1 : a > b;
}

static int compare_counters(const void *a, const void *b)
{
    return compare_pid(((const ProcessCounters *)a)->pid, ((const ProcessCounters *)b)->pid);
}

static int compare_gpu(const void *a, const void *b)
{
    return compare_pid(((const GpuReading *)a)->pid, ((const GpuReading *)b)->pid);
}

static int compare_apps(const void *a, const void *b)
{
    const ProcessRow *first = a;
    const ProcessRow *second = b;
    const int order = CompareStringOrdinal(first->path, -1, second->path, -1, TRUE);
    /* Paths identify groups. Without a path, keep the PID separate. */
    return order == CSTR_EQUAL && !first->path[0] ? compare_pid(first->pid, second->pid) :
           order ? order - CSTR_EQUAL : compare_pid(first->pid, second->pid);
}

static BOOL counter_valid(const PDH_FMT_COUNTERVALUE *value)
{
    return value->CStatus == PDH_CSTATUS_VALID_DATA || value->CStatus == PDH_CSTATUS_NEW_DATA;
}

static void gpu_open(GpuCounters *gpu)
{
    if (PdhOpenQueryW(NULL, 0, &gpu->query) == ERROR_SUCCESS)
        PdhAddEnglishCounterW(gpu->query, L"\\GPU Engine(*)\\Utilization Percentage",
                              0, &gpu->counter);
}

/** @brief Extract the PID and engine identity from a WDDM counter instance. */
static BOOL parse_engine(const PDH_FMT_COUNTERVALUE_ITEM_W *item, GpuReading *reading)
{
    const wchar_t *name = item->szName;
    if (!name || wcsncmp(name, L"pid_", 4) != 0 || !counter_valid(&item->FmtValue) ||
        !isfinite(item->FmtValue.doubleValue) || item->FmtValue.doubleValue < 0)
        return FALSE;

    wchar_t *engine;
    const unsigned long pid = wcstoul(name + 4, &engine, 10);
    if (!pid || wcsncmp(engine, L"_luid_", 6) != 0)
        return FALSE;
    const wchar_t *type = wcsstr(engine, L"_engtype_");
    if (!type)
        return FALSE;
    *reading = (GpuReading){.pid = (DWORD)pid, .engine = engine, .engine_length = (size_t)(type - engine),
                           .usage = item->FmtValue.doubleValue};
    return TRUE;
}

static void gpu_sample(GpuCounters *gpu)
{
    gpu->count = 0;
    if (!gpu->counter || PdhCollectQueryData(gpu->query) != ERROR_SUCCESS)
        return;

    DWORD bytes = gpu->capacity, count = 0;
    PDH_STATUS status = PdhGetFormattedCounterArrayW(gpu->counter, PDH_FMT_DOUBLE, &bytes, &count,
                                                    gpu->buffer);
    if (status == PDH_MORE_DATA && bytes && bytes <= PDH_SIZE_LIMIT) {
        void *buffer = realloc(gpu->buffer, bytes);
        if (!buffer)
            return;
        gpu->capacity = bytes;
        gpu->buffer = buffer;
        status = PdhGetFormattedCounterArrayW(gpu->counter, PDH_FMT_DOUBLE, &bytes, &count, gpu->buffer);
    }
    if (status != ERROR_SUCCESS || count > GPU_READING_LIMIT)
        return;

    for (DWORD i = 0; i < count; ++i)
        if (parse_engine(&gpu->buffer[i], &gpu->readings[gpu->count]))
            ++gpu->count;
    qsort(gpu->readings, gpu->count, sizeof(gpu->readings[0]), compare_gpu);
}

/** @brief Return the busiest engine after combining application members on the same engine. */
static double group_gpu(const GpuCounters *gpu, const ProcessRow *processes, size_t count)
{
    typedef struct {
        const GpuReading *reading;
        double usage;
    } EngineTotal;
    EngineTotal engines[GPU_ENGINE_LIMIT];
    size_t engine_count = 0;
    double maximum = NAN;
    for (size_t process = 0; process < count; ++process) {
        const DWORD pid = processes[process].pid;
        size_t start = 0, end = gpu->count;
        while (start < end) {
            const size_t at = start + (end - start) / 2;
            if (gpu->readings[at].pid < pid)
                start = at + 1;
            else
                end = at;
        }
        for (size_t i = start; i < gpu->count && gpu->readings[i].pid == pid; ++i) {
            const GpuReading *next = &gpu->readings[i];
            size_t engine = 0;
            for (; engine < engine_count; ++engine) {
                const GpuReading *key = engines[engine].reading;
                if (key->engine_length == next->engine_length &&
                    wmemcmp(key->engine, next->engine, key->engine_length) == 0)
                    break;
            }
            if (engine == engine_count) {
                if (engine_count == _countof(engines))
                    return NAN;
                engines[engine_count++] = (EngineTotal){.reading = next};
            }
            engines[engine].usage += next->usage;
            maximum = fmax(maximum, engines[engine].usage);
        }
    }
    return isfinite(maximum) ? fmin(maximum, 100) : NAN;
}

static void set_name(wchar_t name[33], const wchar_t *executable)
{
    size_t length = wcslen(executable);
    if (length > 4 && CompareStringOrdinal(executable + length - 4, -1, L".exe", -1, TRUE) == CSTR_EQUAL)
        length -= 4;
    if (length > 32)
        length = 32;
    if (length && executable[length - 1] >= 0xd800 && executable[length - 1] <= 0xdbff)
        --length;
    wmemcpy(name, executable, length);
    name[length] = L'\0';
}

static void sample_process(Sampler *sampler, size_t index, const PROCESSENTRY32W *entry,
                           double elapsed, DWORD cpus)
{
    ProcessRow *row = &sampler->processes[index];
    ProcessCounters *sample = &sampler->current[index];
    *sample = (ProcessCounters){.pid = entry->th32ProcessID};
    row->pid = sample->pid;
    row->path[0] = L'\0';
    row->cpu = row->memory = row->io = NAN;
    set_name(row->name, entry->szExeFile);
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, row->pid);
    if (!process)
        return;

    DWORD path_length = _countof(row->path);
    if (!QueryFullProcessImageNameW(process, 0, row->path, &path_length))
        row->path[0] = L'\0';
    PrivateWorkingSetCounters memory = {.base.cb = sizeof(memory), .private_resident = SIZE_MAX};
    if (K32GetProcessMemoryInfo(process, (PROCESS_MEMORY_COUNTERS *)&memory, sizeof(memory)) &&
        memory.private_resident != SIZE_MAX)
        row->memory = (double)memory.private_resident;

    FILETIME birth, exit, kernel, user;
    sample->has_cpu = GetProcessTimes(process, &birth, &exit, &kernel, &user);
    if (sample->has_cpu) {
        sample->birth = ticks(birth);
        sample->cpu = ticks(kernel) + ticks(user);
    }

    IO_COUNTERS io;
    sample->has_io = GetProcessIoCounters(process, &io);
    if (sample->has_io) {
        sample->read = io.ReadTransferCount;
        sample->written = io.WriteTransferCount;
    }
    CloseHandle(process);
    if (!sample->has_cpu || elapsed <= 0)
        return;

    const ProcessCounters key = {.pid = row->pid};
    const ProcessCounters *previous = bsearch(&key, sampler->previous, sampler->previous_count,
                                              sizeof(sampler->previous[0]), compare_counters);
    if (!previous || !previous->has_cpu || previous->birth != sample->birth)
        return;

    if (cpus && sample->cpu >= previous->cpu)
        row->cpu = (double)(sample->cpu - previous->cpu) / (100000.0 * elapsed * cpus);

    /* Process I/O counts read/write bytes to all targets, including cached or non-disk I/O. */
    if (sample->has_io && previous->has_io &&
        sample->read >= previous->read && sample->written >= previous->written)
        row->io = ((double)(sample->read - previous->read) +
                   (double)(sample->written - previous->written)) / elapsed;
}

static double sum_known(double first, double second)
{
    if (!isfinite(first))
        return second;
    return isfinite(second) ? first + second : first;
}

static void utf8_name(char name[49], const wchar_t *wide)
{
    /* Convert to a generous buffer and truncate only at a UTF-8 code point boundary. */
    char converted[133];
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, converted,
                             _countof(converted), NULL, NULL)) {
        strcpy_s(name, 49, "(process)");
        return;
    }
    size_t length = strlen(converted);
    if (length > 48) {
        length = 48;
        while (((unsigned char)converted[length] & 0xc0) == 0x80)
            --length;
    }
    memcpy(name, converted, length);
    name[length] = '\0';
}

static size_t group_processes(Sampler *sampler, size_t count)
{
    qsort(sampler->processes, count, sizeof(sampler->processes[0]), compare_apps);
    size_t groups = 0;
    for (size_t start = 0; start < count;) {
        ProcessRow *first = &sampler->processes[start];
        double cpu = first->cpu, memory = first->memory, io = first->io;
        size_t end = start + 1;
        for (; end < count && compare_apps(first, &sampler->processes[end]) == 0; ++end) {
            const ProcessRow *row = &sampler->processes[end];
            cpu = sum_known(cpu, row->cpu);
            memory = sum_known(memory, row->memory);
            io = sum_known(io, row->io);
        }
        const double gpu = group_gpu(&sampler->gpu, first, end - start);
        if (isfinite(cpu) || isfinite(memory) || isfinite(io) || isfinite(gpu)) {
            Application *group = &sampler->groups[groups++];
            utf8_name(group->name, first->name);
            group->readings[APP_CPU] = isfinite(cpu) ? fmin(cpu, 100) : NAN;
            group->readings[APP_MEMORY] = memory;
            group->readings[APP_IO] = io;
            group->readings[APP_GPU] = gpu;
        }
        start = end;
    }
    return groups;
}

/** @brief Keep leading applications from each sort while bounding the USB payload. */
static ApplicationList select_rows(const Application *groups, size_t count, ULONGLONG now)
{
    ApplicationList list = {.sampled_at = now};
    BOOL used[PROCESS_LIMIT] = {0};
    while (list.count < APPLICATION_LIMIT) {
        const size_t before = list.count;
        for (unsigned metric = 0; metric < APP_FIELDS && list.count < APPLICATION_LIMIT; ++metric) {
            size_t best = count;
            double value = -1;
            for (size_t i = 0; i < count; ++i) {
                const double reading = groups[i].readings[metric];
                if (!used[i] && isfinite(reading) && reading > value) {
                    best = i;
                    value = reading;
                }
            }
            if (best < count) {
                list.rows[list.count++] = groups[best];
                used[best] = TRUE;
            }
        }
        if (list.count == before)
            break;
    }
    return list;
}

static void sample_apps(Sampler *sampler, ULONGLONG now)
{
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return;
    PROCESSENTRY32W entry = {.dwSize = sizeof(entry)};
    if (!Process32FirstW(snapshot, &entry)) {
        CloseHandle(snapshot);
        return;
    }

    gpu_sample(&sampler->gpu);
    const ULONGLONG interval = now - sampler->sample_at;
    const double elapsed = sampler->sample_at && interval <= SAMPLE_EXPIRY_MS ? (double)interval / 1000 : 0;
    const DWORD cpus = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    size_t count = 0;
    do {
        if (entry.th32ProcessID && entry.szExeFile[0])
            sample_process(sampler, count++, &entry, elapsed, cpus);
    } while (count < PROCESS_LIMIT && Process32NextW(snapshot, &entry));
    CloseHandle(snapshot);

    memcpy(sampler->previous, sampler->current, count * sizeof(sampler->previous[0]));
    qsort(sampler->previous, count, sizeof(sampler->previous[0]), compare_counters);
    sampler->previous_count = count;
    sampler->sample_at = now;
    const size_t groups = group_processes(sampler, count);
    const ApplicationList current = select_rows(sampler->groups, groups, now);
    AcquireSRWLockExclusive(&sample_lock);
    latest = current;
    ReleaseSRWLockExclusive(&sample_lock);
}

static DWORD WINAPI resource_worker(void *unused)
{
    (void)unused;
    Sampler *sampler = calloc(1, sizeof(*sampler));
    if (!sampler)
        return 1;
    gpu_open(&sampler->gpu);
    HANDLE events[] = {stop_event, refresh_event};
    while (WaitForMultipleObjects(_countof(events), events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
        const ULONGLONG now = GetTickCount64();
        if (!sampler->sample_at || now - sampler->sample_at >= SAMPLE_PERIOD_MS)
            sample_apps(sampler, now);
    }
    if (sampler->gpu.query)
        PdhCloseQuery(sampler->gpu.query);
    free(sampler->gpu.buffer);
    free(sampler);
    return 0;
}

BOOL applications_start(void)
{
    if (worker)
        return TRUE;
    refresh_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (refresh_event && stop_event)
        worker = CreateThread(NULL, 0, resource_worker, NULL, 0, NULL);
    if (!worker)
        applications_stop();
    return worker != NULL;
}

void applications_stop(void)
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

static BOOL add_fields(cJSON *item, const Application *app)
{
    static const char *const keys[] = {"cpu_pct", "memory_bytes", "disk_bps", "gpu_pct"};
    if (!cJSON_AddStringToObject(item, "name", app->name))
        return FALSE;
    for (unsigned i = 0; i < APP_FIELDS; ++i) {
        const double scale = i == APP_CPU || i == APP_GPU ? 10 : 1;
        const double value = app->readings[i];
        if (isfinite(value)) {
            if (!cJSON_AddNumberToObject(item, keys[i], round(value * scale) / scale))
                return FALSE;
        } else if (!cJSON_AddNullToObject(item, keys[i])) {
            return FALSE;
        }
    }
    return TRUE;
}

cJSON *applications_snapshot(void)
{
    if (refresh_event)
        SetEvent(refresh_event);
    AcquireSRWLockShared(&sample_lock);
    const ApplicationList list = latest;
    ReleaseSRWLockShared(&sample_lock);

    cJSON *array = cJSON_CreateArray();
    if (!array || !list.sampled_at || GetTickCount64() - list.sampled_at > SAMPLE_EXPIRY_MS)
        return array;
    for (size_t i = 0; i < list.count; ++i) {
        cJSON *item = cJSON_CreateObject();
        if (!item || !add_fields(item, &list.rows[i]) || !cJSON_AddItemToArray(array, item)) {
            cJSON_Delete(item);
            cJSON_Delete(array);
            return NULL;
        }
    }
    return array;
}
