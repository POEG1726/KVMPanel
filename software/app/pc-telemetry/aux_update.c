/*
 * aux_update.c
 * Created on Nov 25, 2026
 * Author: @POEG1726
 */

#include "aux_update.h"
#include <bcrypt.h>
#include <devguid.h>
#include <io.h>
#include <setupapi.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

enum {
    AUX_BAUD = 1500000, AUX_CHUNK = 4096, AUX_ATTEMPTS = 3,
    AUX_LOGIN_MS = 12000, AUX_FRAME_MS = 30000, AUX_APP_INSTALL_MS = 120000,
    AUX_SYSTEM_INSTALL_MS = 30 * 60 * 1000,
};

typedef struct {
    void *context;
    DWORD (*read)(void *context, void *bytes, DWORD count, DWORD *done);
    DWORD (*write)(void *context, const void *bytes, DWORD count, DWORD *done);
    HANDLE cancel;
    BYTE input[512];
    DWORD next, count;
} AuxLink;

typedef struct {
    HANDLE port;
    wchar_t instance[MAX_DEVICE_ID_LEN];
    ULONGLONG next_presence_check;
} AuxSerial;

typedef enum {
    AUX_REPLY_LINE, AUX_REPLY_LOGIN, AUX_REPLY_PASSWORD, AUX_REPLY_ROOT,
    AUX_REPLY_DENIED, AUX_REPLY_TIMEOUT, AUX_REPLY_IO
} AuxReply;

typedef struct {
    HANDLE file;
    AuxPackage type;
    ULONGLONG size;
    char digest[65];
} AuxFile;

/** Accept the CH343 USB family ID with either a composite-interface or device suffix. */
static BOOL ch343_id(const wchar_t *id)
{
    static const wchar_t prefix[] = L"USB\\VID_1A86&PID_55D3";
    const size_t length = _countof(prefix) - 1;
    return _wcsnicmp(id, prefix, length) == 0 && (!id[length] || id[length] == L'&');
}

/** Read the WCH hardware ID and assigned COM name from present Ports-class devnodes. */
unsigned aux_ports(AuxPort *ports, unsigned capacity)
{
    const HDEVINFO list = SetupDiGetClassDevsW(&GUID_DEVCLASS_PORTS, NULL, NULL, DIGCF_PRESENT);
    if (list == INVALID_HANDLE_VALUE)
        return 0;
    unsigned count = 0;
    for (DWORD index = 0; count < capacity; ++index) {
        SP_DEVINFO_DATA device = {.cbSize = sizeof(device)};
        if (!SetupDiEnumDeviceInfo(list, index, &device))
            break;
        wchar_t ids[512] = {0};
        DWORD type;
        if (!SetupDiGetDeviceRegistryPropertyW(list, &device, SPDRP_HARDWAREID, &type,
                                              (BYTE *)ids, sizeof(ids), NULL) ||
            type != REG_MULTI_SZ)
            continue;
        ids[_countof(ids) - 1] = L'\0';
        const wchar_t *id = ids;
        const wchar_t *end = ids + _countof(ids);
        while (id < end && *id && !ch343_id(id))
            id += wcslen(id) + 1;
        if (id >= end || !*id)
            continue;
        AuxPort port = {0};
        const HKEY key = SetupDiOpenDevRegKey(list, &device, DICS_FLAG_GLOBAL, 0,
                                            DIREG_DEV, KEY_QUERY_VALUE);
        if (key == INVALID_HANDLE_VALUE)
            continue;
        DWORD size = sizeof(port.name);
        const LSTATUS result = RegGetValueW(key, NULL, L"PortName", RRF_RT_REG_SZ,
                                           NULL, port.name, &size);
        RegCloseKey(key);
        if (result == ERROR_SUCCESS && wcsncmp(port.name, L"COM", 3) == 0 && port.name[3] &&
            wcsspn(port.name + 3, L"0123456789") == wcslen(port.name + 3) &&
            SetupDiGetDeviceInstanceIdW(list, &device, port.instance, _countof(port.instance), NULL))
            ports[count++] = port;
    }
    SetupDiDestroyDeviceInfoList(list);
    return count;
}

AuxPackage aux_package_type(const wchar_t *path)
{
    const wchar_t *suffix = wcsrchr(path, L'.');
    if (suffix && _wcsicmp(suffix, L".tar") == 0)
        return AUX_PACKAGE_APP;
    if (suffix && _wcsicmp(suffix, L".kvs") == 0)
        return AUX_PACKAGE_SYSTEM;
    return AUX_PACKAGE_UNKNOWN;
}

static BOOL cancelled(HANDLE event)
{
    return WaitForSingleObject(event, 0) == WAIT_OBJECT_0;
}

static BOOL fail(AuxFailure *failure, const wchar_t *message)
{
    wcscpy_s(failure->message, _countof(failure->message), message);
    return FALSE;
}

static BOOL fail_windows(AuxFailure *failure, const wchar_t *message, DWORD error)
{
    swprintf_s(failure->message, _countof(failure->message), L"%ls（Windows %lu）。", message, error);
    return FALSE;
}

static BOOL fail_cancelled(AuxFailure *failure)
{
    return fail(failure, failure->uncertain ? L"已停止等待板端回复。" : L"已取消串口升级。");
}

/** Check the selected PnP instance in case a removed COM number is reassigned. */
static BOOL present(AuxSerial *serial)
{
    DEVINST device;
    return CM_Locate_DevNodeW(&device, serial->instance, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS;
}

/** Open the selected port exclusively at 1.5 Mbaud body and console settings. */
static BOOL open_serial(AuxSerial *serial, const AuxPort *selected, AuxFailure *failure)
{
    wcscpy_s(serial->instance, _countof(serial->instance), selected->instance);
    if (!present(serial))
        return fail(failure, L"所选 AUX 串口已断开，请重新选择。");
    wchar_t name[24];
    swprintf_s(name, _countof(name), L"\\\\.\\%ls", selected->name);
    serial->port = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (serial->port == INVALID_HANDLE_VALUE)
        return fail_windows(failure, L"无法打开 AUX 串口，请检查连接并关闭占用该端口的程序", GetLastError());
    if (!present(serial))
        return fail(failure, L"所选 AUX 串口已断开，请重新选择。");
    DCB dcb = {.DCBlength = sizeof(dcb)};
    if (!GetCommState(serial->port, &dcb))
        return fail_windows(failure, L"无法读取 AUX 串口配置", GetLastError());
    /* AUX only brings out TX/RX. Preserve all binary bytes and disable flow control. */
    dcb.BaudRate = AUX_BAUD;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fParity = dcb.fOutxCtsFlow = dcb.fOutxDsrFlow = dcb.fDsrSensitivity = FALSE;
    dcb.fOutX = dcb.fInX = dcb.fErrorChar = dcb.fNull = dcb.fAbortOnError = FALSE;
    dcb.fDtrControl = DTR_CONTROL_DISABLE;
    dcb.fRtsControl = RTS_CONTROL_DISABLE;
    COMMTIMEOUTS timeouts = {
        .ReadIntervalTimeout = MAXDWORD, .ReadTotalTimeoutMultiplier = MAXDWORD,
        .ReadTotalTimeoutConstant = 100, .WriteTotalTimeoutConstant = 2000,
    };
    if (!SetCommState(serial->port, &dcb) || !SetCommTimeouts(serial->port, &timeouts) ||
        !PurgeComm(serial->port, PURGE_RXCLEAR | PURGE_TXCLEAR))
        return fail_windows(failure, L"无法配置 AUX 串口为 1,500,000 baud", GetLastError());
    if (!GetCommState(serial->port, &dcb))
        return fail_windows(failure, L"无法确认 AUX 串口配置", GetLastError());
    if (dcb.BaudRate != AUX_BAUD)
        return fail(failure, L"AUX 串口驱动未接受 1,500,000 baud。");
    return TRUE;
}

static DWORD serial_read(void *context, void *bytes, DWORD count, DWORD *done)
{
    AuxSerial *serial = context;
    if (!ReadFile(serial->port, bytes, count, done, NULL))
        return GetLastError();
    const ULONGLONG now = GetTickCount64();
    if (!*done && now >= serial->next_presence_check) {
        serial->next_presence_check = now + 250;
        if (!present(serial))
            return ERROR_DEVICE_NOT_CONNECTED;
    }
    return ERROR_SUCCESS;
}

static DWORD serial_write(void *context, const void *bytes, DWORD count, DWORD *done)
{
    AuxSerial *serial = context;
    return WriteFile(serial->port, bytes, count, done, NULL) ? ERROR_SUCCESS : GetLastError();
}

static BOOL link_io_error(AuxFailure *failure, DWORD error)
{
    return fail_windows(failure, L"AUX 串口断开或读写失败", error);
}

static BOOL send_bytes(AuxLink *link, const void *bytes, DWORD size, AuxFailure *failure)
{
    const BYTE *next = bytes;
    while (size) {
        if (cancelled(link->cancel))
            return fail_cancelled(failure);
        DWORD count = 0;
        const DWORD error = link->write(link->context, next, size, &count);
        if (error || !count)
            return link_io_error(failure, error ? error : ERROR_TIMEOUT);
        size -= count;
        next += count;
    }
    return TRUE;
}

static BOOL send_text(AuxLink *link, const char *text, AuxFailure *failure)
{
    return send_bytes(link, text, (DWORD)strlen(text), failure);
}

/** Recognize only the standard Debian getty, PAM and root prompts. */
static AuxReply console_prompt(const char *text, size_t length)
{
    static const char login[] = " login: ";
    if (length > sizeof(login) - 1 &&
        strcmp(text + length - (sizeof(login) - 1), login) == 0 &&
        strspn(text, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_") ==
            length - (sizeof(login) - 1))
        return AUX_REPLY_LOGIN;
    if (strcmp(text, "Password: ") == 0)
        return AUX_REPLY_PASSWORD;
    if (length >= 9 && strncmp(text, "root@", 5) == 0 && strchr(text + 5, ':') &&
        strcmp(text + length - 2, "# ") == 0)
        return AUX_REPLY_ROOT;
    return AUX_REPLY_LINE;
}

/** Read one response without losing buffered bytes across prompt and frame boundaries. */
static AuxReply receive(AuxLink *link, char *line, size_t capacity, AuxReply expected,
                        ULONGLONG deadline, AuxFailure *failure)
{
    size_t length = 0;
    BOOL discard = FALSE;
    unsigned escape = 0;
    const BOOL console = expected != AUX_REPLY_LINE;
    while (GetTickCount64() < deadline) {
        if (cancelled(link->cancel)) {
            fail_cancelled(failure);
            return AUX_REPLY_IO;
        }
        if (link->next == link->count) {
            link->next = link->count = 0;
            const DWORD error = link->read(link->context, link->input, sizeof(link->input), &link->count);
            if (error) {
                link_io_error(failure, error);
                return AUX_REPLY_IO;
            }
            if (!link->count)
                continue;
        }
        const BYTE byte = link->input[link->next++];
        /* Bash readline can surround an otherwise ordinary prompt with CSI sequences. */
        if (console && (byte == 0x1b || escape)) {
            if (byte == 0x1b)
                escape = 1;
            else if (escape == 1)
                escape = byte == '[' ? 2u : 0u;
            else if (byte >= 0x40 && byte <= 0x7e)
                escape = 0;
            continue;
        }
        if (byte == '\n') {
            if (length && line[length - 1] == '\r')
                line[--length] = 0;
            if (!discard && length) {
                if (!console)
                    return AUX_REPLY_LINE;
                if (strcmp(line, "Login incorrect") == 0 || strcmp(line, "Authentication failure") == 0)
                    return AUX_REPLY_DENIED;
            }
            length = 0;
            discard = FALSE;
        } else if (length + 1 == capacity || !byte) {
            discard = TRUE;
        } else if (!discard) {
            line[length++] = (char)byte;
            line[length] = 0;
            if (console && byte == ' ') {
                const AuxReply reply = console_prompt(line, length);
                if (reply == expected || reply == AUX_REPLY_ROOT ||
                    (expected == AUX_REPLY_ROOT && reply != AUX_REPLY_LINE))
                    return reply;
            }
        }
    }
    return AUX_REPLY_TIMEOUT;
}

/** Start the updater only after this connection authenticates as Debian root. */
static BOOL authenticate(AuxLink *link, const char *password, AuxFailure *failure)
{
    static const char command[] = "exec /usr/sbin/kvmd --serial-update\r";
    char line[256];
    if (!send_text(link, "\r", failure))
        return FALSE;
    ULONGLONG deadline = GetTickCount64() + AUX_LOGIN_MS;
    AuxReply reply = receive(link, line, sizeof(line), AUX_REPLY_LOGIN, deadline, failure);
    if (reply == AUX_REPLY_ROOT) {
        /* A previous terminal can leave a shell open. Reauthenticate on a fresh getty. */
        if (!send_text(link, "exit\r", failure))
            return FALSE;
        deadline = GetTickCount64() + AUX_LOGIN_MS;
        reply = receive(link, line, sizeof(line), AUX_REPLY_LOGIN, deadline, failure);
    }
    if (reply == AUX_REPLY_IO)
        return FALSE;
    if (reply != AUX_REPLY_LOGIN)
        return fail(failure, L"未收到 Debian 登录提示。请确认板端已启动并已设置 root 密码。");
    if (!send_text(link, "root\r", failure))
        return FALSE;
    deadline = GetTickCount64() + AUX_LOGIN_MS;
    reply = receive(link, line, sizeof(line), AUX_REPLY_PASSWORD, deadline, failure);
    if (reply == AUX_REPLY_IO)
        return FALSE;
    if (reply != AUX_REPLY_PASSWORD)
        return fail(failure, L"板端未请求 root 密码。");
    if (!send_text(link, password, failure) || !send_text(link, "\r", failure))
        return FALSE;
    deadline = GetTickCount64() + AUX_LOGIN_MS;
    reply = receive(link, line, sizeof(line), AUX_REPLY_ROOT, deadline, failure);
    if (reply == AUX_REPLY_IO)
        return FALSE;
    if (reply != AUX_REPLY_ROOT)
        return fail(failure, L"Debian root 登录失败，请检查密码和板端登录状态。");
    if (!send_text(link, command, failure))
        return FALSE;
    deadline = GetTickCount64() + AUX_LOGIN_MS;
    do {
        reply = receive(link, line, sizeof(line), AUX_REPLY_LINE, deadline, failure);
        if (reply == AUX_REPLY_LINE && strcmp(line, "KVMPANEL-UPDATE 1 READY") == 0)
            return TRUE;
    } while (reply == AUX_REPLY_LINE);
    return reply == AUX_REPLY_IO ? FALSE :
        fail(failure, L"板端升级程序未就绪，请检查 Debian 镜像是否支持 AUX 串口升级。");
}

/** Decode the board's stable error codes only, keeping serial text out of the UI. */
static BOOL expect_line(AuxLink *link, char line[128], DWORD timeout, AuxFailure *failure)
{
    const AuxReply reply = receive(link, line, 128, AUX_REPLY_LINE, GetTickCount64() + timeout, failure);
    if (reply == AUX_REPLY_IO)
        return FALSE;
    if (reply != AUX_REPLY_LINE)
        return fail(failure, L"等待板端升级回复超时。");
    if (strncmp(line, "ERR ", 4) == 0) {
        static const struct { const char *code; const wchar_t *message; } errors[] = {
            {"header", L"板端拒绝升级请求格式。"},
            {"size", L"升级包超出板端允许的大小。"},
            {"busy", L"板端正处理另一项升级。"},
            {"storage", L"板端无法存储升级包，请检查剩余空间。"},
            {"receive", L"板端未能接收完整升级包。"},
            {"checksum", L"板端校验升级包失败。"},
            {"package", L"板端拒绝升级包内容。"},
            {"install", L"板端安装失败，请查看板端日志。"},
            {"timeout", L"板端等待串口数据超时。"},
            {"cancelled", L"板端已取消升级。"},
        };
        failure->uncertain = FALSE;
        for (unsigned i = 0; i < _countof(errors); ++i) {
            if (strcmp(line + 4, errors[i].code) == 0)
                return fail(failure, errors[i].message);
        }
        return fail(failure, L"板端拒绝升级，请查看板端日志。");
    }
    return TRUE;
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

/** Stop and wait for each exact cumulative acknowledgement before advancing the file. */
static BOOL upload(AuxLink *link, const AuxFile *file, AuxProgress progress, void *context,
                   AuxFailure *failure)
{
    char request[128], reply[128];
    sprintf_s(request, sizeof(request), "BEGIN %s %llu %s\n",
              file->type == AUX_PACKAGE_APP ? "app" : "system", file->size, file->digest);
    if (!send_text(link, request, failure) || !expect_line(link, reply, AUX_FRAME_MS, failure))
        return FALSE;
    if (strcmp(reply, "SEND 4096") != 0)
        return fail(failure, L"板端分块大小或升级协议不匹配。");

    progress(context, AUX_UPLOAD, 0);
    unsigned shown = 0;
    for (ULONGLONG offset = 0; offset < file->size;) {
        const DWORD size = (DWORD)min(file->size - offset, AUX_CHUNK);
        BYTE frame[AUX_CHUNK + 4];
        DWORD count;
        if (!ReadFile(file->file, frame, size, &count, NULL))
            return fail_windows(failure, L"无法读取升级包", GetLastError());
        if (count != size)
            return fail(failure, L"升级包在发送时长度发生变化。");
        const uint32_t crc = block_crc(frame, size);
        for (unsigned i = 0; i < 4; ++i)
            frame[size + i] = (BYTE)(crc >> (i * 8));

        char acknowledgment[32], retransmit[32];
        sprintf_s(acknowledgment, sizeof(acknowledgment), "ACK %llu", offset + size);
        sprintf_s(retransmit, sizeof(retransmit), "NAK %llu", offset);
        for (unsigned attempt = 0; attempt < AUX_ATTEMPTS; ++attempt) {
            failure->uncertain = offset + size == file->size;
            if (!send_bytes(link, frame, size + 4, failure) ||
                !expect_line(link, reply, AUX_FRAME_MS, failure))
                return FALSE;
            if (strcmp(reply, acknowledgment) == 0)
                break;
            if (strcmp(reply, retransmit) != 0)
                return fail(failure, L"板端回复的累计字节数有误，已停止发送。");
            failure->uncertain = FALSE;
            if (attempt + 1 == AUX_ATTEMPTS)
                return fail(failure, L"连续三次分块校验失败，已停止发送。");
        }
        offset += size;
        const unsigned percent = (unsigned)(offset * 100 / file->size);
        if (percent != shown) {
            progress(context, AUX_UPLOAD, percent);
            shown = percent;
        }
    }

    progress(context, AUX_VERIFY, 100);
    if (!expect_line(link, reply, AUX_APP_INSTALL_MS, failure))
        return FALSE;
    if (strcmp(reply, "INSTALLING") != 0)
        return fail(failure, L"板端未确认升级包已校验。");
    progress(context, AUX_INSTALL, 100);
    const DWORD install_timeout = file->type == AUX_PACKAGE_APP ? AUX_APP_INSTALL_MS : AUX_SYSTEM_INSTALL_MS;
    if (!expect_line(link, reply, install_timeout, failure))
        return FALSE;
    if (file->type == AUX_PACKAGE_APP && strncmp(reply, "STC ", 4) == 0) {
        stc_status(reply, failure->stc, _countof(failure->stc));
        if (!expect_line(link, reply, AUX_FRAME_MS, failure))
            return FALSE;
    }
    if (strcmp(reply, "OK") != 0)
        return fail(failure, L"板端返回未知安装结果。");
    failure->uncertain = FALSE;
    return TRUE;
}

/** Hold one read-only file handle through digest and upload to pin the exact input. */
static BOOL open_package(AuxFile *file, const wchar_t *path, AuxFailure *failure)
{
    file->type = aux_package_type(path);
    if (file->type == AUX_PACKAGE_UNKNOWN)
        return fail(failure, L"请选择应用升级包（.tar）或系统升级包（.kvs）。");
    file->file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (file->file == INVALID_HANDLE_VALUE)
        return fail_windows(failure, L"无法打开升级包", GetLastError());
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file->file, &size))
        return fail_windows(failure, L"无法读取升级包大小", GetLastError());
    const LONGLONG limit = (file->type == AUX_PACKAGE_APP ? 256LL : 1536LL) * 1024 * 1024;
    if (size.QuadPart <= 0 || size.QuadPart > limit)
        return fail(failure, L"升级包为空或超出允许大小（应用 256 MiB，系统 1536 MiB）。");
    file->size = (ULONGLONG)size.QuadPart;
    return TRUE;
}

/** Stream the complete file through Windows CNG and rewind it for the upload. */
static BOOL digest_file(AuxFile *file, HANDLE cancel, AuxProgress progress,
                        void *context, AuxFailure *failure)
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
    progress(context, AUX_DIGEST, 0);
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
            progress(context, AUX_DIGEST, percent);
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

BOOL aux_update(const AuxPort *port, const wchar_t *path, char password[AUX_PASSWORD_BYTES],
                HANDLE cancel, AuxProgress progress, void *context, AuxFailure *failure)
{
    *failure = (AuxFailure){0};
    AuxFile file = {.file = INVALID_HANDLE_VALUE};
    AuxSerial serial = {.port = INVALID_HANDLE_VALUE};
    AuxLink link = {.context = &serial, .read = serial_read, .write = serial_write, .cancel = cancel};
    BOOL success = FALSE;
    if (open_package(&file, path, failure) && digest_file(&file, cancel, progress, context, failure)) {
        progress(context, AUX_CONNECT, 0);
        if (open_serial(&serial, port, failure)) {
            success = authenticate(&link, password, failure);
            SecureZeroMemory(password, AUX_PASSWORD_BYTES);
            if (success)
                success = upload(&link, &file, progress, context, failure);
        }
    }
    SecureZeroMemory(password, AUX_PASSWORD_BYTES);
    if (serial.port != INVALID_HANDLE_VALUE)
        CloseHandle(serial.port);
    if (file.file != INVALID_HANDLE_VALUE)
        CloseHandle(file.file);
    return success;
}

typedef struct {
    const char *replies;
    size_t reply_offset;
    BYTE sent[2 * (AUX_CHUNK + 4) + 512];
    size_t sent_count;
    AuxStage stage;
    unsigned percent;
} AuxFixture;

static DWORD test_read(void *context, void *bytes, DWORD count, DWORD *done)
{
    AuxFixture *fixture = context;
    const char *remaining = fixture->replies + fixture->reply_offset;
    *done = (DWORD)min(min(strlen(remaining), count), 7);
    memcpy(bytes, remaining, *done);
    fixture->reply_offset += *done;
    return *done ? ERROR_SUCCESS : ERROR_DEVICE_NOT_CONNECTED;
}

static DWORD test_write(void *context, const void *bytes, DWORD count, DWORD *done)
{
    AuxFixture *fixture = context;
    *done = (DWORD)min(count, 743);
    if (*done > sizeof(fixture->sent) - fixture->sent_count)
        return ERROR_WRITE_FAULT;
    memcpy(fixture->sent + fixture->sent_count, bytes, *done);
    fixture->sent_count += *done;
    return ERROR_SUCCESS;
}

static void test_progress(void *context, AuxStage stage, unsigned percent)
{
    AuxFixture *fixture = context;
    fixture->stage = stage;
    fixture->percent = percent;
}

static BOOL test_login(AuxLink *link, AuxFixture *fixture)
{
    static const char sent[] = "\rexit\rroot\rtest-password\rexec /usr/sbin/kvmd --serial-update\r";
    static const char denied[] = "\rroot\rincorrect\r";
    AuxFailure failure = {0};
    fixture->replies = "\r\n\x1b[?2004hroot@kvmpanel:~# \r\nDebian\r\nkvmpanel login: "
        "root\r\nPassword: \r\nLast login...\r\n\x1b[?2004hroot@kvmpanel:~# "
        "\x1b[?2004l\r\nKVMPANEL-UPDATE 1 READY\n";
    if (!authenticate(link, "test-password", &failure) ||
        fixture->sent_count != sizeof(sent) - 1 || memcmp(fixture->sent, sent, sizeof(sent) - 1) != 0)
        return FALSE;
    *fixture = (AuxFixture){.replies = "\r\nkvmpanel login: root\r\nPassword: "
        "\r\nLogin incorrect\r\nkvmpanel login: "};
    link->next = link->count = 0;
    return !authenticate(link, "incorrect", &failure) && fixture->sent_count == sizeof(denied) - 1 &&
        memcmp(fixture->sent, denied, sizeof(denied) - 1) == 0 && wcsstr(failure.message, L"登录失败");
}

static BOOL test_upload(AuxLink *link, AuxFixture *fixture, const AuxFile *file, const BYTE *data)
{
    static const char header[] = "BEGIN system 4098 "
        "f95e6898544767356550d92416dd161d62833c96aa5cb90919fa7203f88292fa\n";
    static const BYTE first_crc[] = {0x82, 0x20, 0x91, 0xa2};
    static const BYTE last_frame[] = {0x13, 0x03, 0xd7, 0x02, 0x3f, 0xb9};
    const size_t first = sizeof(header) - 1, retry = first + AUX_CHUNK + 4;
    const size_t last = retry + AUX_CHUNK + 4;
    LARGE_INTEGER start = {0};
    AuxFailure failure = {0};
    *fixture = (AuxFixture){.replies = "SEND 4096\r\nNAK 0\nACK 4096\nACK 4098\nINSTALLING\nOK\n"};
    link->next = link->count = 0;
    if (!upload(link, file, test_progress, fixture, &failure) || failure.uncertain ||
        fixture->stage != AUX_INSTALL || fixture->percent != 100 ||
        fixture->sent_count != last + sizeof(last_frame) ||
        memcmp(fixture->sent, header, first) || memcmp(fixture->sent + first, data, AUX_CHUNK) ||
        memcmp(fixture->sent + first + AUX_CHUNK, first_crc, sizeof(first_crc)) ||
        memcmp(fixture->sent + first, fixture->sent + retry, AUX_CHUNK + 4) ||
        memcmp(fixture->sent + last, last_frame, sizeof(last_frame)))
        return FALSE;
    *fixture = (AuxFixture){.replies = "SEND 4096\n"};
    link->next = link->count = 0;
    if (!SetFilePointerEx(file->file, start, NULL, FILE_BEGIN) ||
        upload(link, file, test_progress, fixture, &failure) || failure.uncertain ||
        fixture->sent_count != retry || !wcsstr(failure.message, L"断开"))
        return FALSE;
    *fixture = (AuxFixture){.replies = "SEND 4096\nACK 4096\nACK 4098\nINSTALLING\n"};
    link->next = link->count = 0;
    if (!SetFilePointerEx(file->file, start, NULL, FILE_BEGIN) ||
        upload(link, file, test_progress, fixture, &failure) || !failure.uncertain ||
        fixture->stage != AUX_INSTALL)
        return FALSE;
    *fixture = (AuxFixture){.replies = "SEND 4096\nACK 4096\nACK 4098\nINSTALLING\nERR install\n"};
    link->next = link->count = 0;
    if (!SetFilePointerEx(file->file, start, NULL, FILE_BEGIN) ||
        upload(link, file, test_progress, fixture, &failure) || failure.uncertain ||
        !wcsstr(failure.message, L"安装失败"))
        return FALSE;
    *fixture = (AuxFixture){.replies = "SEND 4096\nACK 4096\nACK 4098\nINSTALLING\nSTC outdated 0103 0102\nOK\n"};
    link->next = link->count = 0;
    AuxFile app = *file;
    app.type = AUX_PACKAGE_APP;
    return SetFilePointerEx(file->file, start, NULL, FILE_BEGIN) &&
        upload(link, &app, test_progress, fixture, &failure) && !failure.uncertain &&
        wcsstr(failure.stc, L"系统预期版本较新") && wcsstr(failure.stc, L"系统镜像 1.3，板端 1.2");
}

/** Exercise the actual login transcript, wire encoding, retry and disconnect paths without COM. */
int aux_update_test(void)
{
    if (!ch343_id(L"USB\\VID_1A86&PID_55D3&MI_00") ||
        !ch343_id(L"USB\\VID_1a86&PID_55d3") || ch343_id(L"USB\\VID_1A86&PID_55D4") ||
        aux_package_type(L"应用.TAR") != AUX_PACKAGE_APP ||
        aux_package_type(L"system.kvs") != AUX_PACKAGE_SYSTEM ||
        aux_package_type(L"app.tar.gz") != AUX_PACKAGE_UNKNOWN ||
        block_crc((const BYTE *)"123456789", 9) != UINT32_C(0xcbf43926))
        return 1;
    const HANDLE cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!cancel)
        return 2;
    AuxFixture fixture = {0};
    AuxLink link = {.context = &fixture, .read = test_read, .write = test_write, .cancel = cancel};
    if (!test_login(&link, &fixture)) {
        CloseHandle(cancel);
        return 3;
    }
    FILE *stream = NULL;
    if (tmpfile_s(&stream)) {
        CloseHandle(cancel);
        return 4;
    }
    AuxFile file = {.file = (HANDLE)_get_osfhandle(_fileno(stream)), .type = AUX_PACKAGE_SYSTEM,
        .size = AUX_CHUNK + 2};
    AuxFailure failure = {0};
    BYTE data[AUX_CHUNK + 2];
    for (unsigned i = 0; i < AUX_CHUNK; ++i)
        data[i] = (BYTE)i;
    data[AUX_CHUNK] = 0x13;
    data[AUX_CHUNK + 1] = 0x03;
    const BOOL ok = fwrite(data, sizeof(data), 1, stream) == 1 &&
        fflush(stream) == 0 && fseek(stream, 0, SEEK_SET) == 0 &&
        digest_file(&file, cancel, test_progress, &fixture, &failure) &&
        fixture.stage == AUX_DIGEST && fixture.percent == 100 &&
        test_upload(&link, &fixture, &file, data);
    fclose(stream);
    CloseHandle(cancel);
    return ok ? 0 : 5;
}
