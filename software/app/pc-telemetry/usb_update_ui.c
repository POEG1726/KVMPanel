/*
 * usb_update_ui.c
 * Created on Nov 25, 2026
 * Author: @POEG1726
 */

#include "usb_update.h"
#include "companion_ui.h"
#include <commctrl.h>
#include <commdlg.h>
#include <stdlib.h>
#include <wchar.h>

enum {
    IDC_USER = 500, IDC_PATH, IDC_BROWSE, IDC_PASSWORD,
    IDC_START, IDC_CANCEL, IDC_PROGRESS, IDC_STATUS,
    WM_UPDATE_PROGRESS = WM_APP + 20, WM_UPDATE_DONE, UPDATE_PATH_CHARS = 32768,
};

typedef struct {
    HWND window;
    HANDLE cancel, authorization_done;
    wchar_t path[UPDATE_PATH_CHARS];
    char username[UPDATE_USER_BYTES], password[UPDATE_PASSWORD_BYTES];
    UpdateAccess *authorization;
    UpdateResult result;
} UpdateJob;

static const wchar_t window_class[] = L"KVMPanelUsbUpdate";
static HWND window;
static HANDLE worker, usb_wake;
static UpdateJob *job;
static UINT dpi;
static volatile LONG shutting_down;
static SRWLOCK authorization_lock = SRWLOCK_INIT;
static UpdateJob *pending;

void usb_update_ui_init(HANDLE wake)
{
    usb_wake = wake;
}

static int px(int length)
{
    return MulDiv(length, (int)dpi, 96);
}

static HWND control(HWND parent, const wchar_t *type, const wchar_t *label, DWORD style,
                    int id, int x, int y, int width, int height)
{
    const DWORD border = wcscmp(type, L"EDIT") == 0 ? WS_EX_CLIENTEDGE : 0;
    HWND child = CreateWindowExW(border, type, label, WS_CHILD | WS_VISIBLE | style,
        px(x), px(y), px(width), px(height), parent, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(child, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    return child;
}

static void status_text(const wchar_t *text)
{
    SetDlgItemTextW(window, IDC_STATUS, text);
}



static void busy(BOOL running)
{
    const int controls[] = {IDC_USER, IDC_PATH, IDC_BROWSE, IDC_PASSWORD};
    for (unsigned i = 0; i < _countof(controls); ++i)
        EnableWindow(GetDlgItem(window, controls[i]), !running);
    EnableWindow(GetDlgItem(window, IDC_START), !running);
    EnableWindow(GetDlgItem(window, IDC_CANCEL), running);
    SetDlgItemTextW(window, IDC_CANCEL, L"取消");
}

/** Choose either of the board-supported package formats through the native file picker. */
static void browse_package(void)
{
    static const wchar_t filter[] =
        L"KVMPanel 升级包 (*.tar;*.kvs)\0*.tar;*.kvs\0"
        L"应用升级包 (*.tar)\0*.tar\0系统升级包 (*.kvs)\0*.kvs\0";
    wchar_t path[UPDATE_PATH_CHARS] = {0};
    GetDlgItemTextW(window, IDC_PATH, path, _countof(path));
    OPENFILENAMEW picker = {.lStructSize = sizeof(picker), .hwndOwner = window,
        .lpstrFilter = filter, .nFilterIndex = 1, .lpstrFile = path, .nMaxFile = _countof(path),
        .Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR,
        .lpstrTitle = L"选择 KVMPanel 升级包"};
    if (GetOpenFileNameW(&picker)) {
        if (usb_update_package(path) == UPDATE_PACKAGE_UNKNOWN)
            status_text(L"请选择应用升级包（.tar）或系统升级包（.kvs）。");
        else
            SetDlgItemTextW(window, IDC_PATH, path);
    } else if (CommDlgExtendedError()) {
        status_text(L"Windows 无法打开升级包选择窗口。");
    }
}

static void post_progress(void *context, UpdateStage stage, unsigned percent)
{
    const UpdateJob *running = context;
    PostMessageW(running->window, WM_UPDATE_PROGRESS, (WPARAM)stage, (LPARAM)percent);
}



/** The normal HID worker is the sole owner of the management interface. */
UsbResult usb_update_ui_service(Usb *usb)
{
    if (!usb_input_event(usb))
        return USB_OK;
    AcquireSRWLockExclusive(&authorization_lock);
    UpdateJob *request = pending;
    pending = NULL;
    ReleaseSRWLockExclusive(&authorization_lock);
    if (!request)
        return USB_OK;

    UpdateAccess *access = request->authorization;
    UsbResult status = USB_OK;
    if (WaitForSingleObject(request->cancel, 0) == WAIT_OBJECT_0) {
        wcscpy_s(request->result.message, _countof(request->result.message), L"已取消 USB 升级。");
    } else if (!usb_update_location(usb_parent(usb), access->location)) {
        wcscpy_s(request->result.message, _countof(request->result.message),
                 L"无法确认 KVMPanel 所在的 USB 接口，当前连接无法切换升级模式。");
    } else {
        status = companion_update_enroll(usb, request->username, request->password,
                                         request->cancel, access, &request->result);
        if (access->may_switch)
            status = USB_LOST;
    }
    SetEvent(request->authorization_done);
    return status;
}

/** Withdraw a queued request on cancel, or wait for the HID worker to release an active one. */
static BOOL authorize(void *context, UpdateAccess *access, UpdateResult *result)
{
    UpdateJob *running = context;
    running->authorization = access;
    AcquireSRWLockExclusive(&authorization_lock);
    pending = running;
    ReleaseSRWLockExclusive(&authorization_lock);
    SetEvent(usb_wake);
    const HANDLE signals[] = {running->authorization_done, running->cancel};
    const DWORD status = WaitForMultipleObjects(_countof(signals), signals, FALSE, 12000);
    if (status != WAIT_OBJECT_0) {
        AcquireSRWLockExclusive(&authorization_lock);
        const BOOL withdrawn = pending == running;
        if (withdrawn)
            pending = NULL;
        ReleaseSRWLockExclusive(&authorization_lock);
        if (withdrawn) {
            wcscpy_s(result->message, _countof(result->message), status == WAIT_OBJECT_0 + 1
                ? L"已取消 USB 升级。"
                : L"未连接到支持 HID 管理的 KVMPanel。请核对 Download/COMM 连接和板端 USB 设置。");
        } else {
            WaitForSingleObject(running->authorization_done, INFINITE);
        }
    }
    SecureZeroMemory(running->password, sizeof(running->password));
    return access->ticket[0] != '\0';
}

static BOOL closing(void *context)
{
    (void)context;
    return InterlockedCompareExchange(&shutting_down, 0, 0) != 0;
}

static DWORD WINAPI update_worker(void *context)
{
    UpdateJob *running = context;
    const BOOL ok = usb_update_file(running->path, running->cancel, authorize, post_progress,
                                    closing, running, &running->result);
    SecureZeroMemory(running->password, sizeof(running->password));
    PostMessageW(running->window, WM_UPDATE_DONE, (WPARAM)ok, 0);
    return 0;
}

/** Copy the password into worker-owned memory and clear the edit field. */
static BOOL read_credentials(UpdateJob *running)
{
    wchar_t username[UPDATE_USER_CHARS + 1], password[UPDATE_PASSWORD_CHARS + 1];
    const UINT user_length = GetDlgItemTextW(window, IDC_USER, username, _countof(username));
    const UINT pass_length = GetDlgItemTextW(window, IDC_PASSWORD, password, _countof(password));
    SetDlgItemTextW(window, IDC_PASSWORD, L"");
    const BOOL valid = user_length && pass_length &&
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, username, -1, running->username,
                            sizeof(running->username), NULL, NULL) > 0 &&
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, password, -1, running->password,
                            sizeof(running->password), NULL, NULL) > 0;
    SecureZeroMemory(password, sizeof(password));
    return valid;
}

static void free_job(void)
{
    if (job->cancel)
        CloseHandle(job->cancel);
    if (job->authorization_done)
        CloseHandle(job->authorization_done);
    SecureZeroMemory(job->password, sizeof(job->password));
    free(job);
    job = NULL;
}

static void start_update(void)
{
    job = calloc(1, sizeof(*job));
    if (!job) {
        status_text(L"无法启动升级任务。");
        return;
    }
    job->window = window;
    GetDlgItemTextW(window, IDC_PATH, job->path, _countof(job->path));
    if (usb_update_package(job->path) == UPDATE_PACKAGE_UNKNOWN) {
        status_text(L"请选择应用升级包（.tar）或系统升级包（.kvs）。");
    } else if (!read_credentials(job)) {
        status_text(L"请输入 KVMPanel 账号和密码。");
    } else {
        job->cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
        job->authorization_done = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (job->cancel && job->authorization_done)
            worker = CreateThread(NULL, 0, update_worker, job, 0, NULL);
        if (worker) {
            busy(TRUE);
            SendDlgItemMessageW(window, IDC_PROGRESS, PBM_SETPOS, 0, 0);
            status_text(L"正在读取升级包…");
            return;
        }
        status_text(L"无法启动升级任务。");
    }
    free_job();
}

static void display_progress(UpdateStage stage, unsigned percent)
{
    static const wchar_t *const labels[] = {
        L"正在计算升级包 SHA-256", L"正在通过 HID 登录并申请升级模式",
        L"等待 WinUSB 升级接口", L"正在通过 USB 2.0 High-Speed Bulk 发送升级包",
        L"板端正在校验升级包", L"板端正在安装升级包", L"等待恢复普通 USB 功能",
    };
    wchar_t text[120];
    if (stage == UPDATE_DIGEST || stage == UPDATE_UPLOAD)
        swprintf_s(text, _countof(text), L"%ls · %u%%", labels[stage], percent);
    else
        swprintf_s(text, _countof(text), L"%ls…", labels[stage]);
    if (stage >= UPDATE_VERIFY)
        SetDlgItemTextW(window, IDC_CANCEL, L"停止等待");
    if (stage == UPDATE_RESTORE)
        EnableWindow(GetDlgItem(window, IDC_CANCEL), FALSE);
    else
        SendDlgItemMessageW(window, IDC_PROGRESS, PBM_SETPOS, percent, 0);
    if (stage == UPDATE_RESTORE || WaitForSingleObject(job->cancel, 0) != WAIT_OBJECT_0)
        status_text(text);
}

/** Report transfer/install status separately from restoration of the normal USB profile. */
static void done(BOOL ok)
{
    WaitForSingleObject(worker, INFINITE);
    CloseHandle(worker);
    worker = NULL;
    busy(FALSE);
    const wchar_t *headline = job->result.message;
    if (ok) {
        SendDlgItemMessageW(window, IDC_PROGRESS, PBM_SETPOS, 100, 0);
        headline = usb_update_package(job->path) == UPDATE_PACKAGE_SYSTEM
            ? L"系统升级已写入备用槽。重启 KVMPanel 后切换系统。"
            : L"应用升级完成，板端已确认新版本启动。";
    }
    wchar_t text[370];
    const wchar_t *usb_state = job->result.restore_pending
        ? L"\r\n普通 USB 功能尚未重连，等待板端恢复后再操作。"
        : ok ? L"\r\nKVMPanel 已恢复普通 USB 模式。" : L"";
    swprintf_s(text, _countof(text), L"%ls%ls%ls%ls", headline,
        job->result.uncertain ? L"\r\n板端可能仍在校验或安装。确认结果后再重试。" : L"",
        usb_state,
        ok && job->result.stc[0] ? L"\r\n" : L"");
    if (ok)
        wcscat_s(text, _countof(text), job->result.stc);
    status_text(text);
    free_job();
}

static void create_controls(HWND current)
{
    control(current, L"STATIC", L"连接 Download/COMM。升级期间键鼠、音频、虚拟介质及其它普通 USB 功能会暂时断开。",
            0, 0, 18, 16, 513, 39);
    control(current, L"STATIC", L"KVMPanel 账号", 0, 0, 18, 62, 116, 20);
    HWND username = control(current, L"EDIT", L"admin", WS_TABSTOP | ES_AUTOHSCROLL,
                            IDC_USER, 140, 58, 287, 24);
    SendMessageW(username, EM_SETLIMITTEXT, UPDATE_USER_CHARS, 0);
    control(current, L"STATIC", L"密码", 0, 0, 18, 100, 116, 20);
    HWND password = control(current, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL | ES_PASSWORD,
                            IDC_PASSWORD, 140, 96, 287, 24);
    SendMessageW(password, EM_SETLIMITTEXT, UPDATE_PASSWORD_CHARS, 0);
    control(current, L"STATIC", L"升级包", 0, 0, 18, 138, 116, 20);
    HWND path = control(current, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL | ES_READONLY,
                        IDC_PATH, 140, 134, 286, 24);
    SendMessageW(path, EM_SETLIMITTEXT, UPDATE_PATH_CHARS - 1, 0);
    control(current, L"BUTTON", L"浏览…", WS_TABSTOP, IDC_BROWSE, 437, 133, 94, 26);
    control(current, PROGRESS_CLASSW, L"", PBS_SMOOTH, IDC_PROGRESS, 18, 177, 513, 12);
    SendDlgItemMessageW(current, IDC_PROGRESS, PBM_SETRANGE32, 0, 100);
    control(current, L"STATIC", L"请选择升级包，并输入有更新权限的 KVMPanel 账号和密码。",
            0, IDC_STATUS, 18, 199, 513, 67);
    control(current, L"BUTTON", L"开始升级", WS_TABSTOP, IDC_START, 319, 274, 101, 30);
    control(current, L"BUTTON", L"取消", WS_TABSTOP, IDC_CANCEL, 430, 274, 101, 30);
    EnableWindow(GetDlgItem(current, IDC_CANCEL), FALSE);
}

static LRESULT CALLBACK update_proc(HWND current, UINT message, WPARAM wp, LPARAM lp)
{
    switch (message) {
    case WM_CREATE:
        window = current;
        create_controls(current);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_CANCEL && worker) {
            SetEvent(job->cancel);
            EnableWindow(GetDlgItem(current, IDC_CANCEL), FALSE);
            status_text(L"正在停止 USB 传输…");
        } else if (!worker && LOWORD(wp) == IDC_BROWSE) {
            browse_package();
        } else if (!worker && LOWORD(wp) == IDC_START) {
            start_update();
        }
        return 0;
    case WM_UPDATE_PROGRESS:
        if (worker)
            display_progress((UpdateStage)wp, (unsigned)lp);
        return 0;
    case WM_UPDATE_DONE:
        if (worker)
            done((BOOL)wp);
        return 0;
    case WM_CLOSE:
        SetDlgItemTextW(current, IDC_PASSWORD, L"");
        ShowWindow(current, SW_HIDE);
        return 0;
    case WM_DESTROY:
        window = NULL;
        return 0;
    }
    return DefWindowProcW(current, message, wp, lp);
}

void usb_update_ui_show(HWND owner)
{
    if (!window) {
        const INITCOMMONCONTROLSEX controls = {.dwSize = sizeof(controls), .dwICC = ICC_PROGRESS_CLASS};
        InitCommonControlsEx(&controls);
        const HINSTANCE instance = GetModuleHandleW(NULL);
        const WNDCLASSW definition = {.lpfnWndProc = update_proc, .hInstance = instance,
            .hCursor = LoadCursorW(NULL, IDC_ARROW), .hbrBackground = (HBRUSH)(COLOR_WINDOW + 1),
            .lpszClassName = window_class};
        if (!RegisterClassW(&definition) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return;
        dpi = GetDpiForWindow(owner);
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
        RECT size = {0, 0, px(549), px(322)};
        AdjustWindowRectExForDpi(&size, style, FALSE, 0, dpi);
        window = CreateWindowW(window_class, L"KVMPanel USB 升级", style, CW_USEDEFAULT,
            CW_USEDEFAULT, size.right - size.left, size.bottom - size.top, owner, NULL, instance, NULL);
    }
    if (window) {
        ShowWindow(window, SW_RESTORE);
        SetForegroundWindow(window);
    }
}

BOOL usb_update_ui_dialog_message(MSG *message)
{
    return window && IsWindowVisible(window) && IsDialogMessageW(window, message);
}

void usb_update_ui_stop(void)
{
    InterlockedExchange(&shutting_down, 1);
    if (worker)
        SetEvent(job->cancel);
}

void usb_update_ui_close(void)
{
    usb_update_ui_stop();
    if (worker) {
        SetEvent(job->cancel);
        WaitForSingleObject(worker, INFINITE);
        CloseHandle(worker);
        worker = NULL;
        free_job();
    }
    if (window)
        DestroyWindow(window);
}
