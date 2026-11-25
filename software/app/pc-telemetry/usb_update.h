/*
 * usb_update.h
 * Created on Nov 25, 2026
 * Author: @POEG1726
 */

#ifndef _USB_UPDATE_H_
#define _USB_UPDATE_H_

#include "telemetry.h"
#include <cfgmgr32.h>

enum {
    UPDATE_PASSWORD_CHARS = 256, UPDATE_PASSWORD_BYTES = UPDATE_PASSWORD_CHARS * 4 + 1,
    UPDATE_USER_CHARS = 64, UPDATE_USER_BYTES = UPDATE_USER_CHARS * 4 + 1,
    UPDATE_TICKET_BYTES = 33, UPDATE_LOCATION_CHARS = 512,
};

typedef enum { UPDATE_PACKAGE_UNKNOWN, UPDATE_PACKAGE_APP, UPDATE_PACKAGE_SYSTEM } UpdatePackage;
typedef enum {
    UPDATE_DIGEST, UPDATE_AUTHORIZE, UPDATE_CONNECT, UPDATE_UPLOAD, UPDATE_VERIFY,
    UPDATE_INSTALL, UPDATE_RESTORE,
} UpdateStage;
typedef void (*UpdateProgress)(void *context, UpdateStage stage, unsigned percent);

typedef struct {
    wchar_t message[160];
    wchar_t stc[100];
    BOOL uncertain;
    BOOL restore_pending;
} UpdateResult;

typedef struct {
    wchar_t location[UPDATE_LOCATION_CHARS];
    char ticket[UPDATE_TICKET_BYTES];
    BOOL may_switch;
} UpdateAccess;

typedef BOOL (*UpdateAuthorize)(void *context, UpdateAccess *access, UpdateResult *result);
typedef BOOL (*UpdateClosing)(void *context);

/** Resolve a physical USB topology path that stays stable across a PID change. */
BOOL usb_update_location(DEVINST device, wchar_t path[UPDATE_LOCATION_CHARS]);
UpdatePackage usb_update_package(const wchar_t *path);

/** Validate, authorize, transfer and follow the normal USB profile restoration. */
BOOL usb_update_file(const wchar_t *path, HANDLE cancel, UpdateAuthorize authorize,
                     UpdateProgress progress, UpdateClosing closing, void *context,
                     UpdateResult *result);
int usb_update_test(void);

/** Route enrollment through the existing single HID worker. */
void usb_update_ui_init(HANDLE wake);
UsbResult usb_update_ui_service(Usb *usb);
void usb_update_ui_stop(void);
void usb_update_ui_close(void);
void usb_update_ui_show(HWND owner);
BOOL usb_update_ui_dialog_message(MSG *message);

#endif // _USB_UPDATE_H_
