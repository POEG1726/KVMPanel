/*
 * companion_cards.c
 * Created on Nov 24, 2026
 * Author: @POEG1726
 */

#include "companion_cards.h"
#include "companion_ui.h"
#include "ai_quota.h"
#include "applications.h"
#include "local_llm.h"
#include "media.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum {
    SAMPLE_MS = 1000, QUOTA_REFRESH_MS = 45000, MEDIA_REFRESH_MS = 5000,
    MEDIA_ACTION_CACHE_MS = 10000, COVER_BASE64_MAX = 5464, APPLICATION_LIMIT = 12,
};
static BOOL quota_started, applications_started, media_started, llm_started;
/* After startup these fields are used only by the USB worker. */
static ULONGLONG next_sample, next_quota, next_media, action_at;
static cJSON *last_quota, *last_media;
static double handled_action, acknowledged_action;
static double handled_llm, acknowledged_llm;
static ULONGLONG llm_action_at;

void companion_cards_start(void)
{
    quota_started = ai_quota_start();
    applications_started = applications_start();
    media_started = media_start();
    llm_started = local_llm_start();
}

void companion_cards_detach(void)
{
    cJSON_Delete(last_quota);
    cJSON_Delete(last_media);
    last_quota = last_media = NULL;
    next_sample = next_quota = next_media = 0;
}

void companion_cards_stop(void)
{
    companion_cards_detach();
    if (llm_started)
        local_llm_stop();
    if (media_started)
        media_stop();
    if (applications_started)
        applications_stop();
    if (quota_started)
        ai_quota_stop();
}

ULONGLONG companion_cards_deadline(void)
{
    return next_sample;
}

static cJSON *or_null(cJSON *value)
{
    return value ? value : cJSON_CreateNull();
}

static const char *string_item(const cJSON *object, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, key));
}

/** Send cover bytes alongside metadata only when the track or cover changes. */
static cJSON *media_payload(const cJSON *media)
{
    cJSON *payload = cJSON_Duplicate(media, TRUE);
    const char *id = string_item(media, "id"), *previous_id = string_item(last_media, "id");
    const char *cover = string_item(media, "cover"), *previous_cover = string_item(last_media, "cover");
    if ((cover && strlen(cover) > COVER_BASE64_MAX) ||
        (id && previous_id && cover && previous_cover &&
         !strcmp(id, previous_id) && !strcmp(cover, previous_cover)))
        cJSON_DeleteItemFromObjectCaseSensitive(payload, "cover");
    return payload;
}

/** Consume a media command once even if its acknowledgement was lost. */
static BOOL published(const char *wire, ULONGLONG now)
{
    cJSON *reply = cJSON_ParseWithOpts(wire, NULL, TRUE);
    const BOOL ok = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply, "ok"));
    const char *error = string_item(reply, "error");
    if (error && strcmp(error, "unknown_method") == 0)
        next_sample = now + 30000;
    if (ok) {
        acknowledged_action = 0;
        const cJSON *data = cJSON_GetObjectItemCaseSensitive(reply, "data");
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(data, "media_action_id");
        const char *action = string_item(data, "media_action");
        const double command = cJSON_GetNumberValue(id);
        if (action && (strcmp(action, "previous") == 0 || strcmp(action, "toggle") == 0 ||
                       strcmp(action, "next") == 0) &&
            command > 0 && command < 9007199254740992.0 && command == floor(command)) {
            if (command != handled_action || now - action_at >= MEDIA_ACTION_CACHE_MS) {
                if (media_started)
                    media_action(action);
                handled_action = command;
                action_at = now;
            }
            acknowledged_action = command;
        }
        /* Same once-only rule for the Basalt start/load button. */
        acknowledged_llm = 0;
        const double llm_id = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(data, "llm_action_id"));
        const char *llm_action = string_item(data, "llm_action");
        if (llm_action && (strcmp(llm_action, "start") == 0 || strcmp(llm_action, "load") == 0) &&
            llm_id > 0 && llm_id < 9007199254740992.0 && llm_id == floor(llm_id)) {
            if (llm_id != handled_llm || now - llm_action_at >= MEDIA_ACTION_CACHE_MS) {
                if (llm_started)
                    local_llm_action(llm_action);
                handled_llm = llm_id;
                llm_action_at = now;
            }
            acknowledged_llm = llm_id;
        }
    }
    cJSON_Delete(reply);
    return ok;
}

UsbResult companion_cards_tick(Usb *usb, HANDLE cancel)
{
    const ULONGLONG now = GetTickCount64();
    if (now < next_sample || companion_ui_pending())
        return USB_OK;
    next_sample = now + SAMPLE_MS;
    cJSON *quota = or_null(quota_started ? ai_quota_snapshot() : NULL);
    cJSON *apps = or_null(applications_started ? applications_snapshot() : NULL);
    cJSON *media = or_null(media_started ? media_snapshot() : NULL);
    cJSON *llm = or_null(llm_started ? local_llm_snapshot() : NULL);
    cJSON *message = cJSON_CreateObject();
    cJSON *data = cJSON_AddObjectToObject(message, "data");
    const BOOL quota_due = now >= next_quota || !cJSON_Compare(quota, last_quota, TRUE);
    const BOOL media_due = now >= next_media || !cJSON_Compare(media, last_media, TRUE);
    if (!data || !quota || !apps || !media || !llm ||
        !cJSON_AddStringToObject(message, "method", "dashboard.publish")) {
        cJSON_Delete(message);
        cJSON_Delete(quota);
        cJSON_Delete(apps);
        cJSON_Delete(media);
        cJSON_Delete(llm);
        return USB_OK;
    }
    cJSON *media_data = media_due ? media_payload(media) : NULL;
    if (media_data && !cJSON_AddItemToObject(data, "media", media_data))
        cJSON_Delete(media_data);
    if (quota_due) {
        cJSON *quota_data = cJSON_Duplicate(quota, TRUE);
        if (quota_data && !cJSON_AddItemToObject(data, "quotas", quota_data))
            cJSON_Delete(quota_data);
    }
    if (acknowledged_action)
        cJSON_AddNumberToObject(message, "media_ack", acknowledged_action);
    if (acknowledged_llm)
        cJSON_AddNumberToObject(message, "llm_ack", acknowledged_llm);
    const int count = cJSON_GetArraySize(apps);
    for (int i = count - 1; i >= APPLICATION_LIMIT; --i)
        cJSON_DeleteItemFromArray(apps, i);
    if (!cJSON_AddItemToObject(data, "applications", apps))
        cJSON_Delete(apps);
    if (!cJSON_AddItemToObject(data, "llm", llm))
        cJSON_Delete(llm);

    char *wire = cJSON_PrintUnformatted(message);
    if (wire && strlen(wire) > HOST_REPLY_LIMIT) {
        cJSON_DeleteItemFromObjectCaseSensitive(cJSON_GetObjectItemCaseSensitive(data, "media"), "cover");
        cJSON_DeleteItemFromObjectCaseSensitive(media, "cover");
        free(wire);
        wire = cJSON_PrintUnformatted(message);
    }
    char reply[HOST_REPLY_LIMIT + 1];
    UsbResult result = USB_OK;
    if (wire && strlen(wire) <= HOST_REPLY_LIMIT && !companion_ui_pending()) {
        result = usb_companion_rpc(usb, wire, reply, cancel, 6000);
        const ULONGLONG after = GetTickCount64();
        if (next_sample <= after)
            next_sample = after + 50;
        if (result == USB_OK && published(reply, after)) {
            if (quota_due && cJSON_HasObjectItem(data, "quotas")) {
                cJSON_Delete(last_quota);
                last_quota = quota;
                quota = NULL;
                next_quota = after + QUOTA_REFRESH_MS;
            }
            if (media_due && cJSON_HasObjectItem(data, "media")) {
                cJSON_Delete(last_media);
                last_media = media;
                media = NULL;
                next_media = after + MEDIA_REFRESH_MS;
            }
        }
    }
    free(wire);
    cJSON_Delete(message);
    cJSON_Delete(quota);
    cJSON_Delete(media);
    return result;
}
