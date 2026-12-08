/*
 * llm_view.h
 * Created on Dec 08, 2026
 * Author: @POEG1726
 *
 * The AI page: the local Basalt server laid out like Basalt's own web page (decode, prefill, the
 * expert map), with the subscription limits along the bottom.
 */

#ifndef _LLM_VIEW_H_
#define _LLM_VIEW_H_

#include "cJSON.h"
#include "lvgl.h"

typedef bool (*llm_view_action_fn)(const char *action);

LV_FONT_DECLARE(geist_22)
LV_FONT_DECLARE(geist_28)
LV_FONT_DECLARE(geist_40)
LV_FONT_DECLARE(geist_bold_44)
LV_FONT_DECLARE(geist_bold_72)
LV_FONT_DECLARE(geist_mono_24)
LV_FONT_DECLARE(geist_mono_32)
LV_FONT_DECLARE(geist_mono_56)
LV_FONT_DECLARE(geist_mono_96)
LV_FONT_DECLARE(geist_mono_200)

/** @brief Build the page; send_action carries the Start Basalt / Load model requests. */
void llm_view_create(lv_obj_t *page, llm_view_action_fn send_action);

/** @brief Show a new companion snapshot (NULL when the PC is gone). */
void llm_view_update(const cJSON *snapshot);

/** @brief Once a second: limit countdowns and request timeouts. */
void llm_view_tick(void);

/** @brief kvmd accepted (or refused) the start/load request. */
void llm_view_action_result(bool ok);

#endif // _LLM_VIEW_H_
