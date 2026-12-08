/*
 * local_llm.h
 * Created on Dec 08, 2026
 * Author: @POEG1726
 */

#ifndef _LOCAL_LLM_H_
#define _LOCAL_LLM_H_

#include <windows.h>
#include "cJSON.h"

enum { LOCAL_LLM_HISTORY = 60, LOCAL_LLM_CELLS = 1024, LOCAL_LLM_SLOTS = 4, LOCAL_LLM_MODELS = 16, LOCAL_LLM_NAME = 129 };

/** What the host adds to the Basalt documents. */
typedef struct {
    BOOL can_start;         /* a start command is configured */
    double load_s;          /* how long the last finished load took as polled here, NAN when none was seen */
    const char *next_model; /* the model Start/Load brings up, NULL when unknown */
} LocalLlmHost;

/** @brief Start polling the local Basalt server (KVMPANEL_LLM_URL, default http://127.0.0.1:8080). */
BOOL local_llm_start(void);

/** @brief Stop the polling worker. */
void local_llm_stop(void);

/**
 * @brief Run a Dashboard request once: "start" runs the saved BasaltStart command when Basalt is offline,
 * "load" asks a running Basalt to load the default model (BasaltModel, else Basalt's own). After a start the
 * default model is loaded once Basalt answers, if Basalt brought up another one. Returns at once; the work
 * runs off the caller's thread.
 */
void local_llm_action(const char *action);

/** @brief Model ids Basalt listed at the last poll (GET /v1/models); returns how many were copied. */
int local_llm_models(wchar_t ids[][LOCAL_LLM_NAME], int max);

/** @brief Return an owned copy of the latest card object, or NULL before the first poll. */
cJSON *local_llm_snapshot(void);

/**
 * @brief Build the Dashboard card from Basalt's /health, /metrics and /slots documents.
 * @param health parsed /health, or NULL when the server did not answer
 * @param metrics parsed /metrics, or NULL when unavailable
 * @param slots parsed /slots (an array), or NULL when unavailable
 * @param host start command, load time and next model from this side
 */
cJSON *local_llm_build(const cJSON *health, const cJSON *metrics, const cJSON *slots, const LocalLlmHost *host);

#endif // _LOCAL_LLM_H_
