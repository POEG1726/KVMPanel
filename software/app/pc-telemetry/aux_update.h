/*
 * aux_update.h
 * Created on Nov 25, 2026
 * Author: @POEG1726
 */

#ifndef _AUX_UPDATE_H_
#define _AUX_UPDATE_H_

#include <windows.h>
#include <cfgmgr32.h>

enum { AUX_PASSWORD_CHARS = 256, AUX_PASSWORD_BYTES = AUX_PASSWORD_CHARS * 4 + 1 };

typedef struct {
    wchar_t name[16];
    wchar_t instance[MAX_DEVICE_ID_LEN];
} AuxPort;

typedef enum { AUX_PACKAGE_UNKNOWN, AUX_PACKAGE_APP, AUX_PACKAGE_SYSTEM } AuxPackage;
typedef enum { AUX_DIGEST, AUX_CONNECT, AUX_UPLOAD, AUX_VERIFY, AUX_INSTALL } AuxStage;
typedef void (*AuxProgress)(void *context, AuxStage stage, unsigned percent);

typedef struct {
    wchar_t message[160];
    wchar_t stc[100];
    BOOL uncertain;
} AuxFailure;

/** List currently connected COM ports that identify as a WCH CH343. */
unsigned aux_ports(AuxPort *ports, unsigned capacity);
AuxPackage aux_package_type(const wchar_t *path);

/** Authenticate and transfer one package on a worker, erasing the password in place. */
BOOL aux_update(const AuxPort *port, const wchar_t *path, char password[AUX_PASSWORD_BYTES],
                HANDLE cancel, AuxProgress progress, void *context, AuxFailure *failure);
int aux_update_test(void);

void aux_update_show(HWND owner);
BOOL aux_update_dialog_message(MSG *message);
void aux_update_close(void);

#endif // _AUX_UPDATE_H_
