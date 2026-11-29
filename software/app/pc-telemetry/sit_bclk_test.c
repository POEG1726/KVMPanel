/*
 * sit_bclk_test.c
 * Created on Nov 28, 2026
 * Author: @POEG1726
 */

#include "sit_bclk.h"
#include "bclk_auto.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #test); return false; } } while (0)

typedef struct {
    uint8_t protocol, command, value;
} Packet;

typedef struct {
    uint16_t address;
    bool write;
    uint8_t value;
} Operation;

typedef struct {
    uint8_t index, logical_high, logical_low, cmos_index, cmos, ec_bank, ec_index;
    uint8_t ec[256], chip[256], regs[8], reg_values[8];
    unsigned reg_count, pending, opens, lock_attempts, lock_timeout, delay_count;
    unsigned commits, corrupt_commit, fail_commit, cancel_commit, reject_lock, inject_status;
    unsigned inject_trigger, accesses, packets, operations;
    uint8_t select_on_ramp;
    bool held, invalid, sio, rtc_route, ec_busy, never_complete, ramp_wait, ignore_cpu_select;
    Packet trace[1024];
    Operation calls[320];
} Device;

static void init(Device *d)
{
    *d = (Device){.ec_bank = 0xff, .cmos = 0x18, .rtc_route = true};
    d->chip[8] = 0x55;
    d->chip[9] = 0x91;
    d->chip[0x20] = 0xfd;
    d->chip[0x23] = 0x04;
    d->chip[0x1e] = 0x32;
}

static bool lock(void *context, unsigned timeout)
{
    Device *d = context;
    if (d->held)
        d->invalid = true;
    d->lock_timeout = timeout;
    return (d->held = ++d->lock_attempts != d->reject_lock);
}

static void unlock(void *context)
{
    Device *d = context;
    if (!d->held || d->ec_bank != 0xff || d->sio)
        d->invalid = true;
    d->held = false;
}

static bool prepare(void *context)
{
    Device *d = context;
    return d->held && d->sio;
}

static void delay(void *context, unsigned ms)
{
    Device *d = context;
    if (ms == 50)
        ++d->delay_count;
    if (ms == 25) {
        d->ramp_wait = true;
        if (d->select_on_ramp)
            d->chip[0x20] = d->select_on_ramp;
    }
}

static bool route(void *context)
{
    Device *d = context;
    return d->held && d->rtc_route;
}

static bool cancelled(void *context)
{
    Device *d = context;
    return d->ramp_wait && d->cancel_commit && d->commits >= d->cancel_commit;
}

static bool read_port(void *context, uint16_t port, uint8_t *value)
{
    Device *d = context;
    ++d->accesses;
    if (!d->held)
        return !(d->invalid = true);
    switch (port) {
    case 0x4f:
        if (!d->sio)
            return false;
        switch (d->index) {
        case 0x20: *value = 0xd5; break;
        case 0x21: *value = 0x92; break;
        case 0xec: *value = 0x01; break;
        case 0x60: *value = 0x0a; break;
        case 0x61: *value = 0x20; break;
        default: return false;
        }
        break;
    case 0x73:
        if (d->cmos_index != 0xca)
            return false;
        *value = d->cmos;
        break;
    case 0xa24: *value = d->ec_bank; break;
    case 0xa25: *value = d->ec_index; break;
    case 0xa26:
        if (d->ec_bank != 4)
            return false;
        if (d->ec_index == 0x60) {
            if (d->reg_count == 0 && d->pending && !d->never_complete && --d->pending == 0)
                d->ec[0x60] &= (uint8_t)~0xc0;
            if (d->ec_busy) {
                *value = 0x40;
                break;
            }
        }
        *value = d->ec[d->ec_index];
        break;
    default: return false;
    }
    return true;
}

/** Validate the complete EC programming sequence at the instant 60.START is written. */
static bool trigger(Device *d, uint8_t control)
{
    const uint8_t protocol = d->ec[0x63], command = d->ec[0x66];
    const bool read = protocol == 0x82;
    const uint8_t expected[] = {0x60, 0x60, 0x63, 0x65, 0x66, read ? 0x60 : 0x70};
    if ((!read && protocol != 2) || d->reg_count != sizeof(expected) ||
        memcmp(expected, d->regs, sizeof(expected)) != 0 ||
        (d->reg_values[0] & ~0x08) != 0x40 || d->reg_values[1] != 0x40 ||
        d->ec[0x65] != 0xd2 || control != (read ? 0xc8 : 0xc0) ||
        (read && (command != 0xd2 || d->reg_values[5] != 0x48)) ||
        d->packets >= sizeof(d->trace) / sizeof(d->trace[0]))
        return !(d->invalid = true);
    d->reg_count = 0;
    d->pending = 2;
    const uint8_t value = d->ec[0x70];
    d->trace[d->packets++] = (Packet){protocol, command, read ? 0 : value};
    d->ec[3] = d->inject_status && (!d->inject_trigger || d->inject_trigger == d->packets)
             ? (uint8_t)d->inject_status : 0;
    if (d->ec[3] != 0)
        return true;
    switch (command) {
    case 0xd0: d->logical_high = value; break;
    case 0xd1: d->logical_low = value; break;
    case 0xd2: {
        const uint8_t address = d->logical_low;
        if (d->logical_high || d->operations >= sizeof(d->calls) / sizeof(d->calls[0]))
            return false;
        d->calls[d->operations++] = (Operation){address, !read, read ? d->chip[address] : value};
        if (read)
            d->ec[0xb0] = d->chip[address];
        else if (address != 0x20 || value != 0x7d || !d->ignore_cpu_select) {
            if (address >= 0x1b && address <= 0x1e && (d->chip[0x20] & 0x40) == 0)
                return !(d->invalid = true);
            d->chip[address] = value;
        }
        if (!read && address == 0x23 && (value & 0x10)) {
            ++d->commits;
            if (d->commits == d->corrupt_commit)
                d->chip[0x1b] ^= 1;
            if (d->commits == d->fail_commit)
                d->ec[3] = 0x11;
        }
        break;
    }
    default: return false;
    }
    return true;
}

static bool write_port(void *context, uint16_t port, uint8_t value)
{
    Device *d = context;
    ++d->accesses;
    if (!d->held)
        return !(d->invalid = true);
    switch (port) {
    case 0x4e:
        if (value == 0x87 && ++d->opens == 2)
            d->sio = true;
        if (value == 0xaa)
            d->sio = false;
        d->index = value;
        break;
    case 0x4f:
        if (!d->sio || d->index != 7 || value != 0x0b)
            return false;
        break;
    case 0x72: d->cmos_index = value; break;
    case 0xa24: d->ec_bank = value; break;
    case 0xa25: d->ec_index = value; break;
    case 0xa26:
        if (d->ec_bank != 4)
            return false;
        d->ec[d->ec_index] = value;
        if (d->ec_index == 0x60 && (value & 0x80))
            return trigger(d, value);
        if (d->reg_count >= sizeof(d->regs))
            return false;
        d->regs[d->reg_count] = d->ec_index;
        d->reg_values[d->reg_count++] = value;
        break;
    default: return false;
    }
    return true;
}

static SitBclk clock_for(Device *d)
{
    return (SitBclk){.ports = {d, lock, unlock, read_port, write_port, prepare,
                              delay, cancelled, route}, .supported = true};
}

static const SitPolicy policy = {
    .allowed = true, .low = SIT_BCLK_MIN, .high = SIT_BCLK_MAX,
    .step = SIT_BCLK_STEP, .delay_ms = SIT_BCLK_DELAY_MS,
};

static bool encoding(void)
{
    uint32_t word;
    CHECK(sit_encode(10000, &word) && word == 0x32000000);
    CHECK(sit_encode(10100, &word) && word == 0x3181446d);
    CHECK(!sit_encode(0, &word) && !sit_encode(65536, &word));
    for (unsigned raw = 9500; raw <= 10500; ++raw) {
        CHECK(sit_encode(raw, &word));
        CHECK((unsigned)(sit_mhz(word) * 100 + 0.5) == raw);
    }
    return true;
}

static bool identification(void)
{
    CHECK(sit_board_matches("MSI", "MS-7E92", "5.A12"));
    CHECK(!sit_board_matches("MSI", "MS-7E92", "1.A33"));
    CHECK(!sit_board_matches("MSI", "MS-7E99", "5.A12"));
    const char table[] =
        "\x00\x06\0\0\x01\x02" "AMI\0" "5.A12\0\0"
        "\x02\x06\0\0\x01\x02" "Micro-Star International Co., Ltd.\0" "MS-7E92\0\0"
        "\x7f\x04\0\0\0\0";
    CHECK(sit_smbios_matches((const uint8_t *)table, sizeof(table) - 1));
    CHECK(!sit_smbios_matches((const uint8_t *)table, sizeof(table) - 2));
    Device d;
    init(&d);
    SitBclk clock = clock_for(&d);
    SitStatus status = sit_probe(&clock);
    CHECK(status.word_valid && status.eclk1 && status.id_valid && status.word == 0x32000000);
    CHECK(d.commits == 0 && d.opens == 2 && !d.invalid && !d.held);
    for (unsigned i = 0; i < d.operations; ++i)
        CHECK(!d.calls[i].write);
    d.chip[9] = 0xff;
    CHECK(sit_set(&clock, &policy, 10100).error == SIT_ID && d.commits == 0);
    d.chip[9] = 0x91;
    d.cmos = 0x08;
    CHECK(sit_set(&clock, &policy, 10100).error == SIT_ECLK && d.commits == 0);
    d.cmos = 0x10;
    CHECK(sit_set(&clock, &policy, 10100).error == SIT_ECLK && d.commits == 0);
    d.cmos = 0x18;
    d.rtc_route = false;
    CHECK(sit_set(&clock, &policy, 10100).error == SIT_ECLK && d.commits == 0);
    d.chip[0x20] = 0x3d;
    CHECK(sit_probe(&clock).error == SIT_WINDOW && d.commits == 0);
    return true;
}

static bool protections(void)
{
    Device d;
    init(&d);
    SitBclk clock = clock_for(&d);
    clock.supported = false;
    CHECK(sit_set(&clock, &policy, 10100).error == SIT_UNSUPPORTED && d.accesses == 0);
    clock.supported = true;
    SitPolicy off = policy;
    off.allowed = false;
    CHECK(sit_set(&clock, &off, 10100).error == SIT_DISABLED && d.accesses == 0);
    CHECK(sit_set(&clock, &policy, 9499).error == SIT_RANGE && d.accesses == 0);
    CHECK(sit_set(&clock, &policy, 10501).error == SIT_RANGE && d.accesses == 0);
    d.reject_lock = 1;
    CHECK(sit_set(&clock, &policy, 10100).error == SIT_LOCKED && d.accesses == 0);
    CHECK(d.lock_timeout == 1000 && !d.held);
    d.ec_busy = true;
    CHECK(sit_set(&clock, &policy, 10100).error == SIT_BUSY && d.packets == 0 && !d.held);
    d.ec_busy = false;
    d.never_complete = true;
    CHECK(sit_set(&clock, &policy, 10100).error == SIT_TIMEOUT && d.packets == 1 && !d.held);
    init(&d);
    clock = clock_for(&d);
    d.inject_status = 0x11;
    CHECK(sit_set(&clock, &policy, 10100).error == SIT_EC_STATUS && d.packets == 3 && !d.held);
    init(&d);
    clock = clock_for(&d);
    d.inject_status = 0x11;
    d.inject_trigger = 2;
    CHECK(sit_set(&clock, &policy, 10100).error == SIT_OK && d.commits == 1 && !d.held);
    return true;
}

static bool sequence(void)
{
    Device d;
    init(&d);
    SitBclk clock = clock_for(&d);
    const SitResult result = sit_set(&clock, &policy, 10100);
    CHECK(result.error == SIT_OK && result.status.word == 0x3181446d && result.status.word_valid);
    const Operation expected[] = {
        {8,false,0x55}, {9,false,0x91},
        {0x20,false,0xfd}, {0x20,true,0x7d}, {0x20,false,0x7d}, {0x20,true,0x7d}, {0x20,false,0x7d},
        {0x1b,false,0}, {0x1c,false,0}, {0x1d,false,0}, {0x1e,false,0x32},
        {0x1b,true,0x6d}, {0x1c,true,0x44}, {0x1d,true,0x81}, {0x1e,true,0x31},
        {0x20,false,0x7d}, {0x20,true,0xfd}, {0x23,false,0x04}, {0x23,true,0x14},
        {0x20,false,0xfd},
        {0x1b,false,0x6d}, {0x1c,false,0x44}, {0x1d,false,0x81}, {0x1e,false,0x31},
        {0x20,false,0xfd},
    };
    CHECK(d.operations == sizeof(expected) / sizeof(expected[0]));
    CHECK(d.packets == d.operations * 3 && d.delay_count == d.packets);
    for (unsigned i = 0; i < d.operations; ++i) {
        CHECK(d.calls[i].address == expected[i].address && d.calls[i].write == expected[i].write &&
              d.calls[i].value == expected[i].value);
        const Packet *p = &d.trace[i * 3];
        CHECK(p[0].protocol == 2 && p[0].command == 0xd0 && p[0].value == 0);
        CHECK(p[1].protocol == 2 && p[1].command == 0xd1 && p[1].value == expected[i].address);
        CHECK(p[2].command == 0xd2 && p[2].protocol == (expected[i].write ? 2 : 0x82));
    }
    CHECK(d.lock_attempts == 1 && !d.invalid && !d.held);
    CHECK(sit_set(&clock, &policy, 10100).error == SIT_OK && d.commits == 1);

    init(&d);
    clock = clock_for(&d);
    d.chip[0x20] = 0x3d;
    d.ignore_cpu_select = true;
    const SitResult rejected = sit_set(&clock, &policy, 10100);
    CHECK(rejected.error == SIT_VERIFY && rejected.recovery == SIT_RESTORED && !d.invalid);
    CHECK(d.chip[0x20] == 0x3d && d.commits == 0);
    for (unsigned i = 0; i < d.operations; ++i)
        CHECK(!d.calls[i].write || d.calls[i].address == 0x20);
    return true;
}

static bool rollback(void)
{
    Device d;
    init(&d);
    SitBclk clock = clock_for(&d);
    d.corrupt_commit = 1;
    SitResult result = sit_set(&clock, &policy, 10100);
    CHECK(result.error == SIT_VERIFY && result.recovery == SIT_RESTORED);
    CHECK(result.status.word_valid && result.status.word == 0x32000000);
    CHECK(d.commits == 2 && d.chip[0x20] == 0xfd && !d.held && !d.invalid);

    SitPolicy ramp = policy;
    ramp.ramp = true;
    init(&d);
    clock = clock_for(&d);
    d.fail_commit = 2;
    result = sit_set(&clock, &ramp, 10030);
    CHECK(result.error == SIT_EC_STATUS && result.recovery == SIT_RESTORED);
    CHECK(result.status.ec_status == 0x11 && result.status.word == 0x32000000);
    CHECK(d.commits == 3 && d.lock_attempts == 2 && !d.held && !d.invalid);

    init(&d);
    clock = clock_for(&d);
    d.cancel_commit = 1;
    d.reject_lock = 2;
    result = sit_set(&clock, &ramp, 10030);
    CHECK(result.error == SIT_CANCELLED && result.recovery == SIT_RESTORE_FAILED);
    CHECK(!result.status.word_valid && d.commits == 1 && !d.held);

    init(&d);
    clock = clock_for(&d);
    result = sit_set(&clock, &ramp, 10025);
    CHECK(result.error == SIT_OK && d.commits == 3 && d.lock_attempts == 3);
    CHECK((unsigned)(sit_mhz(result.status.word) * 100 + 0.5) == 10025);
    return true;
}

static bool direct_oc_mode(void)
{
    Device d;
    const uint8_t selectors[] = {0xc8, 0x88};
    for (size_t i = 0; i < sizeof(selectors); ++i) {
        init(&d);
        d.chip[0x20] = selectors[i];
        d.chip[0x23] = 0;
        d.chip[0x14] = 0x48;
        d.chip[0x15] = 0x03;
        SitBclk clock = clock_for(&d);
        const SitStatus status = sit_probe(&clock);
        CHECK(status.error == SIT_NOT_DIVIDER_MODE && !status.word_valid);
        CHECK(status.id_valid && status.eclk1 && status.write_route);
        CHECK(status.divider_valid == (selectors[i] == 0xc8));
        if (status.divider_valid)
            CHECK(status.word == 0x32000000);
        const unsigned previous = d.operations;
        const SitResult result = sit_set(&clock, &policy, 10100);
        CHECK(result.error == SIT_NOT_DIVIDER_MODE && result.status.error == result.error);
        CHECK(!result.status.word_valid && result.recovery == SIT_NO_ROLLBACK);
        CHECK(d.operations == previous + 3 && d.chip[0x20] == selectors[i]);
        CHECK(d.commits == 0 && !d.held && !d.invalid);
        for (unsigned j = 0; j < d.operations; ++j)
            CHECK(!d.calls[j].write);
    }

    for (unsigned cancel_after_step = 0; cancel_after_step <= 1; ++cancel_after_step) {
        init(&d);
        d.select_on_ramp = 0xc8;
        d.cancel_commit = cancel_after_step;
        SitBclk clock = clock_for(&d);
        SitPolicy ramp = policy;
        ramp.ramp = true;
        const SitResult result = sit_set(&clock, &ramp, 10030);
        CHECK(result.error == (cancel_after_step ? SIT_CANCELLED : SIT_NOT_DIVIDER_MODE));
        CHECK(result.recovery == SIT_RESTORE_FAILED);
        CHECK(!result.status.word_valid && d.commits == 1 && d.chip[0x20] == 0xc8 && !d.held);
        bool first_commit = false;
        for (unsigned i = 0; i < d.operations; ++i) {
            CHECK(!first_commit || !d.calls[i].write);
            if (d.calls[i].address == 0x23 && d.calls[i].write)
                first_commit = true;
        }
    }
    return true;
}

static bool automatic(void)
{
    const BclkAutoConfig config = {
        .base = 10000, .middle = 10050, .high = 10100, .load_middle = 40, .load_high = 75,
        .hysteresis = 8, .temperature = 80, .power = 150, .dwell_seconds = 20,
    };
    BclkReadings readings = {.load = 80, .temperature = 76, .power = 130, .sampled_ms = 100};
    CHECK(bclk_auto_valid(&config, &policy));
    CHECK(!bclk_auto_protected(&config, readings, 200, false));
    CHECK(bclk_auto_protected(&config, readings, 7000, false));
    CHECK(bclk_auto_target(&config, readings, false, 10000, 19999) == 0);
    CHECK(bclk_auto_target(&config, readings, false, 10000, 20000) == 10100);
    readings.load = 70;
    CHECK(bclk_auto_target(&config, readings, false, 10100, 20000) == 0);
    CHECK(bclk_auto_target(&config, readings, false, 10000, 20000) == 10050);
    readings.load = 31;
    CHECK(bclk_auto_target(&config, readings, false, 10050, 20000) == 10000);
    readings.temperature = 80;
    CHECK(bclk_auto_protected(&config, readings, 200, false));
    CHECK(bclk_auto_target(&config, readings, true, 10100, 1) == 10000);
    readings.temperature = 78;
    CHECK(!bclk_auto_protected(&config, readings, 200, false));
    CHECK(bclk_auto_protected(&config, readings, 200, true));
    readings.temperature = 76;
    readings.power = 149;
    CHECK(!bclk_auto_protected(&config, readings, 200, false));
    CHECK(bclk_auto_protected(&config, readings, 200, true));
    readings.power = NAN;
    CHECK(bclk_auto_protected(&config, readings, 200, false));
    return true;
}

int main(void)
{
    if (!encoding() || !identification() || !protections() || !sequence() || !rollback() || !direct_oc_mode() || !automatic())
        return 1;
    puts("SiTime simulated port tests passed.");
    return 0;
}
