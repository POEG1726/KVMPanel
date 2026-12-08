/*
 * companion_view.h
 * Created on Nov 24, 2026
 * Author: @POEG1726
 */

#ifndef _COMPANION_VIEW_H_
#define _COMPANION_VIEW_H_

#include "cJSON.h"
#include "lvgl.h"

typedef bool (*companion_media_action_fn)(const char *action);
typedef bool (*companion_llm_action_fn)(const char *action);

/** @brief Populate the four Dashboard pages, using the provided media and local LLM action senders. */
void companion_view_create(lv_obj_t *home, lv_obj_t *ai, lv_obj_t *apps, lv_obj_t *media,
                           companion_media_action_fn media_action, companion_llm_action_fn llm_action);

/** @brief Replace the PC data snapshot or clear it on disconnect. */
void companion_view_update(const cJSON *message);

/** @brief Update the clock, quota countdown and playback position. */
void companion_view_tick(lv_timer_t *timer);

/** @brief Acknowledge or display a failure for the outstanding media control. */
void companion_view_media_result(bool ok);

/** @brief Report whether kvmd queued the local LLM start or load request. */
void companion_view_llm_result(bool ok);

#endif // _COMPANION_VIEW_H_
