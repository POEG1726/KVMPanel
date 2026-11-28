/*
 * bclk_auto.c
 * Created on Nov 28, 2026
 * Author: @POEG1726
 */

#include "bclk_auto.h"
#include <math.h>

bool bclk_auto_valid(const BclkAutoConfig *config, const SitPolicy *policy)
{
    return config->base >= policy->low && config->base <= config->middle &&
           config->middle <= config->high && config->high <= policy->high &&
           config->load_middle > config->hysteresis &&
           config->load_middle < config->load_high && config->load_high <= 100 &&
           config->temperature >= 5 && config->temperature <= 115 &&
           config->power >= 5 && config->power <= 500 &&
           config->dwell_seconds >= 1 && config->dwell_seconds <= 3600;
}

bool bclk_auto_protected(const BclkAutoConfig *config, BclkReadings readings,
                         uint64_t now, bool latched)
{
    return readings.sampled_ms == 0 || now - readings.sampled_ms > BCLK_AUTO_FRESH_MS ||
           !isfinite(readings.load) || !isfinite(readings.temperature) || !isfinite(readings.power) ||
           readings.temperature >= (double)config->temperature - (latched ? 3 : 0) ||
           readings.power >= (double)config->power - (latched ? 5 : 0);
}

unsigned bclk_auto_target(const BclkAutoConfig *config, BclkReadings readings, bool protected,
                          unsigned current, uint64_t elapsed_ms)
{
    if (protected)
        return current == config->base ? 0 : config->base;
    if (elapsed_ms < config->dwell_seconds * UINT64_C(1000))
        return 0;
    const unsigned middle_on = config->load_middle, high_on = config->load_high;
    const unsigned middle_off = middle_on - config->hysteresis;
    const unsigned high_off = high_on - config->hysteresis;
    unsigned target = config->base;
    if (readings.load >= high_on || (current >= config->high && readings.load >= high_off))
        target = config->high;
    else if (readings.load >= middle_on || (current >= config->middle && readings.load >= middle_off))
        target = config->middle;
    return current == target ? 0 : target;
}
