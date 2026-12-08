/*
 * local_llm_test.c
 * Created on Dec 08, 2026
 * Author: @POEG1726
 *
 * Fixture checks for the Basalt card; "--live" prints the card from the running server,
 * "--action start|load [seconds]" also sends that request and prints the card after a poll or the given seconds.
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

static cJSON *card_with_slots(const char *health, const char *metrics, const char *slots)
{
    cJSON *h = health ? cJSON_Parse(health) : NULL, *m = metrics ? cJSON_Parse(metrics) : NULL;
    cJSON *s = slots ? cJSON_Parse(slots) : NULL;
    const LocalLlmHost host = {.can_start = TRUE, .load_s = 42.04, .next_model = "Qwen\tNext"};
    cJSON *card = local_llm_build(h, m, s, &host);
    cJSON_Delete(h);
    cJSON_Delete(m);
    cJSON_Delete(s);
    return card;
}

static cJSON *card_from(const char *health, const char *metrics) { return card_with_slots(health, metrics, NULL); }

static const char *text_of(const cJSON *object, const char *key)
{
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItem(object, key));
    return value ? value : "";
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
    "{\"engine\":{\"context\":262144,\"expert_slots\":6000,\"expert_total\":24576},"
    "\"best\":{\"decode\":{\"tok_s\":267.9}},"
    "\"experts_map\":{\"tier\":[0,2,2,1],\"recent\":[0,8,400,1],\"routed\":[3,0,2,1]},"
    "\"live\":{\"state\":\"generating\",\"queued\":1,\"phase\":\"thinking\","
    "\"slots\":{\"total\":4,\"active\":2},\"prompt_tokens\":1000,\"generated\":24,\"tok_s\":128.74,"
    "\"prefill_tok_s_mean\":93.6},\"requests\":["
    "{\"slot\":0,\"prompt_tokens\":2000,\"reused\":1990,\"prompt_ms\":10,\"decode_tok_s\":80.3,\"ttft_s\":0.38,"
    "\"hit_rate\":0.8,\"pcie_share\":0.1},"
    "{\"slot\":2,\"prompt_tokens\":30000,\"reused\":4000,\"prompt_ms\":2600,\"decode_tok_s\":70,\"output_tokens\":389}],"
    "\"history\":{\"tok_s\":[1,2,3]},\"models\":[{\"status\":{\"value\":\"loaded\"},\"asleep\":false}]}";

/* slot 0 decoding, slot 1 reading, slot 2 idle after a request, slot 3 never used, slot 4 past the limit */
static const char *const SLOTS =
    "[{\"id\":0,\"is_processing\":true,\"state\":\"decode\",\"api\":\"openai\",\"tok_s\":128.44,\"generated\":24,"
    "\"ctx_used\":1024,\"n_ctx\":262144},"
    "{\"id\":1,\"is_processing\":true,\"state\":\"prefill\",\"api\":\"anthropic\",\"tok_s\":0,\"prompt_tokens\":3000,"
    "\"prefill_done\":1000,\"generated\":0,\"ctx_used\":1000,\"n_ctx\":262144},"
    "{\"id\":2,\"is_processing\":false,\"state\":\"idle\",\"api\":null,\"tok_s\":0,\"generated\":0,\"ctx_used\":0,"
    "\"n_ctx\":262144},"
    "{\"id\":3,\"is_processing\":false,\"state\":\"idle\",\"ctx_used\":0,\"n_ctx\":262144},"
    "{\"id\":4,\"is_processing\":false}]";

int main(int argc, char **argv)
{
    if ((argc == 2 && strcmp(argv[1], "--live") == 0) ||
        ((argc == 3 || argc == 4) && strcmp(argv[1], "--action") == 0)) {
        if (!local_llm_start())
            return 1;
        Sleep(3000);
        if (argc >= 3) { /* request start or load, then watch it for a poll or the given seconds */
            local_llm_action(argv[2]);
            Sleep(argc == 4 ? (DWORD)atoi(argv[3]) * 1000 : 1500);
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
    check(cJSON_IsTrue(cJSON_GetObjectItem(card, "can_start")) && num(card, "load_s") == 42, "can_start and load_s passed through");
    check(!strcmp(text_of(card, "next_model"), "Qwen Next"), "next model passed through as printable ASCII");
    check(is_null(card, "decode_tok_s") && is_null(card, "model") &&
              cJSON_GetArraySize(cJSON_GetObjectItem(card, "decode_history")) == 0, "offline has no readings");
    cJSON_Delete(card);

    card = card_from("{\"loaded\":false,\"loading\":false,\"model\":null}", NULL);
    check(card && strcmp(state(card), "unloaded") == 0, "unloaded when Basalt has no model");
    cJSON_Delete(card);

    card = card_from("{\"loaded\":false,\"loading\":true,\"percent\":42.25,\"model\":\"Qwen\"}", NULL);
    check(card && strcmp(state(card), "loading") == 0 && num(card, "load_percent") == 42.3, "loading percent");
    cJSON_Delete(card);

    card = card_with_slots(LOADED, GENERATING, SLOTS);
    check(card && strcmp(state(card), "generating") == 0, "generating state");
    check(num(card, "decode_tok_s") == 128.7 && cJSON_IsTrue(cJSON_GetObjectItem(card, "decode_live")), "live decode");
    /* not reading, so prefill falls back to the newest request with >= 512 new tokens: 26000 / 2.6 s */
    check(num(card, "prefill_tok_s") == 10000 && cJSON_IsFalse(cJSON_GetObjectItem(card, "prefill_live")),
          "last real prefill read");
    check(num(card, "ttft_s") == 0.4 && num(card, "slots_active") == 2 && num(card, "slots_total") == 4 &&
              num(card, "queued") == 1, "slots and ttft");
    check(num(card, "context_tokens") == 1024 && num(card, "context_max") == 262144, "context");
    check(cJSON_GetArraySize(cJSON_GetObjectItem(card, "decode_history")) == 3, "history copied");
    check(cJSON_IsNull(cJSON_GetObjectItem(card, "phase")), "phase only with one running slot");
    check(num(card, "best_decode_tok_s") == 267.9, "best decode");
    {
        const cJSON *slots = cJSON_GetObjectItem(card, "slots");
        const cJSON *s0 = cJSON_GetArrayItem(slots, 0), *s1 = cJSON_GetArrayItem(slots, 1);
        const cJSON *s2 = cJSON_GetArrayItem(slots, 2), *s3 = cJSON_GetArrayItem(slots, 3);
        check(cJSON_GetArraySize(slots) == 4, "at most four slots");
        check(!strcmp(text_of(s0, "state"), "decoding") && num(s0, "tok_s") == 128.4 &&
                  cJSON_IsTrue(cJSON_GetObjectItem(s0, "tok_s_live")) && num(s0, "ctx_used") == 1024 &&
                  num(s0, "n_ctx") == 262144, "decoding slot");
        /* slot 1 has no request of its own yet; reading is not a decode rate */
        check(!strcmp(text_of(s1, "state"), "reading") && is_null(s1, "tok_s") &&
                  cJSON_IsFalse(cJSON_GetObjectItem(s1, "tok_s_live")), "reading slot");
        check(!strcmp(text_of(s2, "state"), "idle") && num(s2, "tok_s") == 70 &&
                  cJSON_IsFalse(cJSON_GetObjectItem(s2, "tok_s_live")), "idle slot shows its last request");
        check(is_null(s3, "tok_s") && num(s3, "ctx_used") == 0, "unused slot");
    }
    {
        const cJSON *experts = cJSON_GetObjectItem(card, "experts");
        const char *cells = cJSON_GetStringValue(cJSON_GetObjectItem(experts, "cells"));
        const char *heat = cJSON_GetStringValue(cJSON_GetObjectItem(experts, "heat"));
        /* vram = 0.8 * 0.9, cpu = 0.2 * 0.9; tier 2 with a lookup gets +4, VRAM and peer never do */
        check(num(experts, "vram") == 72 && num(experts, "peer") == 10 && num(experts, "cpu") == 18 &&
                  is_null(experts, "ssd") && num(experts, "held") == 6000, "expert split");
        check(cells && strcmp(cells, "0261") == 0, "expert cells");
        check(heat && strcmp(heat, "0691") == 0, "expert heat");
    }
    cJSON_Delete(card);

    card = card_from(LOADED, "{\"live\":{\"state\":\"idle\"},\"requests\":[{\"decode_tok_s\":55}],"
                             "\"models\":[{\"status\":{\"value\":\"loaded\"},\"asleep\":true}]}");
    check(card && strcmp(state(card), "asleep") == 0 && is_null(card, "decode_tok_s"), "asleep hides speeds");
    cJSON_Delete(card);

    card = card_from(LOADED, "{\"live\":{\"state\":\"Weird State!\",\"tok_s\":9},\"requests\":[{\"decode_tok_s\":55}]}");
    check(card && strcmp(state(card), "idle") == 0 && num(card, "decode_tok_s") == 55 &&
              cJSON_IsFalse(cJSON_GetObjectItem(card, "decode_live")), "unknown state falls back to idle, last decode");
    cJSON_Delete(card);

    card = card_from(LOADED, "{\"live\":{\"state\":\"generating\",\"phase\":\"answering\",\"slots\":{\"active\":1}}}");
    check(card && strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(card, "phase")), "answering") == 0 &&
              cJSON_IsNull(cJSON_GetObjectItem(card, "experts")), "phase with one slot, no experts without totals");
    cJSON_Delete(card);

    card = card_from(LOADED, "{\"live\":{\"state\":\"reading\",\"prefill_tok_s_mean\":950.04}}");
    check(card && num(card, "prefill_tok_s") == 950 && cJSON_IsTrue(cJSON_GetObjectItem(card, "prefill_live")),
          "live prefill");
    cJSON_Delete(card);

    printf(failures ? "local_llm_test: %d failure(s)\n" : "local_llm_test: all passed\n", failures);
    return failures != 0;
}
