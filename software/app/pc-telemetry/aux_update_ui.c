/*
 * aux_update_ui.c
 * Created on Nov 25, 2026
 * Author: @POEG1726
 */

#include "aux_update.h"
#include <commctrl.h>
#include <commdlg.h>
#include <stdlib.h>
#include <wchar.h>

enum {
    IDC_PORT = 500, IDC_RESCAN, IDC_PATH, IDC_BROWSE, IDC_PASSWORD,
    IDC_START, IDC_CANCEL, IDC_PROGRESS, IDC_STATUS,
    WM_AUX_PROGRESS = WM_APP + 20, WM_AUX_DONE, AUX_PATH_CHARS = 32768,
};

typedef struct {
    HWND window;
    HANDLE cancel;
    AuxPort port;
    wchar_t path[AUX_PATH_CHARS];
    char password[AUX_PASSWORD_BYTES];
    AuxFailure failure;
} AuxJob;

static const wchar_t window_class[] = L"KVMPanelAuxUpdate";
static HWND window;
static HANDLE worker;
static AuxJob *job;
static AuxPort ports[32];
static unsigned port_count;
static UINT dpi;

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

/** Preserve the selected device across a refresh and require a choice when ambiguous. */
static void refresh_ports(void)
{
    const HWND combo = GetDlgItem(window, IDC_PORT);
    const LRESULT previous = SendMessageW(combo, CB_GETCURSEL, 0, 0);
    AuxPort selected = {0};
    if (previous >= 0 && previous < (LRESULT)port_count)
        selected = ports[previous];
    port_count = aux_ports(ports, _countof(ports));
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    LRESULT selection = port_count == 1 ? 0 : CB_ERR;
    for (unsigned i = 0; i < port_count; ++i) {
        SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)ports[i].name);
        if (selected.instance[0] && _wcsicmp(selected.instance, ports[i].instance) == 0)
            selection = i;
    }
    SendMessageW(combo, CB_SETCURSEL, (WPARAM)selection, 0);
    EnableWindow(GetDlgItem(window, IDC_START), port_count > 0);
}

static void show_ports(void)
{
    refresh_ports();
    status_text(port_count ? L"请选择 AUX 串口和升级包，并输入 Debian root 密码。" :
                L"未发现 CH343 串口。请连接板上的 AUX-PWR / DBG 口，确认已安装串口驱动后刷新。");
}

static void busy(BOOL running)
{
    const int controls[] = {IDC_PORT, IDC_RESCAN, IDC_PATH, IDC_BROWSE, IDC_PASSWORD};
    for (unsigned i = 0; i < _countof(controls); ++i)
        EnableWindow(GetDlgItem(window, controls[i]), !running);
    EnableWindow(GetDlgItem(window, IDC_START), !running && port_count > 0);
    EnableWindow(GetDlgItem(window, IDC_CANCEL), running);
    SetDlgItemTextW(window, IDC_CANCEL, L"取消");
}

/** Choose either of the board-supported package formats through the native file picker. */
static void browse_package(void)
{
    static const wchar_t filter[] =
        L"KVMPanel 升级包 (*.tar;*.kvs)\0*.tar;*.kvs\0"
        L"应用升级包 (*.tar)\0*.tar\0系统升级包 (*.kvs)\0*.kvs\0";
    wchar_t path[AUX_PATH_CHARS] = {0};
    GetDlgItemTextW(window, IDC_PATH, path, _countof(path));
    OPENFILENAMEW picker = {.lStructSize = sizeof(picker), .hwndOwner = window,
        .lpstrFilter = filter, .nFilterIndex = 1, .lpstrFile = path, .nMaxFile = _countof(path),
        .Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR,
        .lpstrTitle = L"选择 KVMPanel 升级包"};
    if (GetOpenFileNameW(&picker)) {
        if (aux_package_type(path) == AUX_PACKAGE_UNKNOWN)
            status_text(L"请选择应用升级包（.tar）或系统升级包（.kvs）。");
        else
            SetDlgItemTextW(window, IDC_PATH, path);
    } else if (CommDlgExtendedError()) {
        status_text(L"Windows 无法打开升级包选择窗口。");
    }
}

static void post_progress(void *context, AuxStage stage, unsigned percent)
{
    const AuxJob *running = context;
    PostMessageW(running->window, WM_AUX_PROGRESS, (WPARAM)stage, (LPARAM)percent);
}

static DWORD WINAPI update_worker(void *context)
{
    AuxJob *running = context;
    const BOOL ok = aux_update(&running->port, running->path, running->password, running->cancel,
                               post_progress, running, &running->failure);
    PostMessageW(running->window, WM_AUX_DONE, (WPARAM)ok, 0);
    return 0;
}

/** Copy the one-use credential into worker-owned memory and clear the edit field. */
static BOOL read_password(AuxJob *running)
{
    wchar_t password[AUX_PASSWORD_CHARS + 1];
    const UINT length = GetDlgItemTextW(window, IDC_PASSWORD, password, _countof(password));
    SetDlgItemTextW(window, IDC_PASSWORD, L"");
    BOOL valid = length != 0;
    for (UINT i = 0; i < length; ++i)
        if (password[i] < L' ' || password[i] == 0x7f)
            valid = FALSE;
    if (valid)
        valid = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, password, -1, running->password,
                                    sizeof(running->password), NULL, NULL) > 0;
    SecureZeroMemory(password, sizeof(password));
    return valid;
}

static void free_job(void)
{
    if (job->cancel)
        CloseHandle(job->cancel);
    SecureZeroMemory(job->password, sizeof(job->password));
    free(job);
    job = NULL;
}

static void start_update(void)
{
    const LRESULT selected = SendDlgItemMessageW(window, IDC_PORT, CB_GETCURSEL, 0, 0);
    if (selected < 0 || selected >= (LRESULT)port_count) {
        status_text(L"请选择 KVMPanel 的 AUX 串口。");
        return;
    }
    job = calloc(1, sizeof(*job));
    if (!job) {
        status_text(L"无法启动升级任务。");
        return;
    }
    job->window = window;
    job->port = ports[selected];
    GetDlgItemTextW(window, IDC_PATH, job->path, _countof(job->path));
    if (aux_package_type(job->path) == AUX_PACKAGE_UNKNOWN) {
        status_text(L"请选择应用升级包（.tar）或系统升级包（.kvs）。");
    } else if (!read_password(job)) {
        status_text(L"请输入 Debian root 密码。串口登录密码不能包含控制字符。");
    } else {
        job->cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (job->cancel)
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

static void display_progress(AuxStage stage, unsigned percent)
{
    static const wchar_t *const labels[] = {
        L"正在计算升级包 SHA-256", L"正在连接 AUX 并登录 Debian",
        L"正在发送升级包", L"板端正在校验升级包", L"板端正在安装升级包",
    };
    wchar_t text[120];
    if (stage == AUX_DIGEST || stage == AUX_UPLOAD)
        swprintf_s(text, _countof(text), L"%ls · %u%%", labels[stage], percent);
    else
        swprintf_s(text, _countof(text), L"%ls…", labels[stage]);
    if (stage >= AUX_VERIFY)
        SetDlgItemTextW(window, IDC_CANCEL, L"停止等待");
    SendDlgItemMessageW(window, IDC_PROGRESS, PBM_SETPOS, percent, 0);
    if (WaitForSingleObject(job->cancel, 0) != WAIT_OBJECT_0)
        status_text(text);
}

/** Display board-confirmed completion, or report that the result needs checking on the board. */
static void done(BOOL ok)
{
    WaitForSingleObject(worker, INFINITE);
    CloseHandle(worker);
    worker = NULL;
    refresh_ports();
    busy(FALSE);
    if (ok) {
        SendDlgItemMessageW(window, IDC_PROGRESS, PBM_SETPOS, 100, 0);
        if (aux_package_type(job->path) == AUX_PACKAGE_SYSTEM) {
            status_text(L"系统升级已写入备用槽。请在方便时重启 KVMPanel 以切换到新系统。");
        } else {
            wchar_t text[160];
            swprintf_s(text, _countof(text), L"应用升级完成，板端已确认新版本启动。%ls%ls",
                job->failure.stc[0] ? L"\r\n" : L"", job->failure.stc);
            status_text(text);
        }
    } else if (job->failure.uncertain) {
        wchar_t text[256];
        swprintf_s(text, _countof(text), L"%ls 板端可能仍在校验或安装。确认板端结果后再重试。",
                   job->failure.message);
        status_text(text);
    } else {
        status_text(job->failure.message);
    }
    free_job();
}

static void create_controls(HWND current)
{
    control(current, L"STATIC", L"AUX 串口", 0, 0, 18, 21, 92, 20);
    control(current, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
            IDC_PORT, 116, 17, 310, 180);
    control(current, L"BUTTON", L"刷新", WS_TABSTOP, IDC_RESCAN, 437, 16, 94, 26);
    control(current, L"STATIC", L"升级包", 0, 0, 18, 60, 92, 20);
    HWND path = control(current, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL | ES_READONLY,
                        IDC_PATH, 116, 56, 310, 24);
    SendMessageW(path, EM_SETLIMITTEXT, AUX_PATH_CHARS - 1, 0);
    control(current, L"BUTTON", L"浏览…", WS_TABSTOP, IDC_BROWSE, 437, 55, 94, 26);
    control(current, L"STATIC", L"root 密码", 0, 0, 18, 99, 92, 20);
    HWND password = control(current, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL | ES_PASSWORD,
                            IDC_PASSWORD, 116, 95, 310, 24);
    SendMessageW(password, EM_SETLIMITTEXT, AUX_PASSWORD_CHARS, 0);
    control(current, PROGRESS_CLASSW, L"", PBS_SMOOTH, IDC_PROGRESS, 18, 138, 513, 12);
    SendDlgItemMessageW(current, IDC_PROGRESS, PBM_SETRANGE32, 0, 100);
    control(current, L"STATIC", L"", 0, IDC_STATUS, 18, 160, 513, 52);
    control(current, L"BUTTON", L"开始升级", WS_TABSTOP, IDC_START, 319, 223, 101, 30);
    control(current, L"BUTTON", L"取消", WS_TABSTOP, IDC_CANCEL, 430, 223, 101, 30);
    EnableWindow(GetDlgItem(current, IDC_CANCEL), FALSE);
    show_ports();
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
            status_text(L"正在停止串口通讯…");
        } else if (!worker && LOWORD(wp) == IDC_RESCAN) {
            show_ports();
        } else if (!worker && LOWORD(wp) == IDC_BROWSE) {
            browse_package();
        } else if (!worker && LOWORD(wp) == IDC_START) {
            start_update();
        }
        return 0;
    case WM_AUX_PROGRESS:
        if (worker)
            display_progress((AuxStage)wp, (unsigned)lp);
        return 0;
    case WM_AUX_DONE:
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

void aux_update_show(HWND owner)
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
        RECT size = {0, 0, px(549), px(270)};
        AdjustWindowRectExForDpi(&size, style, FALSE, 0, dpi);
        window = CreateWindowW(window_class, L"KVMPanel AUX 串口升级", style, CW_USEDEFAULT,
            CW_USEDEFAULT, size.right - size.left, size.bottom - size.top, owner, NULL, instance, NULL);
    } else if (!worker) {
        refresh_ports();
    }
    if (window) {
        ShowWindow(window, SW_RESTORE);
        SetForegroundWindow(window);
    }
}

BOOL aux_update_dialog_message(MSG *message)
{
    return window && IsWindowVisible(window) && IsDialogMessageW(window, message);
}

void aux_update_close(void)
{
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
