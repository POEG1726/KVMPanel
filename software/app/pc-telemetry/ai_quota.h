/*
 * ai_quota.h
 * Created on Nov 24, 2026
 * Author: @POEG1726
 */

#ifndef _AI_QUOTA_H_
#define _AI_QUOTA_H_

#include <windows.h>
#include "cJSON.h"

/** @brief Start the provider worker before starting USB publication. */
BOOL ai_quota_start(void);

/** @brief Stop the provider worker after USB publication has stopped. */
void ai_quota_stop(void);

/** @brief Return an owned quota array and request a background refresh. */
cJSON *ai_quota_snapshot(void);

/** @brief Import Claude Code status-line JSON from standard input. */
int ai_quota_statusline(void);

#endif // _AI_QUOTA_H_
