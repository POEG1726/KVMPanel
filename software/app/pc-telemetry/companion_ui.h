/*
 * companion_ui.h
 * Created on Nov 24, 2026
 * Author: @POEG1726
 */

#ifndef _COMPANION_UI_H_
#define _COMPANION_UI_H_

#include "telemetry.h"

enum { WM_COMPANION_REPLY = WM_APP + 4 };

/** Attach companion controls to the main window and its USB worker. */
void companion_ui_init(HWND owner, HANDLE wake);
void companion_ui_show(void);
BOOL companion_ui_dialog_message(MSG *message);
void companion_ui_receive(void);
void companion_ui_close(void);

/** Run a queued settings operation on the only USB-report writer. */
UsbResult companion_ui_service(Usb *usb, HANDLE cancel);
void companion_ui_detach(void);
ULONGLONG companion_ui_deadline(void);
BOOL companion_ui_peer(void);
BOOL companion_ui_pending(void);

#endif // _COMPANION_UI_H_
