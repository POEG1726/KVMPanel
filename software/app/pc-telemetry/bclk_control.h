/*
 * bclk_control.h
 * Created on Nov 28, 2026
 * Author: @POEG1726
 */

#ifndef _BCLK_CONTROL_H_
#define _BCLK_CONTROL_H_

#include "bclk_auto.h"
#include "telemetry.h"

typedef struct {
    SitPolicy policy;
    BclkAutoConfig automatic;
} BclkSettings;

typedef struct {
    BclkSettings settings;
    SitStatus clock;
    SitResult last_result;
    ULONGLONG checked_ms;
    double fch_mhz;
    unsigned last_target;
    bool busy, monitoring, armed, automatic, protection, log_failed;
} BclkView;

typedef enum { BCLK_SET, BCLK_RAISE, BCLK_LOWER } BclkAction;

/** Start the Windows worker without opening any low-level providers. */
bool bclk_control_start(void);

/** Cancel pending changes and wait for an active operation to finish recovery. */
void bclk_control_close(void);

/** Publish samples already read by the collector. */
void bclk_control_sample(const Sample *sample);

/** Copy the current view without touching hardware. */
BclkView bclk_control_view(void);

/** Format only cached, timestamped status for USB requests. */
HostBclk bclk_control_host_status(void);

/** Enable or stop read-only monitoring for this session. */
bool bclk_control_monitor(bool enable);

/** Save numeric preferences and apply session-only write and automatic permissions. */
SitError bclk_control_configure(const BclkSettings *settings, bool arm, bool automatic);

/** Revoke local write and automatic permissions immediately. */
void bclk_control_disarm(void);

/** Queue a local action for the dedicated clock worker. */
SitError bclk_control_request(BclkAction action, unsigned target);

/** Return the stable identifier for a controller result. */
const char *bclk_error_name(SitError error);

#endif // _BCLK_CONTROL_H_
