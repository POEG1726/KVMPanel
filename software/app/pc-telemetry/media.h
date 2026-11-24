/*
 * media.h
 * Created on Nov 24, 2026
 * Author: @POEG1726
 */

#ifndef _MEDIA_H_
#define _MEDIA_H_

#include <windows.h>
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Start the media worker. Reads begin with the first snapshot request. */
BOOL media_start(void);

/** @brief Stop the media worker and discard the cached session. */
void media_stop(void);

/** @brief Return the latest owned media snapshot, or NULL if unavailable. */
cJSON *media_snapshot(void);

/** @brief Queue previous, toggle, or next for the current media session. */
void media_action(const char *action);

#ifdef __cplusplus
}
#endif

#endif // _MEDIA_H_
