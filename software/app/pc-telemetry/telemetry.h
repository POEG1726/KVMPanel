/*
 * telemetry.h
 * Created on Nov 23, 2026
 * Author: @POEG1726
 */

#ifndef _TELEMETRY_H_
#define _TELEMETRY_H_

#include <windows.h>
#include <stdint.h>
#include "host_agent.h"

enum {
    CPU = 1, MEMORY = 2, GPU = 4, JUNCTION = 8, NETWORK = 16,
    STORAGE = 32, TUNING = 64, HOTSPOT = 128, ALL_GROUPS = 255,
    PROBE_ALL_PMIC_RAILS = 256,
    MIN_INTERVAL = 250, MAX_INTERVAL = 60000, DEFAULT_INTERVAL = 1000,
    MAX_METRICS = 768, ID_SIZE = 48, LABEL_SIZE = 104,
};

typedef struct {
    char id[ID_SIZE];
    char label[LABEL_SIZE];
    double value;
    unsigned last_seen;
} Metric;

typedef struct {
    unsigned count;
    unsigned available;
    unsigned sequence;
    unsigned device_scan;
    unsigned junctions;
    unsigned hotspots;
    BOOL hotspot_access_denied;
    BOOL ryzen_access_denied;
    Metric metrics[MAX_METRICS];
} Sample;

typedef struct Sources Sources;
typedef struct Usb Usb;
typedef struct Radeon Radeon;
typedef struct Pawn Pawn;
typedef struct Ryzen Ryzen;
typedef struct Ddr5 Ddr5;
typedef enum { USB_OK, USB_INTERRUPTED, USB_LOST } UsbResult;

/** Begin a reading cycle while preserving the known metric IDs. */
void sample_begin(Sample *sample, BOOL reset);
void sample_end(Sample *sample);

/** Store a reading under a stable ID. A non-finite value means unavailable. */
void metric_put(Sample *sample, const char *id, const char *label, double value);
void device_metric(Sample *sample, const char *kind, uint64_t device,
                   const char *field, const wchar_t *label, double value);
void metric_device_seen(Sample *sample, const char *kind, uint64_t device);
uint64_t identity(const void *data, size_t size);

/** Create and sample reusable Windows sensor providers. */
Sources *sources_open(void);
void sources_sample(Sources *sources, Sample *sample, unsigned groups);
void sources_close(Sources *sources);

/** Read supported Radeon sensors via the installed AMD display driver. */
Radeon *radeon_open(void);
void radeon_sample(Radeon *radeon, Sample *sample, unsigned groups);
void radeon_close(Radeon *radeon);

/** Open an official signed PawnIO module from the collector directory. */
Pawn *pawn_open(const wchar_t *name, BOOL *access_denied);
BOOL pawn_read(Pawn *pawn, const char *operation, const ULONG64 *in, SIZE_T in_count,
               ULONG64 *out, SIZE_T out_count);
void pawn_close(Pawn *pawn);
double hotspot_read(Pawn *pawn, unsigned bus, unsigned device, unsigned function);

/** Read hardware telemetry from a recognized Ryzen PM table. */
Ryzen *ryzen_open(BOOL *access_denied);
void ryzen_sample(Ryzen *ryzen, Sample *sample, unsigned groups);
void ryzen_close(Ryzen *ryzen);
BOOL bclk_supported(void);
HMODULE bclk_open_inpout(void);
double bclk_read(void);

/** Read DDR5 SPD hub temperatures through a supported SMBus controller. */
Ddr5 *ddr5_open(void);
void ddr5_sample(Ddr5 *ddr5, Sample *sample, BOOL probe);
void ddr5_close(Ddr5 *ddr5);

/** Discover and update the KVMPanel HID collection. */
Usb *usb_open(void);
DEVINST usb_parent(const Usb *usb);
UsbResult usb_send(Usb *usb, const Sample *sample, BOOL send_labels, HANDLE interrupt);
HANDLE usb_input_event(const Usb *usb);
void usb_configure(Usb *usb, uint64_t session, unsigned interval, BOOL clipboard);
ULONGLONG usb_announcement_deadline(const Usb *usb);
UsbResult usb_announce(Usb *usb, HANDLE interrupt);
UsbResult usb_service_agent(Usb *usb, const HostSettings *settings, HANDLE interrupt);

/** Exchange one PC-initiated configuration request on the existing HID reports. */
UsbResult usb_companion_rpc(Usb *usb, const char *request, char reply[HOST_REPLY_LIMIT + 1],
                            HANDLE interrupt, DWORD timeout);
void usb_close(Usb *usb);

#endif
