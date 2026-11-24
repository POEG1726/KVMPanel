/*
 * applications.h
 * Created on Nov 24, 2026
 * Author: @POEG1726
 */

#ifndef _APPLICATIONS_H_
#define _APPLICATIONS_H_

#include <windows.h>
#include "cJSON.h"

/** @brief Start the resource worker before starting USB publication. */
BOOL applications_start(void);

/** @brief Stop the resource worker after USB publication has stopped. */
void applications_stop(void);

/** @brief Return an owned resource array and request a background sample. */
cJSON *applications_snapshot(void);

#endif // _APPLICATIONS_H_
