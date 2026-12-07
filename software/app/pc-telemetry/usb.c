/*
 * usb.c
 * Created on Nov 23, 2026
 * Author: @POEG1726
 */

#include "telemetry.h"
#include "companion_ui.h"
#include <hidsdi.h>
#include <math.h>
#include <setupapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { REPORT_SIZE = HOST_REPORT_SIZE, REPORT_ID = 3, REPORT_GAP_MS = 22,
       COMPANION_INPUT_ID = 4, COMPANION_FRAGMENT_SIZE = 44 };
struct Usb {
    HANDLE handle, input;
    OVERLAPPED read;
    BOOL read_armed;
    unsigned char packet[REPORT_SIZE];
    unsigned char pending_host[REPORT_SIZE];
    uint16_t companion_seq;
    DEVINST parent;
    uint64_t session;
    unsigned interval;
    BOOL clipboard;
    ULONGLONG next_hello, next_caps;
};

/** Match the vendor collection only, including on composite gadgets with a mouse. */
static BOOL is_kvmpanel(HANDLE handle, BOOL *agent)
{
    HIDD_ATTRIBUTES attributes = {.Size = sizeof(attributes)};
    PHIDP_PREPARSED_DATA data;
    HIDP_CAPS caps;
    wchar_t product[64];
    if (!HidD_GetAttributes(handle, &attributes) ||
        attributes.VendorID != 0x1d6b || attributes.ProductID != 0x0104 ||
        !HidD_GetProductString(handle, product, sizeof(product)) ||
        wcscmp(product, L"KVMPanel") != 0 || !HidD_GetPreparsedData(handle, &data))
        return FALSE;
    const NTSTATUS status = HidP_GetCaps(data, &caps);
    HidD_FreePreparsedData(data);
    if (status != HIDP_STATUS_SUCCESS || caps.UsagePage != 0xff00 ||
        caps.Usage != 1 || caps.OutputReportByteLength != REPORT_SIZE)
        return FALSE;
    *agent = caps.InputReportByteLength == REPORT_SIZE;
    return TRUE;
}

/** Keep one overlapped input read armed, including while sending telemetry through EP0. */
static BOOL read_start(Usb *usb)
{
    const HANDLE complete = usb->read.hEvent;
    ResetEvent(complete);
    usb->read = (OVERLAPPED){.hEvent = complete};
    usb->read_armed = ReadFile(usb->input, usb->packet, sizeof(usb->packet), NULL, &usb->read) ||
                      GetLastError() == ERROR_IO_PENDING;
    return usb->read_armed;
}

Usb *usb_open(void)
{
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO devices = SetupDiGetClassDevsW(&guid, NULL, NULL,
                                            DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devices == INVALID_HANDLE_VALUE)
        return NULL;
    Usb *usb = NULL;
    for (DWORD i = 0; ; ++i) {
        SP_DEVICE_INTERFACE_DATA info = {.cbSize = sizeof(info)};
        DWORD bytes = 0;
        if (!SetupDiEnumDeviceInterfaces(devices, NULL, &guid, i, &info))
            break;
        SetupDiGetDeviceInterfaceDetailW(devices, &info, NULL, 0, &bytes, NULL);
        if (bytes < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W))
            continue;
        SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail = malloc(bytes);
        if (!detail)
            break;
        detail->cbSize = sizeof(*detail);
        SP_DEVINFO_DATA device = {.cbSize = sizeof(device)};
        HANDLE handle = INVALID_HANDLE_VALUE;
        if (SetupDiGetDeviceInterfaceDetailW(devices, &info, detail, bytes, NULL, &device))
            handle = CreateFileW(detail->DevicePath, GENERIC_WRITE, FILE_SHARE_READ,
                                 NULL, OPEN_EXISTING, 0, NULL);
        BOOL agent = FALSE;
        if (handle != INVALID_HANDLE_VALUE && is_kvmpanel(handle, &agent)) {
            usb = calloc(1, sizeof(*usb));
            if (usb) {
                usb->handle = handle;
                usb->input = INVALID_HANDLE_VALUE;
                if (agent) {
                    usb->parent = host_usb_parent(device.DevInst);
                    usb->input = CreateFileW(detail->DevicePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                             NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
                    if (usb->input != INVALID_HANDLE_VALUE) {
                        usb->read.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
                        if (!usb->read.hEvent || !read_start(usb)) {
                            CloseHandle(usb->input);
                            usb->input = INVALID_HANDLE_VALUE;
                            if (usb->read.hEvent)
                                CloseHandle(usb->read.hEvent);
                            usb->read.hEvent = NULL;
                        }
                    }
                }
            }
        }
        free(detail);
        if (usb)
            break;
        if (handle != INVALID_HANDLE_VALUE)
            CloseHandle(handle);
    }
    SetupDiDestroyDeviceInfoList(devices);
    return usb;
}

/** Return the HID gadget's physical USB parent for matching after re-enumeration. */
DEVINST usb_parent(const Usb *usb)
{
    return usb ? usb->parent : 0;
}

static BOOL report(Usb *usb, const char *payload, size_t length)
{
    unsigned char packet[REPORT_SIZE] = {REPORT_ID};
    if (length > sizeof(packet) - 1)
        return FALSE;
    memcpy(packet + 1, payload, length);
    const BOOL sent = HidD_SetOutputReport(usb->handle, packet, sizeof(packet));
    SecureZeroMemory(packet, sizeof(packet));
    return sent;
}

static BOOL usb_hello(Usb *usb)
{
    char message[REPORT_SIZE];
    const int count = snprintf(message, sizeof(message), "!%016llx:%u",
                              (unsigned long long)usb->session, usb->interval);
    return count > 0 && report(usb, message, (size_t)count);
}

HANDLE usb_input_event(const Usb *usb)
{
    return usb ? usb->read.hEvent : NULL;
}

void usb_configure(Usb *usb, uint64_t session, unsigned interval, BOOL clipboard)
{
    if (usb->session != session) {
        usb->session = session;
        usb->next_hello = usb->next_caps = 0;
    }
    usb->interval = interval;
    usb->clipboard = clipboard;
}

ULONGLONG usb_announcement_deadline(const Usb *usb)
{
    return usb->read.hEvent && usb->next_caps < usb->next_hello ? usb->next_caps : usb->next_hello;
}

/** Wake at report boundaries so a queued request takes priority over another telemetry report. */
static UsbResult usb_gap(const Usb *usb, HANDLE interrupt)
{
    if (usb->pending_host[0] || companion_ui_pending())
        return USB_INTERRUPTED;
    const HANDLE handles[] = {interrupt, usb->read.hEvent};
    const DWORD event = WaitForMultipleObjects(usb->read.hEvent ? 2 : 1, handles,
                                               FALSE, REPORT_GAP_MS);
    return event == WAIT_TIMEOUT ? USB_OK : event == WAIT_FAILED ? USB_LOST : USB_INTERRUPTED;
}

/** Pace housekeeping through the same single writer, even during a large telemetry batch. */
UsbResult usb_announce(Usb *usb, HANDLE interrupt)
{
    const ULONGLONG now = GetTickCount64();
    if (WaitForSingleObject(interrupt, 0) == WAIT_OBJECT_0)
        return USB_INTERRUPTED;
    if (now >= usb->next_hello) {
        if (!usb_hello(usb))
            return USB_LOST;
        usb->next_hello = now + 1000;
        const UsbResult gap = usb_gap(usb, interrupt);
        if (gap != USB_OK)
            return gap;
    }
    if (usb->read.hEvent && now >= usb->next_caps) {
#if KVMPANEL_BCLK_CONTROL
        const char *caps = usb->clipboard ? "^caps=info,clipboard,eject,bclk" : "^caps=info,eject,bclk";
#else
        const char *caps = usb->clipboard ? "^caps=info,clipboard,eject" : "^caps=info,eject";
#endif
        if (!report(usb, caps, strlen(caps)))
            return USB_LOST;
        usb->next_caps = now + HOST_CAPABILITIES_MS;
        return usb_gap(usb, interrupt);
    }
    return USB_OK;
}

static UsbResult after_telemetry(Usb *usb, HANDLE interrupt)
{
    const UsbResult gap = usb_gap(usb, interrupt);
    return gap == USB_OK ? usb_announce(usb, interrupt) : gap;
}

static UsbResult read_input(Usb *usb, unsigned char packet[REPORT_SIZE], HANDLE interrupt, DWORD delay)
{
    if (!usb->read.hEvent)
        return USB_INTERRUPTED;
    const HANDLE events[] = {interrupt, usb->read.hEvent};
    const DWORD event = WaitForMultipleObjects(_countof(events), events, FALSE, delay);
    if (event == WAIT_TIMEOUT || event == WAIT_OBJECT_0)
        return USB_INTERRUPTED;
    if (event != WAIT_OBJECT_0 + 1)
        return USB_LOST;
    DWORD bytes = 0;
    const BOOL complete = GetOverlappedResult(usb->input, &usb->read, &bytes, FALSE);
    const DWORD failure = complete ? ERROR_SUCCESS : GetLastError();
    if (failure != ERROR_IO_INCOMPLETE)
        usb->read_armed = FALSE;
    if (!complete)
        return USB_LOST;
    memset(packet, 0, REPORT_SIZE);
    if (bytes == REPORT_SIZE)
        memcpy(packet, usb->packet, REPORT_SIZE);
    return read_start(usb) ? USB_OK : USB_LOST;
}

static UsbResult wait_ack(Usb *usb, unsigned seq, unsigned part, HANDLE interrupt, ULONGLONG limit)
{
    const ULONGLONG idle = GetTickCount64() + HOST_IDLE_MS;
    if (idle < limit)
        limit = idle;
    while (GetTickCount64() < limit) {
        unsigned char packet[REPORT_SIZE];
        const ULONGLONG now = GetTickCount64();
        const UsbResult result = read_input(usb, packet, interrupt, now < limit ? (DWORD)(limit - now) : 0);
        if (result != USB_OK || host_ack(packet, seq, part))
            return result;
    }
    return USB_INTERRUPTED;
}

UsbResult usb_service_agent(Usb *usb, const HostSettings *settings, HANDLE interrupt)
{
    unsigned char packet[REPORT_SIZE];
    UsbResult ready;
    if (usb->pending_host[0]) {
        memcpy(packet, usb->pending_host, sizeof(packet));
        usb->pending_host[0] = 0;
        ready = USB_OK;
    } else {
        ready = read_input(usb, packet, interrupt, 0);
    }
    if (ready == USB_LOST)
        return ready;
    unsigned seq;
    char method[REPORT_SIZE];
    if (ready != USB_OK || !host_request(packet, &seq, method))
        return USB_OK;
    const ULONGLONG started = GetTickCount64();
    char reply[HOST_REPLY_LIMIT + 1];
    const size_t length = host_reply(method, settings, usb->parent, started + HOST_IDLE_MS - 50, reply);
    if (GetTickCount64() >= started + HOST_IDLE_MS)
        return USB_INTERRUPTED;
    const unsigned parts = host_parts(length);
    const BOOL private = strcmp(method, "clipboard") == 0 && strncmp(reply, "{\"ok\":true", 10) == 0;
    for (unsigned part = 1; part <= parts; ++part) {
        if (WaitForSingleObject(interrupt, 0) != WAIT_TIMEOUT ||
            GetTickCount64() >= started + HOST_TRANSFER_MS || (private && !host_clipboard_allowed()))
            return USB_INTERRUPTED;
        char payload[REPORT_SIZE];
        const size_t bytes = host_fragment(payload, seq, part, reply, length);
        if (!report(usb, payload, bytes))
            return USB_LOST;
        const UsbResult ack = wait_ack(usb, seq, part, interrupt, started + HOST_TRANSFER_MS);
        if (ack != USB_OK)
            return ack;
    }
    return USB_OK;
}

/** Parse a bounded sequence or fragment number without scanning into fragment data. */
static BOOL fragment_number(const unsigned char **cursor, const unsigned char *end,
                            unsigned char delimiter, unsigned *number)
{
    const unsigned char *p = *cursor;
    unsigned value = 0, digits = 0;
    while (p != end && *p >= '0' && *p <= '9' && digits < 5) {
        value = value * 10 + (*p++ - '0');
        ++digits;
    }
    if (!digits || value > UINT16_MAX ||
        (delimiter ? p == end || *p != delimiter : p != end))
        return FALSE;
    *cursor = delimiter ? p + 1 : p;
    *number = value;
    return TRUE;
}

/** Read one companion frame and preserve any legacy host request for the main loop. */
static UsbResult companion_read(Usb *usb, unsigned seq, unsigned char kind, unsigned *part,
                                unsigned *total, char fragment[REPORT_SIZE], size_t *length,
                                HANDLE interrupt, ULONGLONG limit)
{
    const ULONGLONG idle = GetTickCount64() + HOST_IDLE_MS;
    if (idle < limit)
        limit = idle;
    ULONGLONG now;
    while ((now = GetTickCount64()) < limit) {
        unsigned char packet[REPORT_SIZE];
        const UsbResult result = read_input(usb, packet, interrupt, (DWORD)(limit - now));
        if (result != USB_OK)
            return result;
        if (packet[0] != COMPANION_INPUT_ID || packet[1] != kind) {
            if (packet[0] == COMPANION_INPUT_ID && packet[1] == '?' && !usb->pending_host[0])
                memcpy(usb->pending_host, packet, sizeof(packet));
            continue;
        }
        const unsigned char *p = packet + 2, *end = packet + sizeof(packet);
        while (end > p && !end[-1])
            --end;
        unsigned received;
        if (!fragment_number(&p, end, ':', &received) || received != seq)
            continue;
        if (kind == '+') {
            if (fragment_number(&p, end, 0, part))
                return USB_OK;
        } else if (fragment_number(&p, end, '/', part) &&
                   fragment_number(&p, end, ':', total) && p != end) {
            *length = (size_t)(end - p);
            memcpy(fragment, p, *length);
            return USB_OK;
        }
    }
    return USB_INTERRUPTED;
}

UsbResult usb_companion_rpc(Usb *usb, const char *request, char reply[HOST_REPLY_LIMIT + 1],
                            HANDLE interrupt, DWORD timeout)
{
    const size_t length = strlen(request);
    reply[0] = '\0';
    if (!usb->read.hEvent || !length || length > HOST_REPLY_LIMIT ||
        WaitForSingleObject(interrupt, 0) != WAIT_TIMEOUT)
        return USB_INTERRUPTED;
    const ULONGLONG limit = GetTickCount64() + timeout;
    const unsigned seq = ++usb->companion_seq;
    const unsigned parts = (unsigned)((length + COMPANION_FRAGMENT_SIZE - 1) / COMPANION_FRAGMENT_SIZE);
    for (unsigned part = 1; part <= parts; ++part) {
        char payload[REPORT_SIZE];
        const int head = snprintf(payload, sizeof(payload), ">%u:%u/%u:", seq, part, parts);
        const size_t offset = (part - 1) * COMPANION_FRAGMENT_SIZE;
        const size_t bytes = min(length - offset, COMPANION_FRAGMENT_SIZE);
        if (head <= 0 || (size_t)head + bytes >= sizeof(payload))
            return USB_INTERRUPTED;
        memcpy(payload + head, request + offset, bytes);
        UsbResult status = USB_INTERRUPTED;
        ULONGLONG now;
        while ((now = GetTickCount64()) < limit &&
               WaitForSingleObject(interrupt, 0) == WAIT_TIMEOUT) {
            if (!report(usb, payload, (size_t)head + bytes)) {
                status = USB_LOST;
                break;
            }
            unsigned accepted;
            const ULONGLONG retry_at = min(limit, now + 300);
            do {
                status = companion_read(usb, seq, '+', &accepted, NULL, NULL, NULL,
                                        interrupt, retry_at);
            } while (status == USB_OK && accepted != part);
            /* The board acknowledges a repeated part without re-running the RPC. */
            if (status != USB_INTERRUPTED || usb->pending_host[0])
                break;
        }
        SecureZeroMemory(payload, sizeof(payload));
        if (status != USB_OK)
            return status;
    }
    unsigned total = 0;
    size_t used = 0;
    for (unsigned next = 1; !total || next <= total;) {
        unsigned part, reported_total;
        char fragment[REPORT_SIZE];
        size_t bytes;
        const UsbResult ready = companion_read(usb, seq, '=', &part, &reported_total,
                                               fragment, &bytes, interrupt, limit);
        if (ready != USB_OK)
            return ready;
        if (!reported_total || reported_total > HOST_REPLY_LIMIT ||
            (total && total != reported_total) || !part || part > reported_total ||
            (part != next && part + 1 != next))
            return USB_INTERRUPTED;
        total = reported_total;
        if (part == next) {
            if (bytes > HOST_REPLY_LIMIT - used)
                return USB_INTERRUPTED;
            memcpy(reply + used, fragment, bytes);
            used += bytes;
            ++next;
        }
        char ack[REPORT_SIZE];
        const int n = snprintf(ack, sizeof(ack), "@%u:%u", seq, part);
        if (n < 0 || (size_t)n >= sizeof(ack) || !report(usb, ack, (size_t)n))
            return USB_LOST;
    }
    reply[used] = '\0';
    /* The final ACK uses EP0, so let the board read it before sending a new report. */
    WaitForSingleObject(interrupt, REPORT_GAP_MS);
    return USB_OK;
}

/** Send a complete UTF-8 prefix within the HID report's payload. */
static size_t label_prefix(const char *label, size_t capacity)
{
    size_t count = strlen(label);
    if (count <= capacity)
        return count;
    count = capacity;
    while (count && ((unsigned char)label[count] & 0xc0) == 0x80)
        --count;
    return count;
}

static UsbResult send_device_labels(Usb *usb, const Sample *sample, HANDLE interrupt)
{
    for (unsigned i = 0; i < sample->count; ++i) {
        const Metric *metric = &sample->metrics[i];
        const char *end = strrchr(metric->id, '.');
        if (!metric->label[0] || !end)
            continue;
        const size_t key_size = (size_t)(end - metric->id);
        BOOL known = FALSE;
        for (unsigned j = 0; j < i; ++j) {
            if (sample->metrics[j].label[0] &&
                strncmp(sample->metrics[j].id, metric->id, key_size) == 0 &&
                sample->metrics[j].id[key_size] == '.') {
                known = TRUE;
                break;
            }
        }
        if (known || key_size > REPORT_SIZE - 4)
            continue;
        char message[REPORT_SIZE];
        const int start = snprintf(message, sizeof(message), ":%.*s=", (int)key_size, metric->id);
        const size_t size = label_prefix(metric->label, REPORT_SIZE - 1 - (size_t)start);
        for (size_t j = 0; j < size; ++j) {
            const unsigned char c = (unsigned char)metric->label[j];
            message[start + j] = c < 32 || c == 127 ? ' ' : (char)c;
        }
        if (!report(usb, message, (size_t)start + size))
            return USB_LOST;
        const UsbResult gap = after_telemetry(usb, interrupt);
        if (gap != USB_OK)
            return gap;
    }
    return USB_OK;
}

UsbResult usb_send(Usb *usb, const Sample *sample, BOOL send_labels, HANDLE interrupt)
{
    char message[REPORT_SIZE];
    size_t used = 0;
    /* The gadget retains one control report, so leave time for its reader between reports. */
    UsbResult gap = usb_gap(usb, interrupt);
    if (gap != USB_OK)
        return gap;
    for (unsigned i = 0; i < sample->count; ++i) {
        const Metric *metric = &sample->metrics[i];
        char line[REPORT_SIZE];
        const int length = isfinite(metric->value)
            ? snprintf(line, sizeof(line), "%s=%.10g", metric->id, metric->value)
            : snprintf(line, sizeof(line), "%s=null", metric->id);
        if (length <= 0 || length >= REPORT_SIZE)
            continue;
        const size_t count = (size_t)length;
        if (used && used + 1 + count >= REPORT_SIZE) {
            if (!report(usb, message, used))
                return USB_LOST;
            gap = after_telemetry(usb, interrupt);
            if (gap != USB_OK)
                return gap;
            used = 0;
        }
        if (used)
            message[used++] = '\n';
        memcpy(message + used, line, count);
        used += count;
    }
    if (used) {
        if (!report(usb, message, used))
            return USB_LOST;
        gap = after_telemetry(usb, interrupt);
        if (gap != USB_OK)
            return gap;
    }
    return send_labels ? send_device_labels(usb, sample, interrupt) : USB_OK;
}

void usb_close(Usb *usb)
{
    if (usb) {
        if (usb->input != INVALID_HANDLE_VALUE) {
            if (usb->read_armed) {
                DWORD copied;
                CancelIoEx(usb->input, &usb->read);
                GetOverlappedResult(usb->input, &usb->read, &copied, TRUE);
            }
            CloseHandle(usb->input);
            CloseHandle(usb->read.hEvent);
        }
        CloseHandle(usb->handle);
        free(usb);
    }
}
