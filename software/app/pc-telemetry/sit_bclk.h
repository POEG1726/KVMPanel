/*
 * sit_bclk.h
 * Created on Nov 28, 2026
 * Author: @POEG1726
 */

#ifndef _SIT_BCLK_H_
#define _SIT_BCLK_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { SIT_BCLK_MIN = 9500, SIT_BCLK_MAX = 10500, SIT_BCLK_BASE = 10000,
       SIT_BCLK_STEP = 10, SIT_BCLK_DELAY_MS = 100 };

typedef enum {
    SIT_OK, SIT_UNSUPPORTED, SIT_DISABLED, SIT_LOCKED, SIT_IO, SIT_BUSY, SIT_TIMEOUT,
    SIT_EC_STATUS, SIT_ID, SIT_ECLK, SIT_WINDOW, SIT_RANGE, SIT_VERIFY, SIT_CANCELLED,
    SIT_NOT_DIVIDER_MODE,
} SitError;

typedef enum { SIT_NO_ROLLBACK, SIT_RESTORED, SIT_RESTORE_FAILED } SitRecovery;

typedef struct {
    void *context;
    bool (*lock)(void *, unsigned timeout_ms);
    void (*unlock)(void *);
    bool (*read)(void *, uint16_t port, uint8_t *);
    bool (*write)(void *, uint16_t port, uint8_t);
    bool (*prepare_ec)(void *);
    void (*delay)(void *, unsigned milliseconds);
    bool (*cancelled)(void *);
    bool (*cpu_route)(void *);
} SitPorts;

typedef struct {
    SitPorts ports;
    bool supported;
    uint16_t bar;
    uint8_t ec_status;
} SitBclk;

typedef struct {
    bool cmos_valid, eclk1, write_route, id_valid, word_valid, divider_valid;
    uint8_t id[2], ec_status;
    uint32_t word; /* Raw divider image. Only word_valid permits interpreting it as CPU BCLK. */
    SitError error;
} SitStatus;

typedef struct {
    bool allowed, ramp;
    unsigned low, high, step, delay_ms;
} SitPolicy;

typedef struct {
    SitError error;
    SitRecovery recovery;
    SitStatus status;
} SitResult;

/** Match the documented board and BIOS profile from SMBIOS Type 2 and Type 0. */
bool sit_board_matches(const char *manufacturer, const char *board, const char *bios);

/** Validate the complete formatted structures and string sets in a raw SMBIOS table. */
bool sit_smbios_matches(const uint8_t *table, size_t size);

/** Convert integer hundredths of MHz to the SiTime divider image. */
bool sit_encode(unsigned raw, uint32_t *word);

/** Convert a divider image to nominal MHz, or zero if invalid. */
double sit_mhz(uint32_t word);

/** Validate the user-configurable range and ramp parameters. */
bool sit_policy_valid(const SitPolicy *policy);

/** Read status without writing any SiTime logical register. */
SitStatus sit_probe(SitBclk *clock);

/** Set the CPU divider and verify it after each step. On error, try to restore the initial image. */
SitResult sit_set(SitBclk *clock, const SitPolicy *policy, unsigned target);

#endif // _SIT_BCLK_H_
