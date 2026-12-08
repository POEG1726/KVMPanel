/*
 * companion_ui.h
 * Created on Nov 24, 2026
 * Author: @POEG1726
 */

#ifndef _COMPANION_UI_H_
#define _COMPANION_UI_H_

#include "telemetry.h"
#include "usb_update.h"
#include "../dashboard/lvgl/third_party/cjson/cJSON.h"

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

/** Authenticate and request temporary WinUSB mode on the single HID worker. */
UsbResult companion_update_enroll(Usb *usb, const char *username, char password[UPDATE_PASSWORD_BYTES],
                                  HANDLE cancel, UpdateAccess *access, UpdateResult *result);
int companion_update_test(void);

/** Microphone array settings shared by the settings window and the board configuration. */
typedef struct { BOOL directional, denoise_auto; int strength; BOOL key3_ref, gtcrn; } MicSettings;

/** Read the "microphone" section of a board config object, using board defaults when missing. */
void mic_settings_read(const cJSON *config, MicSettings *out);

/** Build the changed "microphone" fields only, or NULL when nothing changed. */
cJSON *mic_settings_patch(const MicSettings *before, const MicSettings *now);

/** Report which audio controls the board accepts for the selected checkboxes. @gtcrn_missing is
 *  the board's report that its firmware lacks GTCRN. */
void audio_controls_enabled(BOOL directional, BOOL denoise_auto, BOOL gtcrn_missing,
                            BOOL *strength_slider, BOOL *auto_box, BOOL *postfilter_box);

int companion_audio_test(void);

#endif // _COMPANION_UI_H_
