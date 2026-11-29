/*
 * bclk_ui.c
 * Created on Nov 28, 2026
 * Author: @POEG1726
 */

#include "bclk_ui.h"
#include <math.h>
#include <wchar.h>

enum {
    ID_TARGET = 101, ID_LOW, ID_HIGH, ID_STEP, ID_DELAY, ID_BASE, ID_MIDDLE, ID_BOOST,
    ID_MID_LOAD, ID_HIGH_LOAD, ID_HYSTERESIS, ID_TEMPERATURE, ID_POWER, ID_DWELL,
    ID_RAMP, ID_ALLOW, ID_AUTO, ID_MONITOR, ID_APPLY, ID_SET, ID_STOP,
};
static HWND page, readings_label, result_label;
static UINT page_dpi;
static bool was_armed, was_auto;

static int pixels(int dip)
{
    return MulDiv(dip, (int)page_dpi, 96);
}

static HWND control(HWND parent, const wchar_t *kind, const wchar_t *text, DWORD style, int id,
                    int x, int y, int width, int height)
{
    HWND child = CreateWindowExW(id >= ID_TARGET && id <= ID_DWELL ? WS_EX_CLIENTEDGE : 0,
                                kind, text, WS_CHILD | WS_VISIBLE | style,
                                pixels(x), pixels(y), pixels(width), pixels(height),
                                parent, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(child, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), FALSE);
    return child;
}

static void field(HWND window, int id, const wchar_t *label, unsigned number, bool mhz,
                  int x, int y, int width)
{
    wchar_t text[16];
    if (mhz)
        swprintf_s(text, _countof(text), L"%u.%02u", number / 100, number % 100);
    else
        swprintf_s(text, _countof(text), L"%u", number);
    control(window, L"STATIC", label, 0, 0, x, y + 4, width - 72, 23);
    HWND edit = control(window, L"EDIT", text, WS_TABSTOP | ES_AUTOHSCROLL | (mhz ? 0 : ES_NUMBER),
                        id, x + width - 72, y, 70, 24);
    SendMessageW(edit, EM_SETLIMITTEXT, 8, 0);
}

static const wchar_t *error_text(SitError error)
{
    static const wchar_t *const messages[] = {
        L"成功", L"仅支持 MSI MS-7E92 Rev 2 / 5.A12", L"本次会话未允许调频",
        L"共享总线互斥不可用或超时", L"端口、驱动或设置访问失败", L"总线或调频任务忙",
        L"EC 事务超时", L"EC 返回错误状态", L"SiTime 探测字节无效",
        L"请在 BIOS 使用 eCLK1，并检查 CMOS/FCH 读数", L"CPU 分频窗口不可读",
        L"数值超出范围或自动档位配置无效", L"分频读回不一致", L"操作已停止",
    };
    if (error == SIT_NOT_DIVIDER_MODE)
        error = SIT_WINDOW;
    return (unsigned)error < _countof(messages) ? messages[error] : L"未知错误";
}

static void show_error(HWND window, SitError error)
{
    if (error != SIT_OK)
        MessageBoxW(window, error_text(error), L"KVMPanel BCLK", MB_OK | MB_ICONWARNING);
}

void bclk_ui_action(HWND owner, BclkAction action, unsigned target)
{
    show_error(owner, bclk_control_request(action, target));
}

static bool read_number(HWND window, int id, unsigned *result, bool mhz)
{
    wchar_t text[12];
    if (!GetDlgItemTextW(window, id, text, _countof(text)))
        return false;
    const wchar_t *p = text;
    unsigned whole = 0, fraction = 0, digits = 0;
    while (*p >= L'0' && *p <= L'9') {
        whole = whole * 10 + (unsigned)(*p++ - L'0');
        ++digits;
    }
    if (digits == 0 || whole > 65535)
        return false;
    if (mhz && *p == L'.') {
        ++p;
        if (*p < L'0' || *p > L'9')
            return false;
        fraction = (unsigned)(*p++ - L'0') * 10;
        if (*p >= L'0' && *p <= L'9')
            fraction += (unsigned)(*p++ - L'0');
    }
    *result = mhz ? whole * 100 + fraction : whole;
    return *p == L'\0' && *result <= 65535;
}

static void apply(HWND window)
{
    BclkSettings settings = {0};
    settings.policy.ramp = IsDlgButtonChecked(window, ID_RAMP) == BST_CHECKED;
    const bool arm = IsDlgButtonChecked(window, ID_ALLOW) == BST_CHECKED;
    const bool automatic = IsDlgButtonChecked(window, ID_AUTO) == BST_CHECKED;
    if (!arm)
        bclk_control_disarm();
    const struct { int id; unsigned *value; bool mhz; } inputs[] = {
        {ID_LOW, &settings.policy.low, true}, {ID_HIGH, &settings.policy.high, true},
        {ID_STEP, &settings.policy.step, true}, {ID_DELAY, &settings.policy.delay_ms, false},
        {ID_BASE, &settings.automatic.base, true}, {ID_MIDDLE, &settings.automatic.middle, true},
        {ID_BOOST, &settings.automatic.high, true},
        {ID_MID_LOAD, &settings.automatic.load_middle, false},
        {ID_HIGH_LOAD, &settings.automatic.load_high, false},
        {ID_HYSTERESIS, &settings.automatic.hysteresis, false},
        {ID_TEMPERATURE, &settings.automatic.temperature, false},
        {ID_POWER, &settings.automatic.power, false},
        {ID_DWELL, &settings.automatic.dwell_seconds, false},
    };
    for (size_t i = 0; i < _countof(inputs); ++i) {
        if (!read_number(window, inputs[i].id, inputs[i].value, inputs[i].mhz)) {
            SetFocus(GetDlgItem(window, inputs[i].id));
            show_error(window, SIT_RANGE);
            return;
        }
    }
    const BclkView snapshot = bclk_control_view();
    if (arm && snapshot.clock.error == SIT_NOT_DIVIDER_MODE) {
        show_error(window, SIT_NOT_DIVIDER_MODE);
        return;
    }
    if ((arm && !snapshot.armed) || (automatic && !snapshot.automatic)) {
        const wchar_t *prompt = automatic
            ? L"自动模式会按本页档位改变 CPU BCLK，可能导致系统不稳定。仅在本次运行允许自动调节？"
            : L"运行中调节 CPU BCLK 可能导致系统不稳定。仅在本次运行允许调节？";
        if (MessageBoxW(window, prompt, L"KVMPanel BCLK",
                        MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) != IDYES)
            return;
    }
    show_error(window, bclk_control_configure(&settings, arm, automatic));
}

static void refresh(HWND window)
{
    const BclkView snapshot = bclk_control_view();
    const SitStatus *status = &snapshot.clock;
    const bool direct = status->error == SIT_NOT_DIVIDER_MODE;
    wchar_t fch[32] = L"—", sit[32] = L"—", id[28] = L"—", text[352];
    const double sit_value = status->word_valid ? sit_mhz(status->word) : 0;
    if (sit_value)
        swprintf_s(sit, _countof(sit), L"%.3f MHz", sit_value);
    if (isfinite(snapshot.fch_mhz))
        swprintf_s(fch, _countof(fch), L"%.3f MHz", snapshot.fch_mhz);
    if (status->id_valid)
        swprintf_s(id, _countof(id), L"%02X %02X", (unsigned)status->id[0], (unsigned)status->id[1]);
    const wchar_t *mode = status->eclk1 ? (status->write_route ? L"eCLK1" : L"eCLK1，路由待核")
                                        : status->cmos_valid ? L"Auto / eCLK0" : L"未知";
    const wchar_t *comparison = sit_value && isfinite(snapshot.fch_mhz)
        ? (fabs(sit_value - snapshot.fch_mhz) <= 0.1 ? L"    差值 ≤ 0.10 MHz" : L"    差值 > 0.10 MHz")
        : L"";
    const wchar_t *detail = direct ? L"—"
        : !snapshot.checked_ms ? L"未读取"
        : status->error == SIT_OK ? L"已读取" : error_text(status->error);
    swprintf_s(text, _countof(text), L"SiTime %ls    模式 %ls    %ls\r\n"
               L"CPU 分频 %ls    FCH PLL %ls%ls\r\n%ls%ls%ls",
               id, mode, snapshot.busy ? L"处理中…" : detail, sit, fch, comparison,
               direct ? L"" : snapshot.armed ? L"本次运行允许调节" : L"调节未授权",
               snapshot.automatic ? L"    自动模式运行中" : L"",
               snapshot.protection ? L"（保护档）" : L"");
    SetWindowTextW(readings_label, text);

    const SitResult *result = &snapshot.last_result;
    if (snapshot.last_target || result->error != SIT_OK) {
        const wchar_t *rollback = result->recovery == SIT_RESTORED ? L"    已回滚"
                                 : result->recovery == SIT_RESTORE_FAILED ? L"    回滚未确认" : L"";
        wchar_t actual[32] = L"—";
        if (result->status.word_valid)
            swprintf_s(actual, _countof(actual), L"%.3f MHz", sit_mhz(result->status.word));
        swprintf_s(text, _countof(text), L"上次目标 %u.%02u MHz    读回 %ls\r\n"
                   L"%ls%ls    EC %02X%ls", snapshot.last_target / 100, snapshot.last_target % 100,
                   actual, error_text(result->error), rollback, (unsigned)result->status.ec_status,
                   snapshot.log_failed ? L"    日志文件写入失败" : L"");
        SetWindowTextW(result_label, text);
    }
    SetWindowTextW(GetDlgItem(window, ID_MONITOR),
                   snapshot.monitoring ? L"停止只读监视" : L"启动只读监视");
    EnableWindow(GetDlgItem(window, ID_MONITOR), snapshot.monitoring || !snapshot.busy);
    EnableWindow(GetDlgItem(window, ID_SET), snapshot.armed && !snapshot.busy && !direct);
    if (was_armed && !snapshot.armed)
        CheckDlgButton(window, ID_ALLOW, BST_UNCHECKED);
    if (was_auto && !snapshot.automatic)
        CheckDlgButton(window, ID_AUTO, BST_UNCHECKED);
    was_armed = snapshot.armed;
    was_auto = snapshot.automatic;
}

static void make_page(HWND window)
{
    const BclkView snapshot = bclk_control_view();
    const SitPolicy *p = &snapshot.settings.policy;
    const BclkAutoConfig *a = &snapshot.settings.automatic;
    readings_label = control(window, L"STATIC", L"", SS_LEFT, 0, 18, 15, 520, 65);
    control(window, L"BUTTON", L"启动只读监视", WS_TABSTOP, ID_MONITOR, 18, 82, 150, 28);
    control(window, L"BUTTON", L"允许调节 BCLK", WS_TABSTOP | BS_AUTOCHECKBOX,
            ID_ALLOW, 185, 84, 145, 23);
    control(window, L"BUTTON", L"渐变到目标频率", WS_TABSTOP | BS_AUTOCHECKBOX,
            ID_RAMP, 345, 84, 175, 23);
    field(window, ID_TARGET, L"目标频率 (MHz)", SIT_BCLK_BASE, true, 18, 125, 239);
    field(window, ID_DELAY, L"步间隔 (ms)", p->delay_ms, false, 282, 125, 237);
    field(window, ID_LOW, L"下限 (MHz)", p->low, true, 18, 156, 239);
    field(window, ID_HIGH, L"上限 (MHz)", p->high, true, 282, 156, 237);
    field(window, ID_STEP, L"步长 (MHz)", p->step, true, 18, 187, 239);
    control(window, L"BUTTON", L"自动模式（按 CPU 负载）", WS_TABSTOP | BS_AUTOCHECKBOX,
            ID_AUTO, 18, 234, 270, 24);
    field(window, ID_BASE, L"基础档 (MHz)", a->base, true, 18, 269, 239);
    field(window, ID_MIDDLE, L"中档 (MHz)", a->middle, true, 18, 300, 239);
    field(window, ID_BOOST, L"高档 (MHz)", a->high, true, 18, 331, 239);
    field(window, ID_MID_LOAD, L"中档负载门槛 (%)", a->load_middle, false, 282, 269, 237);
    field(window, ID_HIGH_LOAD, L"高档负载门槛 (%)", a->load_high, false, 282, 300, 237);
    field(window, ID_HYSTERESIS, L"负载滞回（百分点）", a->hysteresis, false, 282, 331, 237);
    field(window, ID_TEMPERATURE, L"温度上限 (°C)", a->temperature, false, 18, 362, 239);
    field(window, ID_POWER, L"PPT 上限 (W)", a->power, false, 282, 362, 237);
    field(window, ID_DWELL, L"最短驻留 (s)", a->dwell_seconds, false, 18, 393, 239);
    control(window, L"BUTTON", L"保存设置", WS_TABSTOP, ID_APPLY, 18, 438, 115, 31);
    control(window, L"BUTTON", L"应用目标频率", WS_TABSTOP, ID_SET, 145, 438, 154, 31);
    control(window, L"BUTTON", L"急停并撤销授权", WS_TABSTOP, ID_STOP, 347, 438, 172, 31);
    result_label = control(window, L"STATIC", L"", SS_LEFT, 0, 18, 483, 520, 52);
    CheckDlgButton(window, ID_ALLOW, snapshot.armed ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(window, ID_RAMP, p->ramp ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(window, ID_AUTO, snapshot.automatic ? BST_CHECKED : BST_UNCHECKED);
    was_armed = snapshot.armed;
    was_auto = snapshot.automatic;
    refresh(window);
}

static LRESULT CALLBACK page_proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    switch (message) {
    case WM_CREATE:
        make_page(window);
        SetTimer(window, 1, 350, NULL);
        return 0;
    case WM_TIMER:
        refresh(window);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_MONITOR:
            if (!bclk_control_monitor(!bclk_control_view().monitoring))
                show_error(window, SIT_BUSY);
            break;
        case ID_APPLY:
            apply(window);
            break;
        case ID_SET: {
            unsigned target;
            if (read_number(window, ID_TARGET, &target, true))
                bclk_ui_action(window, BCLK_SET, target);
            else
                show_error(window, SIT_RANGE);
            break;
        }
        case ID_STOP:
            bclk_control_disarm();
            CheckDlgButton(window, ID_ALLOW, BST_UNCHECKED);
            CheckDlgButton(window, ID_AUTO, BST_UNCHECKED);
            break;
        case IDCANCEL:
            DestroyWindow(window);
            return 0;
        default:
            return DefWindowProcW(window, message, wp, lp);
        }
        refresh(window);
        return 0;
    case WM_DESTROY:
        KillTimer(window, 1);
        page = NULL;
        return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
}

void bclk_ui_show(HWND owner)
{
    if (page) {
        ShowWindow(page, SW_RESTORE);
        SetForegroundWindow(page);
        return;
    }
    const HINSTANCE instance = GetModuleHandleW(NULL);
    const wchar_t *class_name = L"KVMPanelBclkSettings";
    const WNDCLASSW definition = {.lpfnWndProc = page_proc, .hInstance = instance,
        .hCursor = LoadCursorW(NULL, IDC_ARROW), .hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1),
        .lpszClassName = class_name};
    if (!RegisterClassW(&definition) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return;
    page_dpi = GetDpiForWindow(owner);
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    RECT bounds = {0, 0, pixels(548), pixels(542)};
    AdjustWindowRectExForDpi(&bounds, style, FALSE, WS_EX_CONTROLPARENT, page_dpi);
    page = CreateWindowExW(WS_EX_CONTROLPARENT, class_name, L"KVMPanel BCLK 设置", style,
                           CW_USEDEFAULT, CW_USEDEFAULT, bounds.right - bounds.left,
                           bounds.bottom - bounds.top, owner, NULL, instance, NULL);
    if (page) {
        ShowWindow(page, SW_SHOW);
        SetForegroundWindow(page);
    }
}

BOOL bclk_ui_dialog_message(MSG *message)
{
    return page && IsDialogMessageW(page, message);
}
