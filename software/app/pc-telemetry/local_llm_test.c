/*
 * local_llm_test.c
 * Created on Dec 08, 2026
 * Author: @POEG1726
 *
 * Fixture checks for the Basalt card; "--live" prints the card from the running server,
 * "--action start|load" also sends that request.
 */

#include "local_llm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("FAIL %s\n", what);
        ++failures;
    }
}

static cJSON *card_from(const char *health, const char *metrics)
{
    cJSON *h = health ? cJSON_Parse(health) : NULL, *m = metrics ? cJSON_Parse(metrics) : NULL;
    cJSON *card = local_llm_build(h, m, TRUE);
    cJSON_Delete(h);
    cJSON_Delete(m);
    return card;
}

static const char *state(const cJSON *card)
{
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItem(card, "state"));
    return value ? value : "";
}

static double num(const cJSON *card, const char *key)
{
    return cJSON_GetNumberValue(cJSON_GetObjectItem(card, key));
}

static int is_null(const cJSON *card, const char *key)
{
    return cJSON_IsNull(cJSON_GetObjectItem(card, key));
}

static const char *const LOADED = "{\"status\":\"ok\",\"max_context\":262144,\"model\":\"Qwen\",\"loaded\":true,\"loading\":false}";
static const char *const GENERATING =
    "{\"engine\":{\"context\":262144},\"live\":{\"state\":\"generating\",\"queued\":1,"
    "\"slots\":{\"total\":4,\"active\":2},\"prompt_tokens\":1000,\"generated\":24,\"tok_s\":128.74,"
    "\"prefill_tok_s_mean\":93.6},\"requests\":["
    "{\"prompt_tokens\":2000,\"reused\":1990,\"prompt_ms\":10,\"decode_tok_s\":80.3,\"ttft_s\":0.38},"
    "{\"prompt_tokens\":30000,\"reused\":4000,\"prompt_ms\":2600,\"decode_tok_s\":70}],"
    "\"history\":{\"tok_s\":[1,2,3]},\"models\":[{\"status\":{\"value\":\"loaded\"},\"asleep\":false}]}";

int main(int argc, char **argv)
{
    if ((argc == 2 && strcmp(argv[1], "--live") == 0) || (argc == 3 && strcmp(argv[1], "--action") == 0)) {
        if (!local_llm_start())
            return 1;
        Sleep(3000);
        if (argc == 3) { /* request start or load, then give it a poll to act */
            local_llm_action(argv[2]);
            Sleep(1500);
        }
        cJSON *card = local_llm_snapshot();
        char *text = card ? cJSON_Print(card) : NULL;
        printf("%s\n", text ? text : "(no card)");
        free(text);
        cJSON_Delete(card);
        local_llm_stop();
        return card ? 0 : 1;
    }

    cJSON *card = card_from(NULL, NULL);
    check(card && strcmp(state(card), "offline") == 0, "offline without /health");
    check(cJSON_IsTrue(cJSON_GetObjectItem(card, "can_start")), "can_start passed through");
    check(is_null(card, "decode_tok_s") && is_null(card, "model") &&
              cJSON_GetArraySize(cJSON_GetObjectItem(card, "decode_history")) == 0, "offline has no readings");
    cJSON_Delete(card);

    card = card_from("{\"loaded\":false,\"loading\":false,\"model\":null}", NULL);
    check(card && strcmp(state(card), "unloaded") == 0, "unloaded when Basalt has no model");
    cJSON_Delete(card);

    card = card_from("{\"loaded\":false,\"loading\":true,\"percent\":42.25,\"model\":\"Qwen\"}", NULL);
    check(card && strcmp(state(card), "loading") == 0 && num(card, "load_percent") == 42.3, "loading percent");
    cJSON_Delete(card);

    card = card_from(LOADED, GENERATING);
    check(card && strcmp(state(card), "generating") == 0, "generating state");
    check(num(card, "decode_tok_s") == 128.7 && cJSON_IsTrue(cJSON_GetObjectItem(card, "decode_live")), "live decode");
    /* not reading, so prefill falls back to the newest request with >= 512 new tokens: 26000 / 2.6 s */
    check(num(card, "prefill_tok_s") == 10000 && cJSON_IsFalse(cJSON_GetObjectItem(card, "prefill_live")),
          "last real prefill read");
    check(num(card, "ttft_s") == 0.4 && num(card, "slots_active") == 2 && num(card, "slots_total") == 4 &&
              num(card, "queued") == 1, "slots and ttft");
    check(num(card, "context_tokens") == 1024 && num(card, "context_max") == 262144, "context");
    check(cJSON_GetArraySize(cJSON_GetObjectItem(card, "decode_history")) == 3, "history copied");
    cJSON_Delete(card);

    card = card_from(LOADED, "{\"live\":{\"state\":\"idle\"},\"requests\":[{\"decode_tok_s\":55}],"
                             "\"models\":[{\"status\":{\"value\":\"loaded\"},\"asleep\":true}]}");
    check(card && strcmp(state(card), "asleep") == 0 && is_null(card, "decode_tok_s"), "asleep hides speeds");
    cJSON_Delete(card);

    card = card_from(LOADED, "{\"live\":{\"state\":\"Weird State!\",\"tok_s\":9},\"requests\":[{\"decode_tok_s\":55}]}");
    check(card && strcmp(state(card), "idle") == 0 && num(card, "decode_tok_s") == 55 &&
              cJSON_IsFalse(cJSON_GetObjectItem(card, "decode_live")), "unknown state falls back to idle, last decode");
    cJSON_Delete(card);

    card = card_from(LOADED, "{\"live\":{\"state\":\"reading\",\"prefill_tok_s_mean\":950.04}}");
    check(card && num(card, "prefill_tok_s") == 950 && cJSON_IsTrue(cJSON_GetObjectItem(card, "prefill_live")),
          "live prefill");
    cJSON_Delete(card);

    printf(failures ? "local_llm_test: %d failure(s)\n" : "local_llm_test: all passed\n", failures);
    return failures != 0;
}
