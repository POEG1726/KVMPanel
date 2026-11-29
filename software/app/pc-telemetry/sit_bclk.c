/*
 * sit_bclk.c
 * Created on Nov 28, 2026
 * Author: @POEG1726
 */

#include "sit_bclk.h"
#include <string.h>

enum {
    SIO_INDEX = 0x4e, SIO_DATA = 0x4f, RTC_INDEX = 0x72, RTC_DATA = 0x73,
    EC_BANK = 4, EC_INDEX = 5, EC_DATA = 6,
    EC_ENGINE_BANK = 4, EC_CONTROL = 0x60, EC_PROTOCOL = 0x63, EC_ADDRESS = 0x65,
    EC_COMMAND = 0x66, EC_TX = 0x70, EC_RX = 0xb0, EC_STATUS = 0x03,
    EC_ACTIVE = 0x40, EC_START = 0x80, EC_READ_MODE = 0x08,
    SIT_ADDRESS = 0xd2, SIT_HIGH = 0xd0, SIT_LOW = 0xd1, SIT_DATA = 0xd2,
    SIT_FOD = 0x1b, SIT_SELECT = 0x20, SIT_COMMIT = 0x23,
    CPU_SELECT = 0x7d, CPU_WINDOW = 0x40, SELECT_ARM = 0x80, CPU_APPLY = 0x10,
    DIRECT_OC_CPU = 0xc8, DIRECT_OC_OTHER = 0x88,
};

bool sit_board_matches(const char *manufacturer, const char *board, const char *bios)
{
    return (strcmp(manufacturer, "Micro-Star International Co., Ltd.") == 0 ||
            strcmp(manufacturer, "MSI") == 0) &&
           (strcmp(board, "MS-7E92") == 0 ||
            strcmp(board, "MPG B850M EDGE TI MAX WIFI (MS-7E92)") == 0) &&
           (strcmp(bios, "5.A12") == 0 || strcmp(bios, "5.A.12") == 0 ||
            strcmp(bios, "E7E92AMS.5A12") == 0);
}

static const char *smbios_string(const uint8_t *start, const uint8_t *end, unsigned index)
{
    for (const uint8_t *p = start; index != 0 && p < end; ) {
        if (--index == 0)
            return (const char *)p;
        p += strlen((const char *)p) + 1;
    }
    return "";
}

bool sit_smbios_matches(const uint8_t *table, size_t size)
{
    const char *bios = "", *manufacturer = "", *board = "";
    const uint8_t *end = table + size;
    bool found_bios = false, found_board = false;
    while ((size_t)(end - table) >= 4) {
        const unsigned length = table[1];
        if (length < 4 || (size_t)(end - table) < length + 2u)
            return false;
        const uint8_t *strings = table + length;
        const uint8_t *last = strings;
        while (last + 1 < end && (last[0] != 0 || last[1] != 0))
            ++last;
        if (last + 1 == end)
            return false;
        if (table[0] == 0 && length >= 6) {
            if (found_bios)
                return false;
            found_bios = true;
            bios = smbios_string(strings, last, table[5]);
        } else if (table[0] == 2 && length >= 6) {
            /* Old Type 2 layouts omit Board Type. A modern non-motherboard is ignored. */
            if (length < 14 || table[13] == 0x0a) {
                if (found_board)
                    return false;
                found_board = true;
                manufacturer = smbios_string(strings, last, table[4]);
                board = smbios_string(strings, last, table[5]);
            }
        }
        if (table[0] == 127)
            return found_bios && found_board && sit_board_matches(manufacturer, board, bios);
        table = last + 2;
    }
    return false;
}

bool sit_encode(unsigned raw, uint32_t *word)
{
    if (raw < 1954 || raw > 65535)
        return false;
    const uint32_t integer = 500000u / raw;
    const uint64_t remainder = UINT64_C(5000000000000) / raw - integer * UINT64_C(10000000);
    *word = (integer << 24) | (uint32_t)((remainder << 24) / UINT64_C(10000000));
    return true;
}

double sit_mhz(uint32_t word)
{
    if ((word >> 24) == 0 || word == UINT32_MAX)
        return 0;
    const double frequency = 5000.0 / (word / 16777216.0);
    /* Account for quantization at the endpoints of the setter's raw format. */
    return frequency >= 19.54 && frequency < 655.36 ? frequency : 0;
}

bool sit_policy_valid(const SitPolicy *policy)
{
    uint32_t word;
    return sit_encode(policy->low, &word) && sit_encode(policy->high, &word) &&
           policy->low <= policy->high && policy->step > 0 && policy->step <= 100 &&
           policy->delay_ms <= 60000;
}

static bool port_in(const SitBclk *clock, uint16_t port, uint8_t *data)
{
    return clock->ports.read(clock->ports.context, port, data);
}

static bool port_out(const SitBclk *clock, uint16_t port, uint8_t data)
{
    return clock->ports.write(clock->ports.context, port, data);
}

static void pause_ms(const SitBclk *clock, unsigned ms)
{
    clock->ports.delay(clock->ports.context, ms);
}

static bool sio_read(const SitBclk *clock, uint8_t reg, uint8_t *value)
{
    return port_out(clock, SIO_INDEX, reg) && port_in(clock, SIO_DATA, value);
}

/** Discover the NCT6687D EC BAR under the ISA mutex and exit configuration mode on every path. */
static SitError discover_ec(SitBclk *clock)
{
    if (clock->bar != 0)
        return SIT_OK;
    uint8_t id = 0, revision = 0, variant = 0, high = 0, low = 0;
    bool valid = port_out(clock, SIO_INDEX, 0x87) && port_out(clock, SIO_INDEX, 0x87) &&
                 sio_read(clock, 0x20, &id) && sio_read(clock, 0x21, &revision);
    if (valid && (id != 0xd5 || (revision & 0xf0) != 0x90)) {
        return port_out(clock, SIO_INDEX, 0xaa) ? SIT_UNSUPPORTED : SIT_IO;
    }
    valid = valid && port_out(clock, SIO_INDEX, 0x07) && port_out(clock, SIO_DATA, 0x0b) &&
            sio_read(clock, 0xec, &variant) && (variant & 0x80) == 0;
    /* The signed LPC module registers valid BARs only while Super I/O is unlocked. */
    if (valid && clock->ports.prepare_ec)
        valid = clock->ports.prepare_ec(clock->ports.context);
    valid = valid && port_out(clock, SIO_INDEX, 0x07) && port_out(clock, SIO_DATA, 0x0b) &&
            sio_read(clock, 0x60, &high) && sio_read(clock, 0x61, &low);
    const bool closed = port_out(clock, SIO_INDEX, 0xaa);
    if (!valid || !closed)
        return SIT_IO;
    const uint16_t bar = (uint16_t)((high << 8) | low);
    if (bar < 0x100 || bar > 0xfff8 || (bar & 7) != 0 ||
        (bar >= 0xcf8 && bar <= 0xcff))
        return SIT_UNSUPPORTED;
    clock->bar = bar;
    return SIT_OK;
}

/** Enter bank 4 only if the EC selector is free. Firmware uses FF as the idle bank. */
static SitError ec_access(SitBclk *clock, uint8_t reg, uint8_t *value, bool read)
{
    const uint16_t bank = (uint16_t)(clock->bar + EC_BANK);
    const uint16_t index = (uint16_t)(clock->bar + EC_INDEX);
    const uint16_t data = (uint16_t)(clock->bar + EC_DATA);
    uint8_t echo;
    for (unsigned attempt = 0; ; ++attempt) {
        if (!port_in(clock, bank, &echo))
            return SIT_IO;
        if (echo == 0xff)
            break;
        if (attempt == 9)
            return SIT_BUSY;
        pause_ms(clock, 1);
    }
    const bool ok = port_out(clock, bank, EC_ENGINE_BANK) &&
                    port_in(clock, bank, &echo) && echo == EC_ENGINE_BANK &&
                    port_out(clock, index, reg) && port_in(clock, index, &echo) && echo == reg &&
                    (read ? port_in(clock, data, value)
                          : port_out(clock, data, *value));
    const bool released = port_out(clock, bank, 0xff);
    return ok && released ? SIT_OK : SIT_IO;
}

static SitError ec_write(SitBclk *clock, uint8_t reg, uint8_t value)
{
    return ec_access(clock, reg, &value, false);
}

static SitError ec_idle(SitBclk *clock, uint8_t *control, SitError deadline)
{
    for (unsigned poll = 0; poll < 20; ++poll) {
        SitError error = ec_access(clock, EC_CONTROL, control, true);
        if (error != SIT_OK)
            return error;
        if ((*control & EC_ACTIVE) == 0)
            return SIT_OK;
        pause_ms(clock, 1);
    }
    return deadline;
}

/** Send one SMBus Byte Data operation through the EC bank-4 host engine. */
static SitError ec_byte(SitBclk *clock, uint8_t command, uint8_t *value, bool read)
{
    uint8_t control;
    SitError error = ec_idle(clock, &control, SIT_BUSY);
    if (error != SIT_OK)
        return error;
    const uint8_t mode = control & 0x37;
    error = ec_write(clock, EC_CONTROL, (uint8_t)((control & 0x3f) | EC_ACTIVE));
    if (error == SIT_OK)
        error = ec_write(clock, EC_CONTROL, (uint8_t)(mode | EC_ACTIVE));
    if (error == SIT_OK)
        error = ec_write(clock, EC_PROTOCOL, read ? 0x82 : 0x02);
    if (error == SIT_OK)
        error = ec_write(clock, EC_ADDRESS, SIT_ADDRESS);
    if (error == SIT_OK)
        error = ec_write(clock, EC_COMMAND, command);
    if (error == SIT_OK)
        error = read ? ec_write(clock, EC_CONTROL, (uint8_t)(mode | EC_ACTIVE | EC_READ_MODE))
                     : ec_write(clock, EC_TX, *value);
    if (error == SIT_OK)
        error = ec_write(clock, EC_CONTROL,
                         (uint8_t)(mode | EC_START | EC_ACTIVE | (read ? EC_READ_MODE : 0)));
    if (error == SIT_OK)
        error = ec_idle(clock, &control, SIT_TIMEOUT);
    if (error == SIT_OK)
        error = ec_access(clock, EC_STATUS, &clock->ec_status, true);
    if (error == SIT_OK && clock->ec_status != 0)
        error = SIT_EC_STATUS;
    if (error == SIT_OK && read)
        error = ec_access(clock, EC_RX, value, true);
    return error;
}

/** Keep all three indirect SMBus operations under the caller's bus locks. */
static SitError logical(SitBclk *clock, uint16_t address, uint8_t *value, bool read)
{
    SitError error = SIT_IO;
    bool timed_out = false;
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        uint8_t high = (uint8_t)(address >> 8), low = (uint8_t)address;
        error = ec_byte(clock, SIT_HIGH, &high, false);
        pause_ms(clock, 50);
        if (error == SIT_OK) {
            error = ec_byte(clock, SIT_LOW, &low, false);
            pause_ms(clock, 50);
        }
        if (error == SIT_OK) {
            error = ec_byte(clock, SIT_DATA, value, read);
            pause_ms(clock, 50);
            /* A write whose completion is unclear may have reached the chip. Recover the image. */
            if (!read)
                return error;
        }
        if (error == SIT_OK || error == SIT_IO)
            break;
        timed_out |= error == SIT_TIMEOUT;
    }
    return timed_out && error == SIT_BUSY ? SIT_TIMEOUT : error;
}

static SitError rd(SitBclk *clock, uint16_t address, uint8_t *value)
{
    return logical(clock, address, value, true);
}

static SitError wr(SitBclk *clock, uint16_t address, uint8_t value)
{
    return logical(clock, address, &value, false);
}

static SitError read_word(SitBclk *clock, uint32_t *word)
{
    *word = 0;
    for (unsigned i = 0; i < 4; ++i) {
        uint8_t value;
        const SitError error = rd(clock, (uint16_t)(SIT_FOD + i), &value);
        if (error != SIT_OK)
            return error;
        *word |= (uint32_t)value << (i * 8);
    }
    return SIT_OK;
}

/** CMOS CA bits 3/4 are firmware's SiTime-present and eCLK1 flags on this BIOS. */
static SitError identify(SitBclk *clock, SitStatus *status, bool writing)
{
    uint8_t cmos = 0;
    status->cmos_valid = port_out(clock, RTC_INDEX, 0xca) && port_in(clock, RTC_DATA, &cmos) &&
                         cmos != 0xff;
    status->eclk1 = status->cmos_valid && (cmos & 0x10) != 0;
    status->write_route = status->eclk1 && (cmos & 0x08) != 0 &&
                          clock->ports.cpu_route(clock->ports.context);
    if (writing && !status->write_route)
        return SIT_ECLK;
    SitError error = discover_ec(clock);
    if (error == SIT_OK)
        error = rd(clock, 8, &status->id[0]);
    if (error == SIT_OK)
        error = rd(clock, 9, &status->id[1]);
    status->id_valid = error == SIT_OK && status->id[0] != 0 && status->id[0] != 0xff &&
                       status->id[1] != 0 && status->id[1] != 0xff;
    return error != SIT_OK ? error : status->id_valid ? SIT_OK : SIT_ID;
}

/** Exact SELECT values written by the 5.A12 Direct OC setup routine. */
static bool direct_oc(uint8_t select)
{
    return select == DIRECT_OC_CPU || select == DIRECT_OC_OTHER;
}

/** Keep the raw CPU divider image even when Direct OC makes CPU BCLK unknown. */
static SitError read_cpu(SitBclk *clock, SitStatus *status)
{
    status->word_valid = status->divider_valid = false;
    uint8_t before = 0, after = 0;
    SitError error = rd(clock, SIT_SELECT, &before);
    if (error != SIT_OK)
        return error;
    if (before == 0xff || (before & CPU_WINDOW) == 0)
        return direct_oc(before) ? SIT_NOT_DIVIDER_MODE : SIT_WINDOW;
    error = read_word(clock, &status->word);
    if (error == SIT_OK)
        error = rd(clock, SIT_SELECT, &after);
    status->divider_valid = error == SIT_OK && before == after;
    if (direct_oc(before) || (error == SIT_OK && direct_oc(after)))
        return SIT_NOT_DIVIDER_MODE;
    if (error == SIT_OK && (!status->divider_valid || sit_mhz(status->word) == 0))
        error = SIT_VERIFY;
    status->word_valid = error == SIT_OK;
    return error;
}

SitStatus sit_probe(SitBclk *clock)
{
    SitStatus status = {0};
    if (!clock->supported) {
        status.error = SIT_UNSUPPORTED;
        return status;
    }
    if (!clock->ports.lock(clock->ports.context, 1000)) {
        status.error = SIT_LOCKED;
        return status;
    }
    clock->ec_status = 0;
    status.error = identify(clock, &status, false);
    if (status.error == SIT_OK)
        status.error = read_cpu(clock, &status);
    status.ec_status = clock->ec_status;
    clock->ports.unlock(clock->ports.context);
    return status;
}

/** A silent selector failure must not let divider writes reach the SoC window. */
static SitError select_cpu(SitBclk *clock)
{
    uint8_t select = 0;
    SitError error = wr(clock, SIT_SELECT, CPU_SELECT);
    if (error == SIT_OK)
        error = rd(clock, SIT_SELECT, &select);
    if (error == SIT_OK && select != CPU_SELECT)
        error = SIT_VERIFY;
    return error;
}

/** MSI Center CPU preamble and before-image, including its intervening SELECT read. */
static SitError prepare_cpu(SitBclk *clock, uint8_t *original, bool *changed, uint32_t *word)
{
    uint8_t select = 0;
    SitError error = rd(clock, SIT_SELECT, original);
    if (error != SIT_OK)
        return error;
    if (*original == 0xff)
        return SIT_WINDOW;
    if (direct_oc(*original))
        return SIT_NOT_DIVIDER_MODE;
    *changed = true;
    error = wr(clock, SIT_SELECT, (uint8_t)(*original & ~SELECT_ARM));
    if (error == SIT_OK)
        error = rd(clock, SIT_SELECT, &select);
    if (error == SIT_OK && select != (uint8_t)(*original & ~SELECT_ARM))
        return SIT_VERIFY;
    if (error == SIT_OK)
        error = select_cpu(clock);
    if (error == SIT_OK)
        error = read_word(clock, word);
    if (error == SIT_OK && sit_mhz(*word) == 0)
        error = SIT_VERIFY;
    return error;
}

/** Set the 24-bit fraction low byte first, followed by integer and CPU commit. */
static SitError commit_cpu(SitBclk *clock, uint32_t word)
{
    for (unsigned i = 0; i < 4; ++i) {
        const SitError error = wr(clock, (uint16_t)(SIT_FOD + i), (uint8_t)(word >> (i * 8)));
        if (error != SIT_OK)
            return error;
    }
    uint8_t value;
    SitError error = rd(clock, SIT_SELECT, &value);
    if (error == SIT_OK && value != CPU_SELECT)
        return SIT_VERIFY;
    if (error == SIT_OK)
        error = wr(clock, SIT_SELECT, (uint8_t)(value | SELECT_ARM));
    if (error == SIT_OK)
        error = rd(clock, SIT_COMMIT, &value);
    if (error == SIT_OK)
        error = wr(clock, SIT_COMMIT, (uint8_t)(value | CPU_APPLY));
    return error;
}

/** Roll back from an interrupted preamble or divider update and verify the restored image. */
static bool restore_cpu(SitBclk *clock, const SitStatus *previous, uint8_t original,
                        uint32_t word, bool restore_word, SitStatus *status)
{
    if (identify(clock, status, true) != SIT_OK ||
        memcmp(previous->id, status->id, sizeof(status->id)) != 0)
        return false;
    uint8_t current;
    if (rd(clock, SIT_SELECT, &current) != SIT_OK || direct_oc(current))
        return false;
    if (restore_word) {
        if (current == 0xff || wr(clock, SIT_SELECT, (uint8_t)(current & ~SELECT_ARM)) != SIT_OK ||
            select_cpu(clock) != SIT_OK || commit_cpu(clock, word) != SIT_OK ||
            read_cpu(clock, status) != SIT_OK || status->word != word)
            return false;
    }
    if (!restore_word || original != (CPU_SELECT | SELECT_ARM)) {
        uint8_t select;
        if (wr(clock, SIT_SELECT, original) != SIT_OK ||
            rd(clock, SIT_SELECT, &select) != SIT_OK || select != original)
            return false;
    }
    return true;
}

static bool cancelled(const SitBclk *clock)
{
    return clock->ports.cancelled && clock->ports.cancelled(clock->ports.context);
}

static unsigned next_target(const SitPolicy *policy, uint32_t before, unsigned target)
{
    const unsigned raw = (unsigned)(sit_mhz(before) * 100 + 0.5);
    if (policy->ramp) {
        if (target > raw && target - raw > policy->step)
            return raw + policy->step;
        if (raw > target && raw - target > policy->step)
            return raw - policy->step;
    }
    return target;
}

SitResult sit_set(SitBclk *clock, const SitPolicy *policy, unsigned target)
{
    SitResult result = {0};
    if (!clock->supported)
        result.error = SIT_UNSUPPORTED;
    else if (!policy->allowed)
        result.error = SIT_DISABLED;
    else if (!sit_policy_valid(policy) || target < policy->low || target > policy->high)
        result.error = SIT_RANGE;
    if (result.error != SIT_OK)
        return result;

    uint8_t initial_select = 0;
    uint32_t initial_word = 0, expected = 0;
    SitStatus initial = {0};
    bool modified = false, held = false, prepared = false, external_change = false;
    for (;;) {
        SitStatus status = {0};
        result.error = cancelled(clock) ? SIT_CANCELLED : SIT_OK;
        if (result.error != SIT_OK)
            break;
        held = clock->ports.lock(clock->ports.context, 1000);
        if (!held) {
            result.error = SIT_LOCKED;
            break;
        }

        uint8_t original = 0;
        uint32_t before = 0;
        clock->ec_status = 0;
        result.error = identify(clock, &status, true);
        if (result.error == SIT_OK && modified) {
            result.error = read_cpu(clock, &status);
            external_change = result.error == SIT_WINDOW ||
                              (result.error == SIT_OK && (status.word != expected ||
                               memcmp(status.id, initial.id, sizeof(status.id)) != 0));
            if (external_change)
                result.error = SIT_VERIFY;
        }
        if (result.error == SIT_OK && cancelled(clock))
            result.error = SIT_CANCELLED;
        if (result.error == SIT_OK)
            result.error = prepare_cpu(clock, &original, &prepared, &before);
        if (!modified && prepared) {
            initial = status;
            initial_select = original;
            initial_word = before;
        }
        if (result.error == SIT_OK && modified && before != expected)
            result.error = SIT_VERIFY;
        const unsigned step = result.error == SIT_OK ? next_target(policy, before, target) : 0;
        if (result.error == SIT_OK && (step < policy->low || step > policy->high ||
                                       !sit_encode(step, &expected)))
            result.error = SIT_RANGE;
        if (result.error == SIT_OK && cancelled(clock))
            result.error = SIT_CANCELLED;
        if (result.error == SIT_OK && before != expected) {
            modified = true;
            result.error = commit_cpu(clock, expected);
        } else if (result.error == SIT_OK) {
            /* The vendor setter skips apply for a duplicate. Restore its temporary selector. */
            result.error = wr(clock, SIT_SELECT, original);
        }
        if (result.error == SIT_OK) {
            result.error = read_cpu(clock, &status);
            if (result.error == SIT_WINDOW && before == expected && step == target) {
                /* The CPU before-image was verified without applying any change. */
                status.word = before;
                status.word_valid = true;
                result.error = SIT_OK;
            }
            if (result.error == SIT_OK && status.word != expected)
                result.error = SIT_VERIFY;
        }
        if (result.error == SIT_OK && cancelled(clock))
            result.error = SIT_CANCELLED;
        if (result.error == SIT_NOT_DIVIDER_MODE)
            external_change = true;
        status.ec_status = clock->ec_status;
        result.status = status;
        if (result.error != SIT_OK)
            break;
        clock->ports.unlock(clock->ports.context);
        held = false;
        prepared = false;
        if (step == target)
            return result;
        for (unsigned ms = policy->delay_ms; ms != 0 && !cancelled(clock); ) {
            const unsigned wait = ms < 25 ? ms : 25;
            pause_ms(clock, wait);
            ms -= wait;
        }
    }

    if (modified || prepared) {
        result.recovery = SIT_RESTORE_FAILED;
        if (!held && !external_change)
            held = clock->ports.lock(clock->ports.context, 1000);
        SitStatus restored = {0};
        if (held && !external_change && restore_cpu(clock, &initial, initial_select, initial_word,
                                                      modified, &restored)) {
            result.recovery = SIT_RESTORED;
            if (modified) {
                restored.ec_status = result.status.ec_status;
                result.status = restored;
            }
        } else {
            result.status.word_valid = false;
        }
    }
    if (held)
        clock->ports.unlock(clock->ports.context);
    result.status.error = result.error;
    return result;
}
