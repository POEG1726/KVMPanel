/*
 * bclk_control.c
 * Created on Nov 28, 2026
 * Author: @POEG1726
 */

#include "bclk_control.h"
#include "sit_bclk_win.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

enum { BCLK_MONITOR_MS = 10000 };
typedef enum { WORK_NONE, WORK_READ, WORK_SET, WORK_UP, WORK_DOWN, WORK_AUTO } Work;

static const wchar_t settings_path[] = L"Software\\KVMPanel\\Telemetry";
static const wchar_t settings_name[] = L"BclkParametersV1";
static const BclkSettings defaults = {
    .policy = {.low = SIT_BCLK_MIN, .high = SIT_BCLK_MAX, .step = SIT_BCLK_STEP,
               .delay_ms = SIT_BCLK_DELAY_MS, .ramp = true},
    .automatic = {.base = SIT_BCLK_BASE, .middle = 10050, .high = 10100,
                  .load_middle = 40, .load_high = 75, .hysteresis = 8,
                  .temperature = 80, .power = 150, .dwell_seconds = 20},
};
static SRWLOCK state_lock = SRWLOCK_INIT;
static BclkView view;
static BclkReadings readings;
static HANDLE notify, cancel, worker;
static Work pending;
static unsigned requested;
static bool closing;

const char *bclk_error_name(SitError error)
{
    static const char *const names[] = {
        "ok", "unsupported_board", "write_disabled", "mutex_unavailable", "provider_io",
        "ec_busy", "ec_timeout", "ec_status", "chip_id", "eclk1_required", "cpu_window_unavailable",
        "out_of_range", "readback_mismatch", "cancelled", "not_divider_mode",
    };
    return (unsigned)error < _countof(names) ? names[error] : "unknown_error";
}

static BclkSettings load_settings(void)
{
    DWORD values[14], bytes = sizeof(values);
    if (RegGetValueW(HKEY_CURRENT_USER, settings_path, settings_name, RRF_RT_REG_BINARY,
                     NULL, values, &bytes) != ERROR_SUCCESS || bytes != sizeof(values))
        return defaults;
    const BclkSettings data = {
        .policy = {.low = values[0], .high = values[1], .step = values[2],
                   .delay_ms = values[3], .ramp = values[4] == 1},
        .automatic = {values[5], values[6], values[7], values[8], values[9], values[10],
                      values[11], values[12], values[13]},
    };
    return sit_policy_valid(&data.policy) ? data : defaults;
}

static bool save_settings(const BclkSettings *settings)
{
    const SitPolicy *p = &settings->policy;
    const BclkAutoConfig *a = &settings->automatic;
    const DWORD values[] = {p->low, p->high, p->step, p->delay_ms, p->ramp ? 1u : 0u,
                            a->base, a->middle, a->high, a->load_middle, a->load_high,
                            a->hysteresis, a->temperature, a->power, a->dwell_seconds};
    return RegSetKeyValueW(HKEY_CURRENT_USER, settings_path, settings_name, REG_BINARY,
                           values, sizeof(values)) == ERROR_SUCCESS;
}

/** Write the action result to the local diagnostic stream and its per-user history file. */
static bool log_action(const char *source, unsigned target, const SitResult *result)
{
    SYSTEMTIME utc;
    GetSystemTime(&utc);
    char actual[32] = "unavailable";
    if (result->status.word_valid)
        snprintf(actual, sizeof(actual), "%.5f", sit_mhz(result->status.word));
    const char *recovery[] = {"none", "restored", "failed"};
    char line[256];
    const int length = snprintf(line, sizeof(line),
        "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ source=%s target=%u.%02u MHz "
        "readback=%s result=%s ec=%02X rollback=%s\r\n",
        (unsigned)utc.wYear, (unsigned)utc.wMonth, (unsigned)utc.wDay, (unsigned)utc.wHour,
        (unsigned)utc.wMinute, (unsigned)utc.wSecond, (unsigned)utc.wMilliseconds, source,
        target / 100, target % 100, actual, bclk_error_name(result->error),
        (unsigned)result->status.ec_status, recovery[result->recovery]);
    if (length <= 0 || length >= (int)sizeof(line))
        return false;
    OutputDebugStringA(line);

    wchar_t path[MAX_PATH];
    const DWORD count = GetEnvironmentVariableW(L"LOCALAPPDATA", path, _countof(path));
    if (!count || count >= _countof(path) ||
        wcscat_s(path, _countof(path), L"\\KVMPanel") != 0)
        return false;
    if (!CreateDirectoryW(path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        return false;
    if (wcscat_s(path, _countof(path), L"\\BCLK.log") != 0)
        return false;
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    DWORD written;
    const bool ok = WriteFile(file, line, (DWORD)length, &written, NULL) && written == (DWORD)length;
    CloseHandle(file);
    return ok;
}

BclkView bclk_control_view(void)
{
    AcquireSRWLockShared(&state_lock);
    const BclkView snapshot = view;
    ReleaseSRWLockShared(&state_lock);
    return snapshot;
}

HostBclk bclk_control_host_status(void)
{
    const BclkView snapshot = bclk_control_view();
    const SitStatus *clock = &snapshot.clock;
    const ULONGLONG age = GetTickCount64() - snapshot.checked_ms;
    const bool fresh = snapshot.checked_ms && age <= 3 * BCLK_MONITOR_MS;
    return (HostBclk){
        .state = !snapshot.checked_ms ? "not_sampled" : !fresh ? "stale" : bclk_error_name(clock->error),
        .age_ms = snapshot.checked_ms ? age : UINT64_MAX,
        .sitime_khz = fresh && clock->word_valid ? (unsigned)(sit_mhz(clock->word) * 1000 + 0.5) : 0,
        .fch_khz = isfinite(snapshot.fch_mhz) ? (unsigned)(snapshot.fch_mhz * 1000 + 0.5) : 0,
        .chip_id = fresh && clock->id_valid ? (unsigned)(clock->id[0] << 8) | clock->id[1] : 0,
        .cmos_valid = fresh && clock->cmos_valid, .eclk1 = fresh && clock->eclk1,
        .armed = snapshot.armed && clock->error != SIT_NOT_DIVIDER_MODE,
        .automatic = snapshot.automatic,
        .monitoring = snapshot.monitoring, .busy = snapshot.busy,
    };
}

void bclk_control_sample(const Sample *sample)
{
    BclkReadings values = {.load = NAN, .temperature = NAN, .power = NAN,
                           .sampled_ms = GetTickCount64()};
    double fch = NAN;
    for (unsigned i = 0; i < sample->count; ++i) {
        const Metric *metric = &sample->metrics[i];
        if (!strcmp(metric->id, "cpu.load"))
            values.load = metric->value;
        else if (!strcmp(metric->id, "cpu.tctl"))
            values.temperature = metric->value;
        else if (!strcmp(metric->id, "cpu.ppt"))
            values.power = metric->value;
        else if (!strcmp(metric->id, "cpu.bclk"))
            fch = metric->value;
    }
    AcquireSRWLockExclusive(&state_lock);
    readings = values;
    view.fch_mhz = fch;
    ReleaseSRWLockExclusive(&state_lock);
}

static BclkReadings latest_readings(void)
{
    AcquireSRWLockShared(&state_lock);
    const BclkReadings snapshot = readings;
    ReleaseSRWLockShared(&state_lock);
    return snapshot;
}

static bool abort_boost(void)
{
    AcquireSRWLockShared(&state_lock);
    const BclkAutoConfig config = view.settings.automatic;
    const BclkReadings snapshot = readings;
    ReleaseSRWLockShared(&state_lock);
    return bclk_auto_protected(&config, snapshot, GetTickCount64(), false);
}

static bool authorised(bool automatic)
{
    AcquireSRWLockShared(&state_lock);
    const bool valid = !closing && view.armed && (!automatic || view.automatic);
    ReleaseSRWLockShared(&state_lock);
    return valid;
}

/** Serialize all hardware transactions and keep UI/HID reads on the cached snapshot. */
static DWORD WINAPI clock_worker(void *context)
{
    (void)context;
    SitWindows hardware = {0};
    ULONGLONG next_read = 0, last_change = 0;
    uint32_t expected = 0;
    bool protected = false, auto_running = false;
    for (;;) {
        AcquireSRWLockExclusive(&state_lock);
        if (closing) {
            ReleaseSRWLockExclusive(&state_lock);
            break;
        }
        const ULONGLONG now = GetTickCount64();
        const BclkView snapshot = view;
        Work work = pending;
        const unsigned request = requested;
        pending = WORK_NONE;
        if (!snapshot.automatic)
            auto_running = false;
        else if (!auto_running) {
            auto_running = true;
            protected = false;
            expected = snapshot.clock.word;
            last_change = now;
        }
        if (work == WORK_NONE && (snapshot.monitoring || snapshot.automatic) && now >= next_read)
            work = snapshot.automatic ? WORK_AUTO : WORK_READ;
        view.busy = work != WORK_NONE;
        if (work != WORK_NONE)
            ResetEvent(cancel);
        ReleaseSRWLockExclusive(&state_lock);

        if (work == WORK_NONE) {
            const DWORD wait = snapshot.monitoring || snapshot.automatic
                             ? (DWORD)(next_read > now ? next_read - now : 0) : INFINITE;
            WaitForSingleObject(notify, wait);
            continue;
        }

        const SitError provider = hardware.lpc ? SIT_OK
            : sit_windows_open(&hardware, sit_windows_board(), cancel);
        SitStatus status = {.error = provider};
        unsigned target = 0;
        bool automatic_fault = false, disarm = false, attempted = false, log_failed = false;
        SitResult result = {0};
        SitPolicy policy = snapshot.settings.policy;
        policy.allowed = snapshot.armed;
        const BclkAutoConfig *auto_config = &snapshot.settings.automatic;

        if (provider == SIT_OK && work != WORK_SET)
            status = sit_probe(&hardware.clock);
        if (work == WORK_SET) {
            target = request;
        } else if (work == WORK_UP || work == WORK_DOWN) {
            if (status.word_valid) {
                const unsigned raw = (unsigned)(sit_mhz(status.word) * 100 + 0.5);
                target = work == WORK_UP ? raw + policy.step
                       : raw > policy.step ? raw - policy.step : 0;
            }
        } else if (work == WORK_AUTO && status.error == SIT_NOT_DIVIDER_MODE) {
            automatic_fault = true;
        } else if (work == WORK_AUTO) {
            const BclkReadings values = latest_readings();
            protected = bclk_auto_protected(auto_config, values, GetTickCount64(), protected);
            if (!status.word_valid || status.word != expected || !status.write_route || !status.id_valid) {
                automatic_fault = true;
                target = auto_config->base;
            } else {
                const unsigned raw = (unsigned)(sit_mhz(status.word) * 100 + 0.5);
                target = bclk_auto_target(auto_config, values, protected, raw,
                                          GetTickCount64() - last_change);
            }
            if (protected || automatic_fault)
                policy.ramp = false;
        }

        if (target || work == WORK_UP || work == WORK_DOWN) {
            attempted = true;
            if (provider != SIT_OK || target == 0) {
                result.error = target ? provider : status.error ? status.error : SIT_RANGE;
                result.status = status;
            } else if (!authorised(work == WORK_AUTO)) {
                result.error = SIT_CANCELLED;
                result.status = status;
            } else {
                if (work == WORK_AUTO && target != auto_config->base)
                    hardware.abort_step = abort_boost;
                result = sit_set(&hardware.clock, &policy, target);
                hardware.abort_step = NULL;
                if (!result.status.id_valid && result.error == SIT_RANGE)
                    result.status = status;
            }
            const char *source = automatic_fault ? "auto-readback-fallback"
                               : work == WORK_AUTO ? "auto" : "local";
            log_failed = !log_action(source, target, &result);
            status = result.status;
            status.error = result.error;
            disarm = result.recovery == SIT_RESTORE_FAILED;
            if (work == WORK_AUTO && !automatic_fault && !disarm && result.error != SIT_OK &&
                result.error != SIT_NOT_DIVIDER_MODE && target != auto_config->base && authorised(true)) {
                automatic_fault = true;
                policy.ramp = false;
                target = auto_config->base;
                result = sit_set(&hardware.clock, &policy, target);
                log_failed |= !log_action("auto-fallback", target, &result);
                status = result.status;
                status.error = result.error;
                disarm |= result.recovery == SIT_RESTORE_FAILED;
            }
            if (work == WORK_AUTO && result.error == SIT_OK) {
                expected = result.status.word;
                last_change = GetTickCount64();
            }
            if (work == WORK_AUTO && result.error != SIT_OK)
                automatic_fault = true;
        }

        AcquireSRWLockExclusive(&state_lock);
        view.clock = status;
        view.checked_ms = GetTickCount64();
        view.busy = pending != WORK_NONE;
        if (attempted) {
            view.last_result = result;
            view.last_target = target;
            view.log_failed = log_failed;
        }
        if (automatic_fault || disarm) {
            view.automatic = false;
            auto_running = false;
        }
        if (disarm)
            view.armed = false;
        if (provider == SIT_UNSUPPORTED)
            view.monitoring = false;
        view.protection = view.automatic && protected;
        next_read = view.checked_ms + (view.automatic ? BCLK_AUTO_POLL_MS : BCLK_MONITOR_MS);
        ReleaseSRWLockExclusive(&state_lock);
    }
    sit_windows_close(&hardware);
    return 0;
}

bool bclk_control_start(void)
{
    view.settings = load_settings();
    view.fch_mhz = NAN;
    notify = CreateEventW(NULL, FALSE, FALSE, NULL);
    cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (notify && cancel)
        worker = CreateThread(NULL, 0, clock_worker, NULL, 0, NULL);
    return worker != NULL;
}

void bclk_control_close(void)
{
    AcquireSRWLockExclusive(&state_lock);
    closing = true;
    view.armed = view.automatic = false;
    if (cancel)
        SetEvent(cancel);
    if (notify)
        SetEvent(notify);
    ReleaseSRWLockExclusive(&state_lock);
    if (worker) {
        WaitForSingleObject(worker, INFINITE);
        CloseHandle(worker);
    }
    if (cancel)
        CloseHandle(cancel);
    if (notify)
        CloseHandle(notify);
}

bool bclk_control_monitor(bool enable)
{
    AcquireSRWLockExclusive(&state_lock);
    const bool ready = worker && !closing && (!enable || !view.busy);
    if (ready) {
        view.monitoring = enable;
        if (enable)
            pending = WORK_READ;
        view.busy |= enable;
        SetEvent(notify);
    }
    ReleaseSRWLockExclusive(&state_lock);
    return ready;
}

SitError bclk_control_configure(const BclkSettings *settings, bool arm, bool automatic)
{
    if (!sit_policy_valid(&settings->policy) || (automatic &&
        (!arm || !bclk_auto_valid(&settings->automatic, &settings->policy))))
        return SIT_RANGE;
    AcquireSRWLockExclusive(&state_lock);
    SitError error = SIT_OK;
    if (view.busy || !worker || closing)
        error = SIT_BUSY;
    else if (arm && !host_local_session())
        error = SIT_DISABLED;
    else if (arm && !view.clock.write_route)
        error = SIT_ECLK;
    else if (arm && !view.clock.id_valid)
        error = SIT_ID;
    else if (arm && view.clock.error == SIT_NOT_DIVIDER_MODE)
        error = SIT_NOT_DIVIDER_MODE;
    else if (automatic && !view.clock.word_valid)
        error = SIT_WINDOW;
    else if (!save_settings(settings))
        error = SIT_IO;
    else {
        view.settings = *settings;
        view.settings.policy.allowed = false;
        view.armed = arm;
        if (automatic && !view.automatic)
            pending = WORK_READ;
        view.automatic = automatic;
        view.protection &= automatic;
        SetEvent(notify);
    }
    ReleaseSRWLockExclusive(&state_lock);
    return error;
}

void bclk_control_disarm(void)
{
    AcquireSRWLockExclusive(&state_lock);
    view.armed = view.automatic = view.protection = false;
    if (cancel)
        SetEvent(cancel);
    if (notify)
        SetEvent(notify);
    ReleaseSRWLockExclusive(&state_lock);
}

SitError bclk_control_request(BclkAction action, unsigned target)
{
    AcquireSRWLockExclusive(&state_lock);
    SitError error = SIT_OK;
    if (view.clock.error == SIT_NOT_DIVIDER_MODE)
        error = SIT_NOT_DIVIDER_MODE;
    else if (!view.armed || !host_local_session())
        error = SIT_DISABLED;
    else if (view.busy || !worker || closing)
        error = SIT_BUSY;
    else if (action == BCLK_SET &&
             (target < view.settings.policy.low || target > view.settings.policy.high))
        error = SIT_RANGE;
    else {
        requested = target;
        pending = action == BCLK_SET ? WORK_SET : action == BCLK_RAISE ? WORK_UP : WORK_DOWN;
        view.automatic = view.protection = false;
        view.busy = true;
        SetEvent(notify);
    }
    ReleaseSRWLockExclusive(&state_lock);
    return error;
}
