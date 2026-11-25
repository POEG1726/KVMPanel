/*
 * usb_update.c
 * Created on Nov 25, 2026
 * Author: @POEG1726
 */

#include "usb_update.h"
#include <bcrypt.h>
#include <initguid.h>
#include <devpkey.h>
#include <io.h>
#include <setupapi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <winusb.h>
#include <winusbio.h>

enum {
    BULK_PACKET = 512, BULK_CHUNK = 256 * 1024, BULK_ATTEMPTS = 3,
    BULK_DISCOVERY_MS = 55000, BULK_FRAME_MS = 30000, BULK_APP_INSTALL_MS = 120000,
    BULK_SYSTEM_INSTALL_MS = 30 * 60 * 1000, BULK_RESTORE_MS = 75000,
};

static const GUID maintenance_guid = {
    0x4f9b0c8d, 0x31e4, 0x4af6, {0x8b, 0x32, 0x1b, 0xe3, 0x41, 0xcf, 0x3f, 0x7e},
};
static const wchar_t normal_id[] = L"USB\\VID_1D6B&PID_0104\\";
static const wchar_t maintenance_id[] = L"USB\\VID_1D6B&PID_0105\\";

typedef struct {
    HANDLE device, completion, cancel;
    WINUSB_INTERFACE_HANDLE handle;
    UCHAR input, output;
} BulkUsb;

typedef struct {
    void *context;
    DWORD (*transfer)(void *context, BOOL sending, BYTE *bytes, DWORD size,
                      DWORD *done, DWORD timeout);
    HANDLE cancel;
    BOOL terminal;
} BulkLink;

typedef struct {
    HANDLE file;
    UpdatePackage type;
    ULONGLONG size;
    char digest[65];
} UpdateFile;

UpdatePackage usb_update_package(const wchar_t *path)
{
    const wchar_t *suffix = wcsrchr(path, L'.');
    if (suffix && _wcsicmp(suffix, L".tar") == 0)
        return UPDATE_PACKAGE_APP;
    if (suffix && _wcsicmp(suffix, L".kvs") == 0)
        return UPDATE_PACKAGE_SYSTEM;
    return UPDATE_PACKAGE_UNKNOWN;
}

static BOOL cancelled(HANDLE event)
{
    return WaitForSingleObject(event, 0) == WAIT_OBJECT_0;
}

static BOOL fail(UpdateResult *failure, const wchar_t *message)
{
    wcscpy_s(failure->message, _countof(failure->message), message);
    return FALSE;
}

static BOOL fail_windows(UpdateResult *failure, const wchar_t *message, DWORD error)
{
    swprintf_s(failure->message, _countof(failure->message), L"%ls（Windows %lu）。", message, error);
    return FALSE;
}

static BOOL fail_cancelled(UpdateResult *failure)
{
    return fail(failure, failure->uncertain ? L"已停止等待板端回复。" : L"已取消 USB 升级。");
}



BOOL usb_update_location(DEVINST device, wchar_t path[UPDATE_LOCATION_CHARS])
{
    DEVPROPTYPE kind;
    ULONG size = UPDATE_LOCATION_CHARS * sizeof(wchar_t);
    if (!device || CM_Get_DevNode_PropertyW(device, &DEVPKEY_Device_LocationPaths, &kind,
            (BYTE *)path, &size, 0) != CR_SUCCESS || kind != DEVPROP_TYPE_STRING_LIST ||
        size < 2 * sizeof(wchar_t))
        return FALSE;
    path[UPDATE_LOCATION_CHARS - 1] = L'\0';
    return path[0] != L'\0';
}

/** Match the physical parent and the saved topology across the temporary PID change. */
static BOOL at_location(DEVINST device, const wchar_t *prefix, const wchar_t *location)
{
    const size_t length = wcslen(prefix);
    for (unsigned depth = 0; device && depth < 8; ++depth) {
        wchar_t id[MAX_DEVICE_ID_LEN];
        if (CM_Get_Device_IDW(device, id, _countof(id), 0) != CR_SUCCESS)
            return FALSE;
        if (_wcsnicmp(id, prefix, length) == 0) {
            wchar_t current[UPDATE_LOCATION_CHARS];
            return usb_update_location(device, current) && _wcsicmp(current, location) == 0;
        }
        DEVINST parent;
        if (CM_Get_Parent(&parent, device, 0) != CR_SUCCESS)
            return FALSE;
        device = parent;
    }
    return FALSE;
}

static void bulk_close(BulkUsb *usb)
{
    if (usb->handle)
        WinUsb_Free(usb->handle);
    if (usb->device != INVALID_HANDLE_VALUE)
        CloseHandle(usb->device);
    if (usb->completion)
        CloseHandle(usb->completion);
    usb->device = INVALID_HANDLE_VALUE;
    usb->handle = NULL;
    usb->completion = NULL;
    usb->input = usb->output = 0;
}

/** Require a USB 2.0 high-speed vendor interface with one 512-byte bulk pipe each way. */
static BOOL bulk_pipes(BulkUsb *usb, BOOL *incompatible, UpdateResult *result)
{
    UCHAR speed;
    ULONG length = sizeof(speed);
    USB_INTERFACE_DESCRIPTOR descriptor;
    if (!WinUsb_QueryDeviceInformation(usb->handle, DEVICE_SPEED, &length, &speed) ||
        !WinUsb_QueryInterfaceSettings(usb->handle, 0, &descriptor))
        return FALSE;
    *incompatible = TRUE;
    if (descriptor.bInterfaceClass != 0xff || descriptor.bNumEndpoints != 2)
        return fail(result, L"WinUSB 升级接口的描述符与预期不符。");
    unsigned input_packet = 0, output_packet = 0;
    for (UCHAR i = 0; i < descriptor.bNumEndpoints; ++i) {
        WINUSB_PIPE_INFORMATION pipe;
        if (!WinUsb_QueryPipe(usb->handle, 0, i, &pipe) ||
            pipe.PipeType != UsbdPipeTypeBulk)
            return fail(result, L"WinUSB 升级接口没有预期的 Bulk 端点。");
        if (USB_ENDPOINT_DIRECTION_IN(pipe.PipeId)) {
            usb->input = pipe.PipeId;
            input_packet = pipe.MaximumPacketSize;
        } else {
            usb->output = pipe.PipeId;
            output_packet = pipe.MaximumPacketSize;
        }
    }
    if (speed != HighSpeed || input_packet != BULK_PACKET || output_packet != BULK_PACKET) {
        const wchar_t *speed_name = speed == FullSpeed ? L"Full-Speed" :
            speed == HighSpeed ? L"High-Speed" : L"未知 USB 速度";
        swprintf_s(result->message, _countof(result->message),
            L"当前为 %ls，Bulk IN/OUT 最大包 %u/%u 字节。升级需要 High-Speed 和 512/512 字节。",
            speed_name, input_packet, output_packet);
        return FALSE;
    }
    /* Every OUT record is already packet-aligned and must not gain a zero-length packet. */
    UCHAR short_packet_terminate = FALSE;
    if (!WinUsb_SetPipePolicy(usb->handle, usb->output, SHORT_PACKET_TERMINATE,
                             sizeof(short_packet_terminate), &short_packet_terminate))
        return fail_windows(result, L"无法设置 WinUSB Bulk OUT 策略", GetLastError());
    *incompatible = FALSE;
    return TRUE;
}

/** Wait only for the enrolled board's WinUSB maintenance interface. */
static BOOL open_bulk(BulkUsb *usb, const wchar_t *location, BOOL *seen, UpdateResult *result)
{
    const ULONGLONG deadline = GetTickCount64() + BULK_DISCOVERY_MS;
    while (GetTickCount64() < deadline && !cancelled(usb->cancel)) {
        const HDEVINFO devices = SetupDiGetClassDevsW(&maintenance_guid, NULL, NULL,
                                                     DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        BOOL incompatible = FALSE;
        if (devices != INVALID_HANDLE_VALUE) {
            for (DWORD i = 0; ; ++i) {
                SP_DEVICE_INTERFACE_DATA info = {.cbSize = sizeof(info)};
                if (!SetupDiEnumDeviceInterfaces(devices, NULL, &maintenance_guid, i, &info))
                    break;
                DWORD bytes = 0;
                SetupDiGetDeviceInterfaceDetailW(devices, &info, NULL, 0, &bytes, NULL);
                if (bytes < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W))
                    continue;
                SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail = malloc(bytes);
                if (!detail)
                    break;
                detail->cbSize = sizeof(*detail);
                SP_DEVINFO_DATA dev = {.cbSize = sizeof(dev)};
                if (SetupDiGetDeviceInterfaceDetailW(devices, &info, detail, bytes, NULL, &dev) &&
                    at_location(dev.DevInst, maintenance_id, location)) {
                    *seen = TRUE;
                    usb->device = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
                }
                free(detail);
                if (usb->device != INVALID_HANDLE_VALUE && WinUsb_Initialize(usb->device, &usb->handle) &&
                    bulk_pipes(usb, &incompatible, result)) {
                    usb->completion = CreateEventW(NULL, TRUE, FALSE, NULL);
                    if (usb->completion) {
                        SetupDiDestroyDeviceInfoList(devices);
                        return TRUE;
                    }
                }
                bulk_close(usb);
                if (incompatible)
                    break;
            }
            SetupDiDestroyDeviceInfoList(devices);
        }
        if (incompatible)
            return FALSE;
        WaitForSingleObject(usb->cancel, 200);
    }
    return cancelled(usb->cancel) ? fail_cancelled(result) :
        fail(result, L"未找到该 KVMPanel 的 WinUSB 升级接口。请检查 Download/COMM 数据连接。");
}

/** Complete or cancel each overlapped request before reusing its buffers. */
static DWORD winusb_transfer(void *context, BOOL sending, BYTE *buffer, DWORD size,
                             DWORD *done, DWORD timeout)
{
    BulkUsb *usb = context;
    ResetEvent(usb->completion);
    OVERLAPPED operation = {.hEvent = usb->completion};
    const BOOL started = sending
        ? WinUsb_WritePipe(usb->handle, usb->output, buffer, size, NULL, &operation)
        : WinUsb_ReadPipe(usb->handle, usb->input, buffer, size, NULL, &operation);
    if (started)
        return WinUsb_GetOverlappedResult(usb->handle, &operation, done, FALSE) ? ERROR_SUCCESS : GetLastError();
    const DWORD error = GetLastError();
    if (error != ERROR_IO_PENDING)
        return error;
    const HANDLE signals[] = {usb->cancel, usb->completion};
    const DWORD waited = WaitForMultipleObjects(_countof(signals), signals, FALSE, timeout);
    if (waited == WAIT_OBJECT_0 + 1)
        return WinUsb_GetOverlappedResult(usb->handle, &operation, done, FALSE) ? ERROR_SUCCESS : GetLastError();
    const DWORD interrupted = waited == WAIT_OBJECT_0 ? ERROR_OPERATION_ABORTED :
        waited == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
    CancelIoEx(usb->device, &operation);
    WinUsb_GetOverlappedResult(usb->handle, &operation, done, TRUE);
    return interrupted;
}

/** Transfer one complete padded record. A partial record never triggers retransmission. */
static BOOL packet_io(BulkLink *link, BOOL sending, BYTE *packet, DWORD size,
                      DWORD timeout, UpdateResult *result)
{
    if (cancelled(link->cancel))
        return fail_cancelled(result);
    DWORD done = 0;
    const DWORD error = link->transfer(link->context, sending, packet, size, &done, timeout);
    if (error == ERROR_OPERATION_ABORTED && cancelled(link->cancel))
        return fail_cancelled(result);
    if (error == ERROR_TIMEOUT || error == ERROR_SEM_TIMEOUT)
        return fail(result, L"等待 USB 升级回复超时。");
    if (error != ERROR_SUCCESS)
        return fail_windows(result, L"USB 升级接口断开或读写失败", error);
    if (done != size)
        return fail(result, L"USB 升级收到不完整的数据记录。");
    return TRUE;
}

static BOOL send_line(BulkLink *link, const char *text, UpdateResult *result)
{
    BYTE packet[BULK_PACKET] = {0};
    const size_t length = strlen(text);
    if (length + 1 > sizeof(packet))
        return fail(result, L"USB 升级请求过长。");
    memcpy(packet, text, length);
    packet[length] = '\n';
    const BOOL sent = packet_io(link, TRUE, packet, sizeof(packet), BULK_FRAME_MS, result);
    SecureZeroMemory(packet, sizeof(packet));
    return sent;
}

/** Read a printable control line terminated by LF and padded to one high-speed packet. */
static BOOL expect_line(BulkLink *link, char line[BULK_PACKET], DWORD timeout, UpdateResult *result)
{
    BYTE packet[BULK_PACKET];
    if (!packet_io(link, FALSE, packet, sizeof(packet), timeout, result))
        return FALSE;
    const BYTE *end = memchr(packet, '\n', sizeof(packet));
    if (!end || end == packet)
        return fail(result, L"USB 升级回复缺少结束符。");
    for (const BYTE *ch = packet; ch < end; ++ch)
        if (*ch < 0x20 || *ch > 0x7e)
            return fail(result, L"USB 升级回复格式有误。");
    for (const BYTE *ch = end + 1; ch < packet + sizeof(packet); ++ch)
        if (*ch != 0)
            return fail(result, L"USB 升级回复填充有误。");
    const size_t length = (size_t)(end - packet);
    memcpy(line, packet, length);
    line[length] = '\0';
    if (strncmp(line, "ERR ", 4) != 0)
        return TRUE;

    link->terminal = TRUE;
    static const struct { const char *code; const wchar_t *message; } errors[] = {
        {"auth", L"板端拒绝升级凭证，请重新登录后重试。"},
        {"speed", L"板端检测到连接未工作在 USB 2.0 High-Speed。"},
        {"header", L"板端拒绝升级请求格式。"},
        {"size", L"升级包超出板端允许的大小。"},
        {"busy", L"板端正处理另一项升级。"},
        {"storage", L"板端无法存储升级包，请检查剩余空间。"},
        {"receive", L"板端未能接收完整升级包。"},
        {"checksum", L"板端校验升级包失败。"},
        {"package", L"板端拒绝升级包内容。"},
        {"install", L"板端安装失败，请查看板端日志。"},
        {"timeout", L"板端等待 USB 数据超时。"},
        {"cancelled", L"板端已取消升级。"},
    };
    result->uncertain = FALSE;
    for (unsigned i = 0; i < _countof(errors); ++i)
        if (strcmp(line + 4, errors[i].code) == 0)
            return fail(result, errors[i].message);
    return fail(result, L"板端拒绝升级，请查看板端日志。");
}

/** Present the one-use enrollment ticket only on the matched maintenance interface. */
static BOOL hello(BulkLink *link, const char ticket[UPDATE_TICKET_BYTES], UpdateResult *result)
{
    char request[64], reply[BULK_PACKET];
    if (strlen(ticket) != UPDATE_TICKET_BYTES - 1 ||
        strspn(ticket, "0123456789abcdef") != UPDATE_TICKET_BYTES - 1)
        return fail(result, L"板端返回了无效的 USB 升级凭证。");
    sprintf_s(request, sizeof(request), "HELLO %s", ticket);
    const BOOL sent = send_line(link, request, result);
    SecureZeroMemory(request, sizeof(request));
    if (!sent || !expect_line(link, reply, BULK_FRAME_MS, result))
        return FALSE;
    return strcmp(reply, "KVMPANEL-BULK 1 READY") == 0 ||
        fail(result, L"板端 USB 升级协议版本不匹配。");
}

/** CRC-32/ISO-HDLC for a single block, sent least-significant byte first. */
static uint32_t block_crc(const BYTE *bytes, DWORD count)
{
    uint32_t crc = UINT32_MAX;
    for (DWORD i = 0; i < count; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (UINT32_C(0xedb88320) & (0u - (crc & 1u)));
    }
    return crc ^ UINT32_MAX;
}

static void stc_version_text(const char *value, wchar_t text[8])
{
    if (strlen(value) != 4 || strspn(value, "0123456789abcdefABCDEF") != 4) {
        wcscpy_s(text, 8, L"—");
        return;
    }
    unsigned version = 0;
    sscanf_s(value, "%x", &version);
    swprintf_s(text, 8, L"%u.%u", version >> 8, version & 0xff);
}

/** Decode the optional post-install STC version comparison from the board. */
static void stc_status(const char *line, wchar_t *message, size_t capacity)
{
    static const struct { const char *state; const wchar_t *label; } statuses[] = {
        {"current", L"版本一致"}, {"outdated", L"系统预期版本较新"},
        {"device_newer", L"板端固件较新"}, {"read_failed", L"无法读取板端版本"},
        {"no_bundled_firmware", L"当前系统未提供 STC 版本信息"},
        {"invalid_bundle", L"当前系统 STC 版本信息或固件校验失败"},
    };
    char state[32], expected[5], device[5], extra[2];
    if (sscanf_s(line, "STC %31s %4s %4s %1s", state, (unsigned)sizeof(state),
                 expected, (unsigned)sizeof(expected), device, (unsigned)sizeof(device),
                 extra, (unsigned)sizeof(extra)) != 3)
        return;
    for (unsigned i = 0; i < _countof(statuses); ++i) {
        if (strcmp(state, statuses[i].state) == 0) {
            if (strcmp(expected, "-") == 0 && strcmp(device, "-") == 0) {
                swprintf_s(message, capacity, L"STC · %ls", statuses[i].label);
            } else {
                wchar_t bundled_text[8], device_text[8];
                stc_version_text(expected, bundled_text);
                stc_version_text(device, device_text);
                swprintf_s(message, capacity, L"STC · %ls（系统镜像 %ls，板端 %ls）",
                           statuses[i].label, bundled_text, device_text);
            }
            return;
        }
    }
}



static DWORD frame_size(DWORD length)
{
    return ((length + 4 + BULK_PACKET - 1) / BULK_PACKET) * BULK_PACKET;
}

/** Only a NAK for the current offset allows a complete frame to be sent again. */
static BOOL send_block(BulkLink *link, BYTE *frame, DWORD size, ULONGLONG offset,
                       BOOL last, UpdateResult *result)
{
    char acknowledgment[32], retransmit[32], reply[BULK_PACKET];
    sprintf_s(acknowledgment, sizeof(acknowledgment), "ACK %llu", offset + size);
    sprintf_s(retransmit, sizeof(retransmit), "NAK %llu", offset);
    const DWORD padded = frame_size(size);
    const uint32_t crc = block_crc(frame, size);
    for (unsigned i = 0; i < 4; ++i)
        frame[size + i] = (BYTE)(crc >> (i * 8));
    memset(frame + size + 4, 0, padded - size - 4);
    for (unsigned attempt = 0; attempt < BULK_ATTEMPTS; ++attempt) {
        result->uncertain = last;
        if (!packet_io(link, TRUE, frame, padded, BULK_FRAME_MS, result) ||
            !expect_line(link, reply, BULK_FRAME_MS, result))
            return FALSE;
        if (strcmp(reply, acknowledgment) == 0)
            return TRUE;
        if (strcmp(reply, retransmit) != 0)
            return fail(result, L"板端回复的累计字节数有误，已停止发送。");
        result->uncertain = FALSE;
    }
    return fail(result, L"连续三次分块校验失败，已停止发送。");
}

/** Send the package in 256 KiB records and wait for a board-confirmed result. */
static BOOL upload(BulkLink *link, const UpdateFile *file, BYTE *frame,
                   UpdateProgress progress, void *context, UpdateResult *result)
{
    char request[128], reply[BULK_PACKET];
    sprintf_s(request, sizeof(request), "BEGIN %s %llu %s",
              file->type == UPDATE_PACKAGE_APP ? "app" : "system", file->size, file->digest);
    if (!send_line(link, request, result) || !expect_line(link, reply, BULK_APP_INSTALL_MS, result))
        return FALSE;
    if (strcmp(reply, "SEND 262144") != 0)
        return fail(result, L"板端分块大小或升级协议不匹配。");

    progress(context, UPDATE_UPLOAD, 0);
    unsigned shown = 0;
    for (ULONGLONG offset = 0; offset < file->size;) {
        const DWORD size = (DWORD)min(file->size - offset, BULK_CHUNK);
        DWORD count;
        if (!ReadFile(file->file, frame, size, &count, NULL))
            return fail_windows(result, L"无法读取升级包", GetLastError());
        if (count != size)
            return fail(result, L"升级包在发送时长度发生变化。");
        if (!send_block(link, frame, size, offset, offset + size == file->size, result))
            return FALSE;
        offset += size;
        const unsigned percent = (unsigned)(offset * 100 / file->size);
        if (percent != shown) {
            progress(context, UPDATE_UPLOAD, percent);
            shown = percent;
        }
    }

    progress(context, UPDATE_VERIFY, 100);
    if (!expect_line(link, reply, BULK_APP_INSTALL_MS, result))
        return FALSE;
    if (strcmp(reply, "INSTALLING") != 0)
        return fail(result, L"板端未确认升级包已校验。");
    progress(context, UPDATE_INSTALL, 100);
    const DWORD install_timeout = file->type == UPDATE_PACKAGE_APP
        ? BULK_APP_INSTALL_MS : BULK_SYSTEM_INSTALL_MS;
    if (!expect_line(link, reply, install_timeout, result))
        return FALSE;
    if (file->type == UPDATE_PACKAGE_APP && strncmp(reply, "STC ", 4) == 0) {
        stc_status(reply, result->stc, _countof(result->stc));
        if (!expect_line(link, reply, BULK_FRAME_MS, result))
            return FALSE;
    }
    if (strcmp(reply, "OK") != 0)
        return fail(result, L"板端返回未知安装结果。");
    link->terminal = TRUE;
    result->uncertain = FALSE;
    return TRUE;
}

/** Hold one read-only file handle through digest and upload to pin the exact input. */
static BOOL open_package(UpdateFile *file, const wchar_t *path, UpdateResult *failure)
{
    file->type = usb_update_package(path);
    if (file->type == UPDATE_PACKAGE_UNKNOWN)
        return fail(failure, L"请选择应用升级包（.tar）或系统升级包（.kvs）。");
    file->file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (file->file == INVALID_HANDLE_VALUE)
        return fail_windows(failure, L"无法打开升级包", GetLastError());
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file->file, &size))
        return fail_windows(failure, L"无法读取升级包大小", GetLastError());
    const LONGLONG limit = (file->type == UPDATE_PACKAGE_APP ? 256LL : 1536LL) * 1024 * 1024;
    if (size.QuadPart <= 0 || size.QuadPart > limit)
        return fail(failure, L"升级包为空或超出允许大小（应用 256 MiB，系统 1536 MiB）。");
    file->size = (ULONGLONG)size.QuadPart;
    return TRUE;
}

/** Stream the complete file through Windows CNG and rewind it for the upload. */
static BOOL digest_file(UpdateFile *file, HANDLE cancel, UpdateProgress progress,
                        void *context, UpdateResult *failure)
{
    const LARGE_INTEGER start = {0};
    BCRYPT_ALG_HANDLE algorithm = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    BYTE digest[32], bytes[64 * 1024];
    BOOL success = FALSE;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0 ||
        BCryptCreateHash(algorithm, &hash, NULL, 0, NULL, 0, 0) < 0) {
        fail(failure, L"无法初始化 Windows SHA-256。");
        goto done;
    }
    progress(context, UPDATE_DIGEST, 0);
    unsigned shown = 0;
    for (ULONGLONG offset = 0; offset < file->size;) {
        if (cancelled(cancel)) {
            fail_cancelled(failure);
            goto done;
        }
        const DWORD size_to_read = (DWORD)min(sizeof(bytes), file->size - offset);
        DWORD count;
        if (!ReadFile(file->file, bytes, size_to_read, &count, NULL)) {
            fail_windows(failure, L"无法读取升级包", GetLastError());
            goto done;
        }
        if (count != size_to_read || BCryptHashData(hash, bytes, count, 0) < 0) {
            fail(failure, L"无法计算完整升级包的 SHA-256。");
            goto done;
        }
        offset += count;
        const unsigned percent = (unsigned)(offset * 100 / file->size);
        if (percent != shown) {
            progress(context, UPDATE_DIGEST, percent);
            shown = percent;
        }
    }
    if (BCryptFinishHash(hash, digest, sizeof(digest), 0) < 0) {
        fail(failure, L"无法生成升级包 SHA-256。");
        goto done;
    }
    if (!SetFilePointerEx(file->file, start, NULL, FILE_BEGIN)) {
        fail_windows(failure, L"无法重新读取升级包", GetLastError());
        goto done;
    }
    for (unsigned i = 0; i < sizeof(digest); ++i)
        sprintf_s(file->digest + i * 2, sizeof(file->digest) - i * 2, "%02x", (unsigned)digest[i]);
    success = TRUE;
done:
    if (hash)
        BCryptDestroyHash(hash);
    if (algorithm)
        BCryptCloseAlgorithmProvider(algorithm, 0);
    return success;
}



/** Look for the same physical port restored to the ordinary KVMPanel PID. */
static BOOL normal_present(const wchar_t *location)
{
    const HDEVINFO devices = SetupDiGetClassDevsW(NULL, L"USB", NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (devices == INVALID_HANDLE_VALUE)
        return FALSE;
    BOOL restored = FALSE;
    for (DWORD i = 0; ; ++i) {
        SP_DEVINFO_DATA device = {.cbSize = sizeof(device)};
        if (!SetupDiEnumDeviceInfo(devices, i, &device))
            break;
        if (at_location(device.DevInst, normal_id, location)) {
            restored = TRUE;
            break;
        }
    }
    SetupDiDestroyDeviceInfoList(devices);
    return restored;
}

static BOOL wait_normal(const wchar_t *location, BOOL seen, UpdateClosing closing, void *context)
{
    const ULONGLONG started = GetTickCount64();
    while (!closing(context) && GetTickCount64() < started + BULK_RESTORE_MS) {
        const BOOL normal = normal_present(location);
        if (normal && (seen || GetTickCount64() >= started + 4000))
            return TRUE;
        if (!normal)
            seen = TRUE;
        Sleep(200);
    }
    return FALSE;
}

/** Confirm receipt of the final result before the board unbinds maintenance mode. */
static void finish_bulk(BulkLink *link)
{
    if (!link->terminal)
        return;
    BYTE close_record[BULK_PACKET] = "CLOSE\n";
    DWORD ignored;
    link->transfer(link->context, TRUE, close_record, sizeof(close_record), &ignored, 1000);
}

BOOL usb_update_file(const wchar_t *path, HANDLE cancel, UpdateAuthorize authorize,
                     UpdateProgress progress, UpdateClosing closing, void *context,
                     UpdateResult *result)
{
    *result = (UpdateResult){0};
    UpdateFile file = {.file = INVALID_HANDLE_VALUE};
    UpdateAccess access = {0};
    BulkUsb usb = {.device = INVALID_HANDLE_VALUE, .cancel = cancel};
    BulkLink link = {.context = &usb, .transfer = winusb_transfer, .cancel = cancel};
    BOOL seen = FALSE, complete = FALSE;
    BYTE *frame = malloc(frame_size(BULK_CHUNK));
    if (!frame)
        return fail(result, L"无法分配 USB 升级缓冲区。");
    if (open_package(&file, path, result) && digest_file(&file, cancel, progress, context, result)) {
        progress(context, UPDATE_AUTHORIZE, 0);
        if (authorize(context, &access, result)) {
            progress(context, UPDATE_CONNECT, 0);
            if (open_bulk(&usb, access.location, &seen, result) && hello(&link, access.ticket, result)) {
                SecureZeroMemory(access.ticket, sizeof(access.ticket));
                complete = upload(&link, &file, frame, progress, context, result);
            }
        }
    }
    SecureZeroMemory(access.ticket, sizeof(access.ticket));
    finish_bulk(&link);
    bulk_close(&usb);
    if (file.file != INVALID_HANDLE_VALUE)
        CloseHandle(file.file);
    free(frame);
    if (access.may_switch) {
        progress(context, UPDATE_RESTORE, complete ? 100 : 0);
        result->restore_pending = !wait_normal(access.location, seen, closing, context);
    }
    return complete;
}

typedef struct {
    const char *const *replies;
    const BYTE *data;
    unsigned reads, writes;
    BOOL retry, bad_padding;
    UpdateStage stage;
    unsigned percent;
} BulkFixture;

static const char fixture_ticket[] = "0123456789abcdef0123456789abcdef";

static BOOL zero_padding(const BYTE *bytes, DWORD length)
{
    for (DWORD i = 0; i < length; ++i)
        if (bytes[i])
            return FALSE;
    return TRUE;
}

static BOOL fixture_control(const BYTE *buffer, DWORD size, const char *message)
{
    const DWORD length = (DWORD)strlen(message);
    return size == BULK_PACKET && memcmp(buffer, message, length) == 0 &&
        zero_padding(buffer + length, size - length);
}

/** Verify the outgoing record and return the kit's next padded mock response. */
static DWORD test_transfer(void *context, BOOL sending, BYTE *bytes, DWORD size,
                           DWORD *done, DWORD timeout)
{
    (void)timeout;
    BulkFixture *fixture = context;
    if (!sending) {
        const char *reply = fixture->replies[fixture->reads];
        if (!reply)
            return ERROR_DEVICE_NOT_CONNECTED;
        if (size != BULK_PACKET)
            return ERROR_INVALID_DATA;
        memset(bytes, 0, size);
        memcpy(bytes, reply, strlen(reply));
        if (fixture->bad_padding && fixture->reads == 2)
            bytes[BULK_PACKET - 1] = 1;
        ++fixture->reads;
    } else {
        const unsigned kind = fixture->writes;
        BOOL valid = FALSE;
        if (kind == 0) {
            valid = fixture_control(bytes, size, "HELLO 0123456789abcdef0123456789abcdef\n");
        } else if (kind == 1) {
            valid = fixture_control(bytes, size, "BEGIN app 262146 "
                "bd2a520b1ecee753edac625d064d2b09209849e0a97482109e9d2442b7815b2c\n");
        } else if (kind == 2 || (kind == 3 && fixture->retry)) {
            static const BYTE crc[] = {0xf6, 0xbf, 0x90, 0xc7};
            valid = size == BULK_CHUNK + BULK_PACKET &&
                memcmp(bytes, fixture->data, BULK_CHUNK) == 0 &&
                memcmp(bytes + BULK_CHUNK, crc, sizeof(crc)) == 0 &&
                zero_padding(bytes + BULK_CHUNK + 4, BULK_PACKET - 4);
        } else if (kind == (fixture->retry ? 4u : 3u)) {
            static const BYTE tail[] = {0x13, 0x03, 0xd7, 0x02, 0x3f, 0xb9};
            valid = size == BULK_PACKET && memcmp(bytes, tail, sizeof(tail)) == 0 &&
                zero_padding(bytes + sizeof(tail), size - sizeof(tail));
        } else if (kind == (fixture->retry ? 5u : 4u)) {
            valid = fixture_control(bytes, size, "CLOSE\n");
        }
        if (!valid)
            return ERROR_INVALID_DATA;
        ++fixture->writes;
    }
    *done = size;
    return ERROR_SUCCESS;
}

static void test_progress(void *context, UpdateStage stage, unsigned percent)
{
    BulkFixture *fixture = context;
    fixture->stage = stage;
    fixture->percent = percent;
}

static BOOL run_fixture(UpdateFile *file, BYTE *frame, BulkFixture *fixture, HANDLE cancel, UpdateResult *result)
{
    *result = (UpdateResult){0};
    BulkLink link = {.context = fixture, .transfer = test_transfer, .cancel = cancel};
    LARGE_INTEGER start = {0};
    const BOOL ok = SetFilePointerEx(file->file, start, NULL, FILE_BEGIN) &&
        hello(&link, fixture_ticket, result) && upload(&link, file, frame, test_progress, fixture, result);
    finish_bulk(&link);
    return ok;
}

/** Exercise the high-speed wire against a scripted USB receiver without attached hardware. */
int usb_update_test(void)
{
    if (usb_update_package(L"应用.TAR") != UPDATE_PACKAGE_APP ||
        usb_update_package(L"system.kvs") != UPDATE_PACKAGE_SYSTEM ||
        usb_update_package(L"app.tar.gz") != UPDATE_PACKAGE_UNKNOWN ||
        block_crc((const BYTE *)"123456789", 9) != UINT32_C(0xcbf43926))
        return 1;
    FILE *stream = NULL;
    const HANDLE cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
    BYTE *data = malloc(BULK_CHUNK + 2), *frame = malloc(frame_size(BULK_CHUNK));
    int error = 2;
    if (!cancel || !data || !frame || tmpfile_s(&stream))
        goto done;
    for (unsigned i = 0; i < BULK_CHUNK; ++i)
        data[i] = (BYTE)i;
    data[BULK_CHUNK] = 0x13;
    data[BULK_CHUNK + 1] = 0x03;
    UpdateFile file = {.file = (HANDLE)_get_osfhandle(_fileno(stream)),
        .type = UPDATE_PACKAGE_APP, .size = BULK_CHUNK + 2};
    UpdateResult result = {0};
    BulkFixture fixture = {.data = data};
    error = 3;
    if (fwrite(data, (size_t)file.size, 1, stream) != 1 || fflush(stream) ||
        fseek(stream, 0, SEEK_SET) || !digest_file(&file, cancel, test_progress, &fixture, &result) ||
        fixture.stage != UPDATE_DIGEST || fixture.percent != 100)
        goto done;

    static const char *const good[] = {
        "KVMPANEL-BULK 1 READY\n", "SEND 262144\n", "NAK 0\n", "ACK 262144\n",
        "ACK 262146\n", "INSTALLING\n", "STC outdated 0103 0102\n", "OK\n", NULL,
    };
    fixture = (BulkFixture){.data = data, .replies = good, .retry = TRUE};
    error = 4;
    if (!run_fixture(&file, frame, &fixture, cancel, &result) || result.uncertain ||
        fixture.writes != 6 || fixture.stage != UPDATE_INSTALL || fixture.percent != 100 ||
        !wcsstr(result.stc, L"系统镜像 1.3，板端 1.2"))
        goto done;

    static const char *const early_loss[] = {"KVMPANEL-BULK 1 READY\n", "SEND 262144\n", NULL};
    fixture = (BulkFixture){.data = data, .replies = early_loss};
    error = 5;
    if (run_fixture(&file, frame, &fixture, cancel, &result) || result.uncertain ||
        fixture.writes != 3 || !wcsstr(result.message, L"断开"))
        goto done;

    static const char *const late_loss[] = {
        "KVMPANEL-BULK 1 READY\n", "SEND 262144\n", "ACK 262144\n",
        "ACK 262146\n", "INSTALLING\n", NULL,
    };
    fixture = (BulkFixture){.data = data, .replies = late_loss};
    error = 6;
    if (run_fixture(&file, frame, &fixture, cancel, &result) || !result.uncertain ||
        fixture.writes != 4 || fixture.stage != UPDATE_INSTALL)
        goto done;
    fixture = (BulkFixture){.data = data, .replies = late_loss, .bad_padding = TRUE};
    error = 7;
    if (run_fixture(&file, frame, &fixture, cancel, &result) || result.uncertain ||
        fixture.writes != 3 || !wcsstr(result.message, L"填充"))
        goto done;

    static const char *const rejected[] = {
        "KVMPANEL-BULK 1 READY\n", "SEND 262144\n", "ACK 262144\n",
        "ACK 262146\n", "INSTALLING\n", "ERR install\n", NULL,
    };
    fixture = (BulkFixture){.data = data, .replies = rejected};
    error = 8;
    if (run_fixture(&file, frame, &fixture, cancel, &result) || result.uncertain ||
        fixture.writes != 5 || !wcsstr(result.message, L"安装失败"))
        goto done;
    error = 0;
done:
    if (stream)
        fclose(stream);
    if (cancel)
        CloseHandle(cancel);
    free(frame);
    free(data);
    return error;
}
