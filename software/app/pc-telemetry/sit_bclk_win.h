/*
 * sit_bclk_win.h
 * Created on Nov 28, 2026
 * Author: @POEG1726
 */

#ifndef _SIT_BCLK_WIN_H_
#define _SIT_BCLK_WIN_H_

#include "sit_bclk.h"
#include "telemetry.h"

typedef struct {
    SitBclk clock;
    Pawn *lpc;
    HMODULE inpout;
    HANDLE locks[3];
    UCHAR (WINAPI *rtc_in)(USHORT);
    void (WINAPI *rtc_out)(USHORT, UCHAR);
    BOOL (WINAPI *read_phys)(const BYTE *, DWORD *);
    HANDLE cancel;
    bool (*abort_step)(void);
} SitWindows;

/** Read only the Windows-cached firmware table. */
bool sit_windows_board(void);

/** Open existing providers and initialize a clock. Call only on the worker thread. */
SitError sit_windows_open(SitWindows *windows, bool supported, HANDLE cancel);

/** Release module and synchronization handles after transactions have ended. */
void sit_windows_close(SitWindows *windows);

#endif // _SIT_BCLK_WIN_H_
