/*
 * test_existing.c
 * Created on Nov 28, 2026
 * Author: @POEG1726
 */

#include "companion_ui.h"
#include "usb_update.h"
#include <stdio.h>
#include <stdlib.h>

/* The fixture binary has no USB device implementation. Any unexpected access fails the test. */
HANDLE usb_input_event(const Usb *usb)
{
    (void)usb;
    abort();
}

UsbResult usb_companion_rpc(Usb *usb, const char *request, char reply[HOST_REPLY_LIMIT + 1],
                            HANDLE interrupt, DWORD timeout)
{
    (void)usb;
    (void)request;
    (void)reply;
    (void)interrupt;
    (void)timeout;
    abort();
}

/** Run the injected fixtures without the tray application or its hardware entry points. */
int main(void)
{
    static const struct { const char *name; int (*run)(void); } tests[] = {
        {"HID host agent", host_agent_test},
        {"WinUSB transfer", usb_update_test},
        {"HID update enrollment", companion_update_test},
        {"Microphone settings", companion_audio_test},
    };
    for (size_t i = 0; i < _countof(tests); ++i) {
        const int result = tests[i].run();
        if (result) {
            fprintf(stderr, "%s fixture failed (%d).\n", tests[i].name, result);
            return result;
        }
        printf("%s fixtures passed.\n", tests[i].name);
    }
    return 0;
}
