/*
 * local_llm.h
 * Created on Dec 08, 2026
 * Author: @POEG1726
 */

#ifndef _LOCAL_LLM_H_
#define _LOCAL_LLM_H_

#include <windows.h>
#include "cJSON.h"

enum { LOCAL_LLM_HISTORY = 60 };

/** @brief Start polling the local Basalt server (KVMPANEL_LLM_URL, default http://127.0.0.1:8080). */
BOOL local_llm_start(void);

/** @brief Stop the polling worker. */
void local_llm_stop(void);

/**
 * @brief Run a Dashboard request once: "start" launches KVMPANEL_LLM_START when Basalt is offline,
 * "load" asks a running Basalt to load its model. Returns at once; the work runs off the caller's thread.
 */
void local_llm_action(const char *action);

/** @brief Return an owned copy of the latest card object, or NULL before the first poll. */
cJSON *local_llm_snapshot(void);

/**
 * @brief Build the Dashboard card from Basalt's /health and /metrics documents.
 * @param health parsed /health, or NULL when the server did not answer
 * @param metrics parsed /metrics, or NULL when unavailable
 * @param can_start whether a start command is configured
 */
cJSON *local_llm_build(const cJSON *health, const cJSON *metrics, BOOL can_start);

#endif // _LOCAL_LLM_H_
