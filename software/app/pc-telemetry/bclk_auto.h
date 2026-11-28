/*
 * bclk_auto.h
 * Created on Nov 28, 2026
 * Author: @POEG1726
 */

#ifndef _BCLK_AUTO_H_
#define _BCLK_AUTO_H_

#include "sit_bclk.h"

enum { BCLK_AUTO_FRESH_MS = 6000, BCLK_AUTO_POLL_MS = 5000 };

typedef struct {
    unsigned base, middle, high;
    unsigned load_middle, load_high, hysteresis;
    unsigned temperature, power, dwell_seconds;
} BclkAutoConfig;

typedef struct {
    double load, temperature, power;
    uint64_t sampled_ms;
} BclkReadings;

/** Ensure all three presets fit the enabled frequency range. */
bool bclk_auto_valid(const BclkAutoConfig *config, const SitPolicy *policy);

/** Check freshness and protection limits. A latched trip uses the lower release thresholds. */
bool bclk_auto_protected(const BclkAutoConfig *config, BclkReadings readings,
                         uint64_t now, bool latched);

/** Return an absolute target in hundredths of MHz, or zero when holding the current rate. */
unsigned bclk_auto_target(const BclkAutoConfig *config, BclkReadings readings, bool protected,
                          unsigned current, uint64_t elapsed_ms);

#endif // _BCLK_AUTO_H_
