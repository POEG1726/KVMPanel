/*
 * sit_bclk_win.c
 * Created on Nov 28, 2026
 * Author: @POEG1726
 */

#include "sit_bclk_win.h"
#include <stdlib.h>

bool sit_windows_board(void)
{
    enum { RSMB_SIGNATURE = 0x52534d42, SMBIOS_HEADER = 8, SMBIOS_LIMIT = 1024 * 1024 };
    const UINT size = GetSystemFirmwareTable(RSMB_SIGNATURE, 0, NULL, 0);
    if (size <= SMBIOS_HEADER || size > SMBIOS_LIMIT)
        return false;
    uint8_t *buffer = malloc(size);
    if (!buffer)
        return false;
    bool supported = false;
    if (GetSystemFirmwareTable(RSMB_SIGNATURE, 0, buffer, size) == size) {
        uint32_t length;
        memcpy(&length, buffer + 4, sizeof(length));
        if (length == size - SMBIOS_HEADER)
            supported = sit_smbios_matches(buffer + SMBIOS_HEADER, length);
    }
    free(buffer);
    return supported;
}

static void unlock_buses(void *context)
{
    const SitWindows *windows = context;
    for (size_t i = _countof(windows->locks); i != 0; --i)
        ReleaseMutex(windows->locks[i - 1]);
}

/** Acquire the complete mutex set without holding one bus while waiting for another. */
static bool lock_buses(void *context, unsigned timeout_ms)
{
    const SitWindows *windows = context;
    const DWORD result = WaitForMultipleObjects(_countof(windows->locks), windows->locks,
                                                 TRUE, timeout_ms);
    if (result >= WAIT_ABANDONED_0 && result < WAIT_ABANDONED_0 + _countof(windows->locks))
        unlock_buses(context);
    return result == WAIT_OBJECT_0;
}

/** Only the alternate RTC index/data pair is accessed through the existing InpOut provider. */
static bool read_port(void *context, uint16_t port, uint8_t *value)
{
    const SitWindows *windows = context;
    if (port == 0x73) {
        if (!windows->rtc_in)
            return false;
        *value = windows->rtc_in(port);
        return true;
    }
    const ULONG64 argument = port;
    ULONG64 data;
    if (!pawn_read(windows->lpc, "ioctl_pio_inb", &argument, 1, &data, 1) || data > 0xff)
        return false;
    *value = (uint8_t)data;
    return true;
}

static bool write_port(void *context, uint16_t port, uint8_t value)
{
    const SitWindows *windows = context;
    if (port == 0x72) {
        if (!windows->rtc_out || value != 0xca)
            return false;
        windows->rtc_out(port, value);
        return true;
    }
    if (port == 0x73)
        return false; /* CMOS data stays read-only. */
    const ULONG64 arguments[] = {port, value};
    return pawn_read(windows->lpc, "ioctl_pio_outb", arguments, _countof(arguments), NULL, 0);
}

static bool prepare_ec(void *context)
{
    const SitWindows *windows = context;
    return pawn_read(windows->lpc, "ioctl_find_bars", NULL, 0, NULL, 0);
}

/** Confirm eCLK1 routing independently of the CMOS byte returned by the legacy RTC API. */
static bool cpu_route(void *context)
{
    const SitWindows *windows = context;
    DWORD value;
    return windows->read_phys && windows->read_phys((const BYTE *)(UINT_PTR)0xfed80eacu, &value) &&
           (value & 0x00f00003u) == 0x00a00001u;
}

static void delay_ms(void *context, unsigned milliseconds)
{
    (void)context;
    Sleep(milliseconds);
}

static bool cancelled(void *context)
{
    const SitWindows *windows = context;
    return WaitForSingleObject(windows->cancel, 0) != WAIT_TIMEOUT ||
           (windows->abort_step && windows->abort_step());
}

SitError sit_windows_open(SitWindows *windows, bool supported, HANDLE cancel)
{
    if (!supported)
        return SIT_UNSUPPORTED;
    const wchar_t *names[] = {L"Global\\Access_ISABUS.HTP.Method",
                              L"Global\\Access_SMBUS.HTP.Method", L"Global\\Access_EC"};
    for (size_t i = 0; i < _countof(names); ++i) {
        windows->locks[i] = CreateMutexExW(NULL, names[i], 0, SYNCHRONIZE | MUTEX_MODIFY_STATE);
        if (!windows->locks[i]) {
            sit_windows_close(windows);
            return SIT_LOCKED;
        }
    }

    BOOL denied;
    windows->lpc = pawn_open(L"LpcIO.bin", &denied);
    const ULONG64 slot = 1; /* SIO configuration registers at 4E/4F. */
    if (!pawn_read(windows->lpc, "ioctl_select_slot", &slot, 1, NULL, 0)) {
        sit_windows_close(windows);
        return SIT_IO;
    }

    /* Official LpcIO limits access to SIO and discovered BARs; RTC is outside those ranges. */
    windows->inpout = bclk_open_inpout();
    if (windows->inpout) {
#pragma warning(push)
#pragma warning(disable: 4191)
        BOOL (WINAPI *available)(void) =
            (BOOL (WINAPI *)(void))GetProcAddress(windows->inpout, "IsInpOutDriverOpen");
        if (available && available()) {
            windows->rtc_in = (UCHAR (WINAPI *)(USHORT))
                GetProcAddress(windows->inpout, "DlPortReadPortUchar");
            windows->rtc_out = (void (WINAPI *)(USHORT, UCHAR))
                GetProcAddress(windows->inpout, "DlPortWritePortUchar");
            windows->read_phys = (BOOL (WINAPI *)(const BYTE *, DWORD *))
                GetProcAddress(windows->inpout, "GetPhysLong");
        }
#pragma warning(pop)
    }
    windows->cancel = cancel;
    windows->clock = (SitBclk){.supported = true, .ports = {
        windows, lock_buses, unlock_buses, read_port, write_port, prepare_ec, delay_ms,
        cancelled, cpu_route,
    }};
    return SIT_OK;
}

void sit_windows_close(SitWindows *windows)
{
    pawn_close(windows->lpc);
    if (windows->inpout)
        FreeLibrary(windows->inpout);
    for (size_t i = 0; i < _countof(windows->locks); ++i)
        if (windows->locks[i])
            CloseHandle(windows->locks[i]);
    *windows = (SitWindows){0};
}
