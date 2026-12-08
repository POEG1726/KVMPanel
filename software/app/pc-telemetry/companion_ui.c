/*
 * companion_ui.c
 * Created on Nov 24, 2026
 * Author: @POEG1726
 */

#include "companion_ui.h"
#include "../dashboard/lvgl/third_party/cjson/cJSON.h"
#include <commctrl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

enum {
    IDC_USER = 401, IDC_PASSWORD, IDC_LOGIN, IDC_REFRESH, IDC_ROTATION, IDC_BRIGHT,
    IDC_SLEEP, IDC_LANGUAGE, IDC_SHORT, IDC_LONG, IDC_PAGES, IDC_START,
    IDC_THRESHOLDS, IDC_HIDDEN, IDC_REMOTE, IDC_NET_MODE, IDC_SAVE, IDC_USB_APPLY,
    IDC_NEW_LABEL, IDC_NEW_PASSWORD, IDC_PASSWORD_CHANGE,
    IDC_USB_FIRST = 450, IDC_MIC_DIR = 460, IDC_MIC_AUTO, IDC_MIC_STRENGTH, IDC_MIC_VALUE,
    IDC_MIC_LAYOUT, IDC_MIC_RAW, IDC_MIC_POSTFILTER, IDC_MIC_NO_GTCRN, SETTINGS_TEXT = 4096,
    TOKEN_SIZE = 128,
};
enum { MIC_DEFAULT_STRENGTH = 40, MIC_STRENGTH_STEP = 5 };
typedef enum { JOB_NONE, JOB_LOGIN, JOB_PASSWORD, JOB_GET, JOB_SAVE, JOB_APPLY, JOB_VERIFY } Operation;
typedef struct {
    Operation operation;
    cJSON *json;
} Message;

static const wchar_t class_name[] = L"KVMPanelUsbSettings";
static const char *const orientations[] = {"normal", "right", "inverted", "left"};
static const wchar_t *const orientation_labels[] = {L"正常", L"右转 90°", L"倒转 180°", L"左转 90°"};
static const char *const actions[] = {"none", "toggle_settings", "toggle_screen", "cycle_brightness",
                                      "pause_kvm", "stop_mcp"};
static const wchar_t *const action_labels[] = {L"无操作", L"切换设置", L"开关屏幕", L"切换亮度",
                                               L"暂停远程 KVM", L"停止 MCP"};
static const char *const languages[] = {"en", "zh"};
static const wchar_t *const language_labels[] = {L"English", L"简体中文"};
static const char *const pages[] = {"home", "ai", "apps", "media"};
static const wchar_t *const page_labels[] = {L"主页", L"AI 用量", L"应用资源", L"媒体"};
static const char *const modes[] = {"ncm", "rndis"};
static const wchar_t *const mode_labels[] = {L"NCM", L"RNDIS"};
static const char *const layouts[] = {"key4", "key3_ref"};
static const wchar_t *const layout_labels[] = {L"4 颗 Key 麦", L"3 颗 Key 麦 + 参考麦"};
static const char *const postfilters[] = {"wiener", "gtcrn"};
static const wchar_t *const postfilter_labels[] = {L"Wiener（默认）", L"GTCRN 神经网络"};
static const struct { const char *key; const wchar_t *name; } usb_options[] = {
    {"keyboard", L"键盘"}, {"mouse_rel", L"相对鼠标"}, {"mouse_abs", L"绝对鼠标"},
    {"mouse_merge", L"合并鼠标"}, {"storage", L"虚拟介质"}, {"net", L"USB 网络"},
    {"acm", L"USB 串口"}, {"telemetry", L"遥测采集"}, {"microphone", L"USB 麦克风"},
};

static HWND owner, window, status, usb_state;
static HANDLE worker_wake;
static UINT dpi;
static cJSON *current;
static MicSettings mic_before;
static BOOL mic_effective_known, mic_gtcrn_missing;
static int mic_effective;
static BOOL busy, needs_password;
static SRWLOCK lock = SRWLOCK_INIT;
static Message request, reply;
/* These fields belong to the USB worker once it starts. */
static char token[TOKEN_SIZE];
static BOOL peer;
static ULONGLONG next_ping, verify_at, verify_until;

/** Release request credentials with the same lifetime as their JSON packet. */
static void free_message(cJSON *json)
{
    const char *const keys[] = {"password", "old", "new", "token"};
    for (unsigned i = 0; i < _countof(keys); ++i) {
        char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, keys[i]));
        if (value)
            SecureZeroMemory(value, strlen(value));
    }
    cJSON_Delete(json);
}

void companion_ui_init(HWND window_owner, HANDLE wake)
{
    owner = window_owner;
    worker_wake = wake;
}

void companion_ui_close(void)
{
    free_message(request.json);
    cJSON_Delete(reply.json);
    cJSON_Delete(current);
    SecureZeroMemory(token, sizeof(token));
}

static int scaled(int value)
{
    return MulDiv(value, (int)dpi, 96);
}

static HWND add_control(const wchar_t *type, const wchar_t *label, DWORD style,
                        int id, int x, int y, int width, int height)
{
    HWND control = CreateWindowExW(type[0] == L'E' ? WS_EX_CLIENTEDGE : 0, type, label,
        WS_CHILD | WS_VISIBLE | style, scaled(x), scaled(y), scaled(width), scaled(height),
        window, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(control, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    return control;
}

static void add_label(const wchar_t *label, int x, int y, int width)
{
    add_control(L"STATIC", label, 0, 0, x, y, width, 20);
}

static void add_edit(int id, int x, int y, int width, DWORD style, unsigned maximum)
{
    HWND edit = add_control(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL | style, id, x, y, width, 24);
    SendMessageW(edit, EM_SETLIMITTEXT, maximum, 0);
}

static void add_button(const wchar_t *label, int id, int x, int y, int width)
{
    add_control(L"BUTTON", label, WS_TABSTOP | BS_PUSHBUTTON, id, x, y, width, 28);
}

static void add_combo(int id, int x, int y, int width, const wchar_t *const *names, unsigned count)
{
    HWND combo = add_control(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
                             id, x, y, width, 195);
    for (unsigned i = 0; i < count; ++i)
        SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)names[i]);
    SendMessageW(combo, CB_SETCURSEL, 0, 0);
}

static void enable_audio_controls(void);

static void enable_controls(void)
{
    const BOOL ready = current && !busy && !needs_password;
    EnableWindow(GetDlgItem(window, IDC_LOGIN), !busy && !needs_password);
    EnableWindow(GetDlgItem(window, IDC_REFRESH), ready);
    EnableWindow(GetDlgItem(window, IDC_SAVE), ready);
    EnableWindow(GetDlgItem(window, IDC_USB_APPLY), ready);
    ShowWindow(GetDlgItem(window, IDC_NEW_LABEL), needs_password ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(window, IDC_NEW_PASSWORD), needs_password ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(window, IDC_PASSWORD_CHANGE), needs_password ? SW_SHOW : SW_HIDE);
    EnableWindow(GetDlgItem(window, IDC_PASSWORD_CHANGE), needs_password && !busy);
    enable_audio_controls();
}

/** Create the settings sheet using standard Windows controls. */
static void create_controls(void)
{
    status = add_control(L"STATIC", L"通过 USB 登录板端账号以读取设置。", 0, 0, 18, 14, 540, 22);
    add_label(L"用户名", 18, 44, 54);
    add_edit(IDC_USER, 75, 40, 114, 0, 64);
    add_label(L"密码", 201, 44, 48);
    add_edit(IDC_PASSWORD, 248, 40, 133, ES_PASSWORD, 256);
    add_button(L"登录", IDC_LOGIN, 392, 38, 74);
    add_button(L"刷新", IDC_REFRESH, 477, 38, 74);

    add_label(L"方向", 18, 82, 58);
    add_combo(IDC_ROTATION, 77, 78, 111, orientation_labels, _countof(orientation_labels));
    add_label(L"亮度", 205, 82, 48);
    add_combo(IDC_BRIGHT, 255, 78, 65, NULL, 0);
    wchar_t label[12];
    for (unsigned percent = 0; percent <= 100; percent += 10) {
        swprintf_s(label, _countof(label), L"%u%%", percent);
        const LRESULT item = SendDlgItemMessageW(window, IDC_BRIGHT, CB_ADDSTRING, 0, (LPARAM)label);
        SendDlgItemMessageW(window, IDC_BRIGHT, CB_SETITEMDATA, (WPARAM)item, (LPARAM)percent);
    }
    add_label(L"离线息屏（分，0 为关闭）", 333, 82, 154);
    add_edit(IDC_SLEEP, 495, 78, 56, ES_NUMBER, 3);

    add_label(L"语言", 18, 115, 58);
    add_combo(IDC_LANGUAGE, 77, 111, 111, language_labels, _countof(language_labels));
    add_label(L"FUNC 短按", 205, 115, 77);
    add_combo(IDC_SHORT, 282, 111, 96, action_labels, _countof(action_labels));
    add_label(L"长按", 393, 115, 46);
    add_combo(IDC_LONG, 440, 111, 111, action_labels, _countof(action_labels));

    add_label(L"页面顺序", 18, 149, 77);
    add_edit(IDC_PAGES, 96, 145, 222, 0, 64);
    add_label(L"启动页面", 349, 149, 77);
    add_combo(IDC_START, 440, 145, 111, page_labels, _countof(page_labels));
    add_label(L"用逗号排列 home, ai, apps, media，保留 home，设置页固定在末尾。", 18, 177, 539);
    add_label(L"告警阈值 JSON", 18, 210, 101);
    add_edit(IDC_THRESHOLDS, 122, 206, 429, 0, SETTINGS_TEXT - 1);
    add_label(L"隐藏指标 JSON", 18, 244, 101);
    add_edit(IDC_HIDDEN, 122, 240, 429, 0, SETTINGS_TEXT - 1);
    add_control(L"BUTTON", L"启用远程 KVM", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_REMOTE,
                18, 272, 145, 23);

    add_label(L"USB 功能", 18, 309, 100);
    add_label(L"网络模式", 354, 309, 75);
    add_combo(IDC_NET_MODE, 439, 305, 112, mode_labels, _countof(mode_labels));
    for (unsigned i = 0; i < _countof(usb_options); ++i)
        add_control(L"BUTTON", usb_options[i].name, WS_TABSTOP | BS_AUTOCHECKBOX,
                    IDC_USB_FIRST + (int)i, 18 + (int)(i % 3) * 177,
                    340 + (int)(i / 3) * 26, 162, 22);
    usb_state = add_control(L"STATIC", L"", 0, 0, 18, 421, 530, 57);
    add_label(L"麦克风阵列", 18, 489, 90);
    add_control(L"STATIC", L"板端仅支持原始音频", SS_RIGHT, IDC_MIC_RAW, 400, 489, 150, 20);
    ShowWindow(GetDlgItem(window, IDC_MIC_RAW), SW_HIDE);
    add_control(L"BUTTON", L"启用指向性", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_MIC_DIR, 18, 511, 105, 23);
    add_control(L"BUTTON", L"自适应降噪", WS_TABSTOP | BS_AUTOCHECKBOX, IDC_MIC_AUTO, 135, 511, 100, 23);
    const INITCOMMONCONTROLSEX bars = {.dwSize = sizeof(bars), .dwICC = ICC_BAR_CLASSES};
    InitCommonControlsEx(&bars);
    add_label(L"降噪强度", 252, 513, 68);
    add_control(TRACKBAR_CLASSW, L"", WS_TABSTOP | TBS_HORZ | TBS_NOTICKS, IDC_MIC_STRENGTH,
                322, 509, 170, 26);
    SendDlgItemMessageW(window, IDC_MIC_STRENGTH, TBM_SETRANGEMIN, FALSE, 0);
    SendDlgItemMessageW(window, IDC_MIC_STRENGTH, TBM_SETRANGEMAX, FALSE, 100);
    SendDlgItemMessageW(window, IDC_MIC_STRENGTH, TBM_SETLINESIZE, 0, MIC_STRENGTH_STEP);
    SendDlgItemMessageW(window, IDC_MIC_STRENGTH, TBM_SETPAGESIZE, 0, MIC_STRENGTH_STEP);
    SendDlgItemMessageW(window, IDC_MIC_STRENGTH, TBM_SETPOS, TRUE, MIC_DEFAULT_STRENGTH);
    add_control(L"STATIC", L"", SS_RIGHT, IDC_MIC_VALUE, 498, 513, 42, 20);
    add_label(L"麦克风配置", 18, 547, 77);
    add_combo(IDC_MIC_LAYOUT, 96, 543, 190, layout_labels, _countof(layout_labels));
    add_label(L"后滤波", 18, 579, 77);
    add_combo(IDC_MIC_POSTFILTER, 96, 575, 190, postfilter_labels, _countof(postfilter_labels));
    add_control(L"STATIC", L"板端固件不含 GTCRN", SS_RIGHT, IDC_MIC_NO_GTCRN, 400, 579, 150, 20);
    ShowWindow(GetDlgItem(window, IDC_MIC_NO_GTCRN), SW_HIDE);
    add_control(L"STATIC", L"新密码", 0, IDC_NEW_LABEL, 18, 620, 56, 20);
    add_edit(IDC_NEW_PASSWORD, 76, 616, 134, ES_PASSWORD, 256);
    add_button(L"修改出厂密码", IDC_PASSWORD_CHANGE, 219, 614, 105);
    add_button(L"保存设置", IDC_SAVE, 329, 614, 106);
    add_button(L"应用 USB", IDC_USB_APPLY, 445, 614, 106);
    enable_controls();
}

static void set_choice(int id, const char *value, const char *const *choices, unsigned count)
{
    for (unsigned i = 0; value && i < count; ++i) {
        if (strcmp(value, choices[i]) == 0) {
            SendDlgItemMessageW(window, id, CB_SETCURSEL, i, 0);
            return;
        }
    }
}

static const char *choice(int id, const char *const *choices, unsigned count)
{
    const LRESULT index = SendDlgItemMessageW(window, id, CB_GETCURSEL, 0, 0);
    return index >= 0 && index < (LRESULT)count ? choices[index] : choices[0];
}

static const char *string_item(const cJSON *object, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, key));
}

static void set_utf8(int id, const char *value)
{
    wchar_t text[SETTINGS_TEXT];
    if (value && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value, -1,
                                     text, _countof(text)))
        SetDlgItemTextW(window, id, text);
}

static char *get_utf8(int id)
{
    wchar_t text[SETTINGS_TEXT] = {0};
    GetDlgItemTextW(window, id, text, _countof(text));
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, NULL, 0, NULL, NULL);
    char *value = size ? malloc((size_t)size) : NULL;
    if (value && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, value, size, NULL, NULL)) {
        free(value);
        value = NULL;
    }
    SecureZeroMemory(text, sizeof(text));
    return value;
}

static void set_json(int id, const cJSON *value)
{
    char *text = cJSON_PrintUnformatted(value);
    set_utf8(id, text);
    free(text);
}

static cJSON *get_json(int id)
{
    char *text = get_utf8(id);
    cJSON *json = text ? cJSON_ParseWithOpts(text, NULL, TRUE) : NULL;
    free(text);
    return json;
}

static int clamp_percent(int value)
{
    return value < 0 ? 0 : (value > 100 ? 100 : value);
}

/** Take the microphone array section from a board config, keeping board defaults when absent. */
void mic_settings_read(const cJSON *config, MicSettings *out)
{
    out->directional = TRUE;
    out->denoise_auto = TRUE;
    out->strength = MIC_DEFAULT_STRENGTH;
    out->key3_ref = FALSE;
    out->gtcrn = FALSE;
    const cJSON *mic = cJSON_GetObjectItemCaseSensitive(config, "microphone");
    if (!cJSON_IsObject(mic))
        return;
    const cJSON *flag = cJSON_GetObjectItemCaseSensitive(mic, "directional");
    if (cJSON_IsBool(flag))
        out->directional = cJSON_IsTrue(flag);
    flag = cJSON_GetObjectItemCaseSensitive(mic, "denoise_auto");
    if (cJSON_IsBool(flag))
        out->denoise_auto = cJSON_IsTrue(flag);
    const cJSON *strength = cJSON_GetObjectItemCaseSensitive(mic, "denoise_strength");
    if (cJSON_IsNumber(strength))
        out->strength = clamp_percent((int)cJSON_GetNumberValue(strength));
    const char *layout = string_item(mic, "layout");
    out->key3_ref = layout && strcmp(layout, layouts[1]) == 0;
    const char *postfilter = string_item(mic, "postfilter");
    out->gtcrn = postfilter && strcmp(postfilter, postfilters[1]) == 0;
}

/** Send only the microphone fields the operator changed so other clients' edits survive. */
cJSON *mic_settings_patch(const MicSettings *before, const MicSettings *now)
{
    cJSON *patch = cJSON_CreateObject();
    if (!patch)
        return NULL;
    if (before->directional != now->directional)
        cJSON_AddBoolToObject(patch, "directional", now->directional);
    if (before->denoise_auto != now->denoise_auto)
        cJSON_AddBoolToObject(patch, "denoise_auto", now->denoise_auto);
    if (before->strength != now->strength)
        cJSON_AddNumberToObject(patch, "denoise_strength", now->strength);
    if (before->key3_ref != now->key3_ref)
        cJSON_AddStringToObject(patch, "layout", layouts[now->key3_ref ? 1 : 0]);
    if (before->gtcrn != now->gtcrn)
        cJSON_AddStringToObject(patch, "postfilter", postfilters[now->gtcrn ? 1 : 0]);
    if (!patch->child) {
        cJSON_Delete(patch);
        return NULL;
    }
    return patch;
}

/** The board denoises with its array only while directional audio runs, and the manual level only
 *  while the board is not choosing it itself. GTCRN needs firmware built with it. */
void audio_controls_enabled(BOOL directional, BOOL denoise_auto, BOOL gtcrn_missing,
                            BOOL *strength_slider, BOOL *auto_box, BOOL *postfilter_box)
{
    if (auto_box)
        *auto_box = directional;
    if (strength_slider)
        *strength_slider = directional && !denoise_auto;
    if (postfilter_box)
        *postfilter_box = directional && !gtcrn_missing;
}

/** Show the level the board applies itself while auto denoise runs, otherwise the slider level. */
static void show_mic_strength(void)
{
    wchar_t text[24];
    if (mic_effective_known && IsDlgButtonChecked(window, IDC_MIC_AUTO) == BST_CHECKED)
        swprintf_s(text, _countof(text), L"自动 %d", mic_effective);
    else
        swprintf_s(text, _countof(text), L"%d",
                   (int)SendDlgItemMessageW(window, IDC_MIC_STRENGTH, TBM_GETPOS, 0, 0));
    SetDlgItemTextW(window, IDC_MIC_VALUE, text);
}

/** Grey the microphone controls the board cannot use for the selected audio path. */
static void enable_audio_controls(void)
{
    BOOL slider, auto_box, postfilter_box;
    audio_controls_enabled(IsDlgButtonChecked(window, IDC_MIC_DIR) == BST_CHECKED,
                           IsDlgButtonChecked(window, IDC_MIC_AUTO) == BST_CHECKED,
                           mic_gtcrn_missing, &slider, &auto_box, &postfilter_box);
    EnableWindow(GetDlgItem(window, IDC_MIC_STRENGTH), slider);
    EnableWindow(GetDlgItem(window, IDC_MIC_AUTO), auto_box);
    EnableWindow(GetDlgItem(window, IDC_MIC_POSTFILTER), postfilter_box);
    show_mic_strength();
}

/** Collect the microphone form into board configuration fields. */
static void read_mic_controls(MicSettings *out)
{
    out->directional = IsDlgButtonChecked(window, IDC_MIC_DIR) == BST_CHECKED;
    out->denoise_auto = IsDlgButtonChecked(window, IDC_MIC_AUTO) == BST_CHECKED;
    out->strength = (int)SendDlgItemMessageW(window, IDC_MIC_STRENGTH, TBM_GETPOS, 0, 0);
    out->key3_ref = SendDlgItemMessageW(window, IDC_MIC_LAYOUT, CB_GETCURSEL, 0, 0) == 1;
    out->gtcrn = SendDlgItemMessageW(window, IDC_MIC_POSTFILTER, CB_GETCURSEL, 0, 0) == 1;
}

/** Show what the board reports about its microphone audio path next to the controls. */
static void show_mic_status(const cJSON *data)
{
    const cJSON *report = cJSON_GetObjectItemCaseSensitive(data, "microphone_report");
    const cJSON *effective = cJSON_GetObjectItemCaseSensitive(report, "effective_strength");
    mic_effective_known = cJSON_IsNumber(effective);
    if (mic_effective_known)
        mic_effective = clamp_percent((int)cJSON_GetNumberValue(effective));
    const BOOL raw_only = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(report, "raw_only"));
    ShowWindow(GetDlgItem(window, IDC_MIC_RAW), raw_only ? SW_SHOW : SW_HIDE);
    /* null until the board's audio bridge has a firmware reply: GTCRN stays selectable. */
    mic_gtcrn_missing = cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(report, "postfilter_supported"));
    ShowWindow(GetDlgItem(window, IDC_MIC_NO_GTCRN), mic_gtcrn_missing ? SW_SHOW : SW_HIDE);
}

/** Refresh the form from the selected board, keeping requested USB separate from applied USB. */
static void read_settings(const cJSON *data)
{
    const cJSON *cfg = cJSON_GetObjectItemCaseSensitive(data, "config");
    const cJSON *panel = cJSON_GetObjectItemCaseSensitive(cfg, "panel");
    const cJSON *usb = cJSON_GetObjectItemCaseSensitive(cfg, "usb");
    const cJSON *applied = cJSON_GetObjectItemCaseSensitive(data, "applied_usb");
    const cJSON *func = cJSON_GetObjectItemCaseSensitive(cfg, "function_key");
    const cJSON *kvm = cJSON_GetObjectItemCaseSensitive(cfg, "kvm");
    if (!cJSON_IsObject(panel) || !cJSON_IsObject(usb) || !cJSON_IsObject(func)) {
        SetWindowTextW(status, L"KVMPanel 返回的配置不完整。");
        return;
    }
    cJSON *copy = cJSON_Duplicate(cfg, TRUE);
    if (!copy)
        return;
    cJSON_Delete(current);
    current = copy;
    set_choice(IDC_ROTATION, string_item(panel, "orientation"), orientations, _countof(orientations));
    set_choice(IDC_LANGUAGE, string_item(panel, "language"), languages, _countof(languages));
    set_choice(IDC_SHORT, string_item(func, "short"), actions, _countof(actions));
    set_choice(IDC_LONG, string_item(func, "long"), actions, _countof(actions));
    set_choice(IDC_NET_MODE, string_item(usb, "net_mode"), modes, _countof(modes));
    set_choice(IDC_START, string_item(panel, "start_page"), pages, _countof(pages));
    int percent = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(panel, "brightness"));
    if (SendDlgItemMessageW(window, IDC_BRIGHT, CB_GETCOUNT, 0, 0) > 11)
        SendDlgItemMessageW(window, IDC_BRIGHT, CB_DELETESTRING, 11, 0);
    if (percent % 10) {
        wchar_t label[12];
        swprintf_s(label, _countof(label), L"%d%%", percent);
        const LRESULT item = SendDlgItemMessageW(window, IDC_BRIGHT, CB_ADDSTRING, 0, (LPARAM)label);
        SendDlgItemMessageW(window, IDC_BRIGHT, CB_SETITEMDATA, (WPARAM)item, percent);
        SendDlgItemMessageW(window, IDC_BRIGHT, CB_SETCURSEL, (WPARAM)item, 0);
    } else {
        SendDlgItemMessageW(window, IDC_BRIGHT, CB_SETCURSEL, (WPARAM)(percent / 10), 0);
    }
    SetDlgItemInt(window, IDC_SLEEP,
        (UINT)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(panel, "offline_sleep_min")), FALSE);
    wchar_t page_text[64] = L"";
    const cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(panel, "pages")) {
        wchar_t name[16];
        const char *value = cJSON_GetStringValue(item);
        if (value && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value, -1, name, _countof(name))) {
            if (page_text[0])
                wcscat_s(page_text, _countof(page_text), L",");
            wcscat_s(page_text, _countof(page_text), name);
        }
    }
    SetDlgItemTextW(window, IDC_PAGES, page_text[0] ? page_text : L"home,ai,apps,media");
    set_json(IDC_THRESHOLDS, cJSON_GetObjectItemCaseSensitive(panel, "thresholds"));
    set_json(IDC_HIDDEN, cJSON_GetObjectItemCaseSensitive(panel, "hidden_metrics"));
    CheckDlgButton(window, IDC_REMOTE, cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(kvm, "enabled"))
        ? BST_CHECKED : BST_UNCHECKED);
    for (unsigned i = 0; i < _countof(usb_options); ++i)
        CheckDlgButton(window, IDC_USB_FIRST + (int)i,
            cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(usb, usb_options[i].key))
            ? BST_CHECKED : BST_UNCHECKED);
    mic_settings_read(cfg, &mic_before);
    CheckDlgButton(window, IDC_MIC_DIR, mic_before.directional ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(window, IDC_MIC_AUTO, mic_before.denoise_auto ? BST_CHECKED : BST_UNCHECKED);
    SendDlgItemMessageW(window, IDC_MIC_STRENGTH, TBM_SETPOS, TRUE, mic_before.strength);
    SendDlgItemMessageW(window, IDC_MIC_LAYOUT, CB_SETCURSEL, mic_before.key3_ref ? 1 : 0, 0);
    SendDlgItemMessageW(window, IDC_MIC_POSTFILTER, CB_SETCURSEL, mic_before.gtcrn ? 1 : 0, 0);
    show_mic_status(data);
    enable_audio_controls();
    wchar_t applied_text[230] = L"当前启用：";
    for (unsigned i = 0; i < _countof(usb_options); ++i) {
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(applied, usb_options[i].key))) {
            wcscat_s(applied_text, _countof(applied_text), L" ");
            wcscat_s(applied_text, _countof(applied_text), usb_options[i].name);
        }
    }
    wchar_t summary[300];
    const cJSON *budget = cJSON_GetObjectItemCaseSensitive(data, "budget");
    const wchar_t *state = !cJSON_IsObject(applied) ? L"USB 生效状态未知。" :
        cJSON_Compare(usb, applied, TRUE) ? L"USB 设置已生效。" :
        L"USB 设置待应用。应用后 USB 会重新枚举。";
    if (cJSON_IsObject(budget)) {
        const int in_endpoints = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(budget, "in"));
        const int out_endpoints = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(budget, "out"));
        swprintf_s(summary, _countof(summary), L"%ls  IN %d/5，OUT %d/5\r\n%ls",
                   state, in_endpoints, out_endpoints, applied_text);
    } else {
        swprintf_s(summary, _countof(summary), L"%ls\r\n%ls", state, applied_text);
    }
    SetWindowTextW(usb_state, summary);
}

/** Transfer only edited configuration values so other clients' changes survive a save. */
static void remove_equal(cJSON *patch, const cJSON *before)
{
    cJSON *item = patch->child;
    while (item) {
        cJSON *next = item->next;
        const cJSON *old = cJSON_GetObjectItemCaseSensitive(before, item->string);
        if (cJSON_IsObject(item) && cJSON_IsObject(old))
            remove_equal(item, old);
        if ((cJSON_IsObject(item) && !item->child) || cJSON_Compare(item, old, TRUE))
            cJSON_Delete(cJSON_DetachItemViaPointer(patch, item));
        item = next;
    }
}

static cJSON *read_pages(void)
{
    char *text = get_utf8(IDC_PAGES), *context = NULL;
    cJSON *list = text ? cJSON_CreateArray() : NULL;
    unsigned mask = 0;
    if (!list) {
        free(text);
        return NULL;
    }
    for (char *word = strtok_s(text, ", \t", &context); word;
         word = strtok_s(NULL, ", \t", &context)) {
        unsigned i = 0;
        while (i < _countof(pages) && strcmp(word, pages[i]) != 0)
            ++i;
        if (i == _countof(pages) || (mask & (1u << i))) {
            cJSON_Delete(list);
            free(text);
            return NULL;
        }
        cJSON_AddItemToArray(list, cJSON_CreateString(word));
        mask |= 1u << i;
    }
    free(text);
    const LRESULT start = SendDlgItemMessageW(window, IDC_START, CB_GETCURSEL, 0, 0);
    if (!(mask & 1u) || start < 0 || start >= (LRESULT)_countof(pages) ||
        !(mask & (1u << (unsigned)start))) {
        cJSON_Delete(list);
        return NULL;
    }
    return list;
}

/** Convert the native form to a validated board configuration patch. */
static cJSON *settings_patch(void)
{
    BOOL number;
    const UINT sleep = GetDlgItemInt(window, IDC_SLEEP, &number, FALSE);
    const LRESULT light_index = SendDlgItemMessageW(window, IDC_BRIGHT, CB_GETCURSEL, 0, 0);
    const LRESULT light = SendDlgItemMessageW(window, IDC_BRIGHT, CB_GETITEMDATA, (WPARAM)light_index, 0);
    if (!number || sleep > 120 || light < 0 || light > 100) {
        SetWindowTextW(status, L"亮度为 0–100%，息屏时间为 0–120 分钟。");
        return NULL;
    }
    cJSON *ordered = read_pages();
    cJSON *thresholds = get_json(IDC_THRESHOLDS), *hidden = get_json(IDC_HIDDEN);
    if (!ordered || !cJSON_IsObject(thresholds) || !cJSON_IsArray(hidden)) {
        cJSON_Delete(ordered);
        cJSON_Delete(thresholds);
        cJSON_Delete(hidden);
        SetWindowTextW(status, L"检查页面顺序、启动页面以及阈值对象和隐藏指标数组。");
        return NULL;
    }
    const cJSON *old_panel = cJSON_GetObjectItemCaseSensitive(current, "panel");
    const cJSON *old;
    cJSON_ArrayForEach(old, cJSON_GetObjectItemCaseSensitive(old_panel, "thresholds")) {
        if (!cJSON_HasObjectItem(thresholds, old->string))
            cJSON_AddNullToObject(thresholds, old->string);
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *patch = cJSON_AddObjectToObject(root, "patch");
    cJSON *panel = cJSON_AddObjectToObject(patch, "panel");
    cJSON *func = cJSON_AddObjectToObject(patch, "function_key");
    cJSON *usb = cJSON_AddObjectToObject(patch, "usb");
    cJSON *kvm = cJSON_AddObjectToObject(patch, "kvm");
    if (!panel || !func || !usb || !kvm) {
        cJSON_Delete(root);
        cJSON_Delete(ordered);
        cJSON_Delete(thresholds);
        cJSON_Delete(hidden);
        return NULL;
    }
    cJSON_AddStringToObject(root, "method", "config.patch");
    cJSON_AddNumberToObject(panel, "brightness", (double)light);
    cJSON_AddNumberToObject(panel, "offline_sleep_min", sleep);
    cJSON_AddStringToObject(panel, "orientation", choice(IDC_ROTATION, orientations, _countof(orientations)));
    cJSON_AddStringToObject(panel, "language", choice(IDC_LANGUAGE, languages, _countof(languages)));
    cJSON_AddItemToObject(panel, "pages", ordered);
    cJSON_AddStringToObject(panel, "start_page", choice(IDC_START, pages, _countof(pages)));
    cJSON_AddItemToObject(panel, "thresholds", thresholds);
    cJSON_AddItemToObject(panel, "hidden_metrics", hidden);
    cJSON_AddStringToObject(func, "short", choice(IDC_SHORT, actions, _countof(actions)));
    cJSON_AddStringToObject(func, "long", choice(IDC_LONG, actions, _countof(actions)));
    cJSON_AddStringToObject(usb, "net_mode", choice(IDC_NET_MODE, modes, _countof(modes)));
    for (unsigned i = 0; i < _countof(usb_options); ++i)
        cJSON_AddBoolToObject(usb, usb_options[i].key,
            IsDlgButtonChecked(window, IDC_USB_FIRST + (int)i) == BST_CHECKED);
    cJSON_AddBoolToObject(kvm, "enabled", IsDlgButtonChecked(window, IDC_REMOTE) == BST_CHECKED);
    MicSettings mic_now;
    read_mic_controls(&mic_now);
    cJSON *microphone = mic_settings_patch(&mic_before, &mic_now);
    if (microphone)
        cJSON_AddItemToObject(patch, "microphone", microphone);
    remove_equal(patch, current);
    if (!patch->child) {
        cJSON_Delete(root);
        SetWindowTextW(status, L"设置没有变化。");
        return NULL;
    }
    return root;
}

static cJSON *method(const char *name)
{
    cJSON *object = cJSON_CreateObject();
    if (!cJSON_AddStringToObject(object, "method", name)) {
        cJSON_Delete(object);
        return NULL;
    }
    return object;
}

static cJSON *login_request(void)
{
    char *user = get_utf8(IDC_USER), *password = get_utf8(IDC_PASSWORD);
    cJSON *object = NULL;
    if (user && *user && password && *password) {
        object = method("auth.login");
        if (!cJSON_AddStringToObject(object, "username", user) ||
            !cJSON_AddStringToObject(object, "password", password)) {
            free_message(object);
            object = NULL;
        }
    } else {
        SetWindowTextW(status, L"请输入板端用户名和密码。");
    }
    free(user);
    if (password) {
        SecureZeroMemory(password, strlen(password));
        free(password);
    }
    SetDlgItemTextW(window, IDC_PASSWORD, L"");
    return object;
}

/** Prepare a one-shot change of a board password from the Windows settings window. */
static cJSON *password_request(void)
{
    char *old = get_utf8(IDC_PASSWORD), *next = get_utf8(IDC_NEW_PASSWORD);
    cJSON *object = NULL;
    if (old && *old && next && *next) {
        object = method("auth.password");
        if (!cJSON_AddStringToObject(object, "old", old) ||
            !cJSON_AddStringToObject(object, "new", next)) {
            free_message(object);
            object = NULL;
        }
    } else {
        SetWindowTextW(status, L"请输入原密码和新密码。");
    }
    if (old) {
        SecureZeroMemory(old, strlen(old));
        free(old);
    }
    if (next) {
        SecureZeroMemory(next, strlen(next));
        free(next);
    }
    SetDlgItemTextW(window, IDC_PASSWORD, L"");
    SetDlgItemTextW(window, IDC_NEW_PASSWORD, L"");
    return object;
}

static void queue_operation(Operation operation, cJSON *json)
{
    if (!json)
        return;
    AcquireSRWLockExclusive(&lock);
    request = (Message){operation, json};
    ReleaseSRWLockExclusive(&lock);
    busy = TRUE;
    enable_controls();
    SetWindowTextW(status, L"正在通过 USB 与 KVMPanel 通讯…");
    SetEvent(worker_wake);
}

static LRESULT CALLBACK settings_proc(HWND peer_window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_CREATE) {
        window = peer_window;
        create_controls();
        return 0;
    }
    if (message == WM_CLOSE) {
        SetDlgItemTextW(peer_window, IDC_PASSWORD, L"");
        SetDlgItemTextW(peer_window, IDC_NEW_PASSWORD, L"");
        ShowWindow(peer_window, SW_HIDE);
        return 0;
    }
    if (message == WM_COMMAND && HIWORD(wp) == BN_CLICKED &&
        (LOWORD(wp) == IDC_MIC_DIR || LOWORD(wp) == IDC_MIC_AUTO)) {
        enable_audio_controls();
        return 0;
    }
    if (message == WM_HSCROLL && GetDlgCtrlID((HWND)lp) == IDC_MIC_STRENGTH) {
        int position = (int)SendDlgItemMessageW(peer_window, IDC_MIC_STRENGTH, TBM_GETPOS, 0, 0);
        if (LOWORD(wp) == SB_THUMBTRACK || LOWORD(wp) == SB_THUMBPOSITION)
            position = (SHORT)HIWORD(wp);
        const int snapped = clamp_percent((position + MIC_STRENGTH_STEP / 2) / MIC_STRENGTH_STEP *
                                          MIC_STRENGTH_STEP);
        if (snapped != position)
            SendDlgItemMessageW(peer_window, IDC_MIC_STRENGTH, TBM_SETPOS, TRUE, snapped);
        show_mic_strength();
        return 0;
    }
    if (message == WM_COMMAND && !busy) {
        switch (LOWORD(wp)) {
        case IDC_LOGIN: queue_operation(JOB_LOGIN, login_request()); return 0;
        case IDC_PASSWORD_CHANGE: queue_operation(JOB_PASSWORD, password_request()); return 0;
        case IDC_REFRESH: queue_operation(JOB_GET, method("config.get")); return 0;
        case IDC_SAVE: queue_operation(JOB_SAVE, settings_patch()); return 0;
        case IDC_USB_APPLY: queue_operation(JOB_APPLY, method("usb.apply")); return 0;
        }
    }
    return DefWindowProcW(peer_window, message, wp, lp);
}

void companion_ui_show(void)
{
    if (!window) {
        const HINSTANCE instance = GetModuleHandleW(NULL);
        const WNDCLASSW definition = {.lpfnWndProc = settings_proc, .hInstance = instance,
            .hCursor = LoadCursorW(NULL, IDC_ARROW), .hbrBackground = (HBRUSH)(COLOR_WINDOW + 1),
            .lpszClassName = class_name};
        if (!RegisterClassW(&definition) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return;
        dpi = GetDpiForWindow(owner);
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
        RECT size = {0, 0, scaled(568), scaled(650)};
        AdjustWindowRectExForDpi(&size, style, FALSE, 0, dpi);
        window = CreateWindowW(class_name, L"KVMPanel USB 设置", style, CW_USEDEFAULT, CW_USEDEFAULT,
                               size.right - size.left, size.bottom - size.top, owner, NULL, instance, NULL);
    }
    if (window) {
        ShowWindow(window, SW_RESTORE);
        SetForegroundWindow(window);
    }
}

BOOL companion_ui_dialog_message(MSG *message)
{
    return window && IsWindowVisible(window) && IsDialogMessageW(window, message);
}

static void complete(Operation operation, cJSON *result)
{
    AcquireSRWLockExclusive(&lock);
    cJSON_Delete(reply.json);
    reply = (Message){operation, result};
    ReleaseSRWLockExclusive(&lock);
    PostMessageW(owner, WM_COMPANION_REPLY, 0, 0);
}

static cJSON *error_reply(const char *error)
{
    cJSON *data = cJSON_CreateObject();
    cJSON_AddStringToObject(data, "error", error);
    return data;
}

static BOOL successful(const cJSON *response)
{
    return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(response, "ok"));
}

void companion_ui_receive(void)
{
    AcquireSRWLockExclusive(&lock);
    const Message response = reply;
    reply = (Message){0};
    ReleaseSRWLockExclusive(&lock);
    if (!window || response.operation == JOB_NONE) {
        cJSON_Delete(response.json);
        return;
    }
    busy = FALSE;
    if (successful(response.json)) {
        needs_password = FALSE;
        const cJSON *data = cJSON_GetObjectItemCaseSensitive(response.json, "data");
        if (response.operation == JOB_APPLY) {
            busy = TRUE;
            SetWindowTextW(usb_state, L"正在重新枚举，等待 KVMPanel 重连…");
        } else {
            SetWindowTextW(status, response.operation == JOB_SAVE ? L"已保存到 KVMPanel。" :
                response.operation == JOB_VERIFY ? L"KVMPanel 已重连。" : L"已读取 KVMPanel 配置。");
            read_settings(data);
        }
    } else {
        const char *error = string_item(response.json, "error");
        if (error && strcmp(error, "password_change_required") == 0) {
            needs_password = TRUE;
            SetWindowTextW(status, L"首次登录需修改出厂密码。请输入原密码和下方的新密码。");
        } else if (error && (strcmp(error, "unauthenticated") == 0 || strcmp(error, "unauthorized") == 0 ||
                      strcmp(error, "auth_required") == 0 ||
                      strcmp(error, "session_expired") == 0)) {
            needs_password = FALSE;
            cJSON_Delete(current);
            current = NULL;
            SetWindowTextW(status, L"请重新登录 KVMPanel。");
        } else if (error && strcmp(error, "usb_disconnected") == 0) {
            needs_password = FALSE;
            SetWindowTextW(status, L"未连接到支持双向 HID 的 KVMPanel。");
        } else {
            wchar_t text[120];
            if (!error || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, error, -1, text, _countof(text)))
                wcscpy_s(text, _countof(text), L"USB 请求未完成，请刷新后重试。");
            SetWindowTextW(status, text);
        }
    }
    enable_controls();
    cJSON_Delete(response.json);
}

static UsbResult exchange(Usb *usb, cJSON *json, cJSON **response, HANDLE cancel, DWORD timeout)
{
    char *wire = json ? cJSON_PrintUnformatted(json) : NULL;
    char raw[HOST_REPLY_LIMIT + 1];
    if (!wire)
        return USB_INTERRUPTED;
    const UsbResult result = usb_companion_rpc(usb, wire, raw, cancel, timeout);
    SecureZeroMemory(wire, strlen(wire));
    free(wire);
    *response = result == USB_OK ? cJSON_ParseWithOpts(raw, NULL, TRUE) : NULL;
    SecureZeroMemory(raw, sizeof(raw));
    return result;
}

typedef UsbResult (*UpdateExchange)(void *context, cJSON *message, cJSON **answer, HANDLE cancel);

static UsbResult update_exchange(void *context, cJSON *message, cJSON **answer, HANDLE cancel)
{
    return exchange(context, message, answer, cancel, HOST_TRANSFER_MS);
}

static const wchar_t *update_login_error(const cJSON *answer)
{
    const char *error = string_item(answer, "error");
    if (error && strcmp(error, "invalid_credentials") == 0)
        return L"KVMPanel 用户名或密码错误。";
    if (error && (strcmp(error, "rate_limited") == 0 || strcmp(error, "locked") == 0))
        return L"KVMPanel 暂时限制登录，请稍后重试。";
    return L"无法通过 HID 登录 KVMPanel，请检查连接。";
}

static const wchar_t *update_request_error(const cJSON *answer)
{
    const char *error = string_item(answer, "error");
    if (error && (strcmp(error, "in_use") == 0 || strcmp(error, "share_busy") == 0))
        return L"虚拟介质或共享盘仍在使用。请先在电脑上安全弹出，再从 KVMPanel 收回介质后重试。";
    if (error && (strcmp(error, "forbidden") == 0 || strcmp(error, "unauthenticated") == 0))
        return L"当前 KVMPanel 账号没有更新权限，或需要重新登录。";
    if (error && strcmp(error, "busy") == 0)
        return L"KVMPanel 正在处理另一项升级或 USB 切换。";
    if (error && strcmp(error, "unknown_method") == 0)
        return L"当前板端软件不支持 WinUSB 升级模式。";
    return L"KVMPanel 未确认切换至 USB 升级模式。";
}

/** Keep the HID account token independent of the settings window and hand off only the ticket. */
static UsbResult update_enroll(UpdateExchange rpc, void *context, const char *username,
                               char password[UPDATE_PASSWORD_BYTES], HANDLE cancel,
                               UpdateAccess *access, UpdateResult *result)
{
    cJSON *message = method("auth.login");
    const BOOL encoded = cJSON_AddStringToObject(message, "username", username) &&
                         cJSON_AddStringToObject(message, "password", password);
    SecureZeroMemory(password, UPDATE_PASSWORD_BYTES);
    cJSON *answer = NULL;
    UsbResult state = encoded ? rpc(context, message, &answer, cancel) : USB_INTERRUPTED;
    free_message(message);
    const wchar_t *detail = update_login_error(answer);
    if (state != USB_OK || !successful(answer))
        goto done;

    const cJSON *data = cJSON_GetObjectItemCaseSensitive(answer, "data");
    char *session = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(data, "token"));
    message = method("update.bulk");
    const BOOL first_login = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(data, "must_change_password"));
    const BOOL authorized = session && *session && !first_login &&
                             cJSON_AddStringToObject(message, "token", session);
    if (session)
        SecureZeroMemory(session, strlen(session));
    if (!authorized) {
        free_message(message);
        detail = first_login ? L"请先在 KVMPanel USB 设置或网页中修改出厂密码。" :
            L"KVMPanel 未返回有效的 HID 登录会话。";
        goto done;
    }
    cJSON_Delete(answer);
    answer = NULL;
    access->may_switch = TRUE;
    state = rpc(context, message, &answer, cancel);
    free_message(message);
    detail = update_request_error(answer);
    if (state == USB_OK && answer && !successful(answer))
        access->may_switch = FALSE;
    if (state != USB_OK || !successful(answer))
        goto done;

    data = cJSON_GetObjectItemCaseSensitive(answer, "data");
    char *ticket = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(data, "ticket"));
    if (ticket) {
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(data, "accepted")) &&
            strlen(ticket) == UPDATE_TICKET_BYTES - 1 &&
            strspn(ticket, "0123456789abcdef") == UPDATE_TICKET_BYTES - 1) {
            strcpy_s(access->ticket, sizeof(access->ticket), ticket);
            detail = NULL;
        }
        SecureZeroMemory(ticket, strlen(ticket));
    }
    if (detail)
        detail = L"板端返回了无效的 USB 升级凭证。";
done:
    cJSON_Delete(answer);
    if (WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0 && !access->ticket[0])
        detail = L"已取消 USB 升级。";
    if (detail)
        wcscpy_s(result->message, _countof(result->message), detail);
    return state;
}

UsbResult companion_update_enroll(Usb *usb, const char *username, char password[UPDATE_PASSWORD_BYTES],
                                  HANDLE cancel, UpdateAccess *access, UpdateResult *result)
{
    return update_enroll(update_exchange, usb, username, password, cancel, access, result);
}

typedef struct {
    unsigned requests;
    BOOL first_login;
    const char *error;
} EnrollFixture;

static UsbResult test_enroll_exchange(void *context, cJSON *message, cJSON **answer, HANDLE cancel)
{
    (void)cancel;
    EnrollFixture *fixture = context;
    const char *name = string_item(message, "method");
    if (fixture->requests++ == 0) {
        const char *user = string_item(message, "username"), *pass = string_item(message, "password");
        if (!name || !user || !pass || strcmp(name, "auth.login") || strcmp(user, "tester") ||
            strcmp(pass, "sample-password"))
            return USB_INTERRUPTED;
        *answer = cJSON_Parse(fixture->first_login
            ? "{\"ok\":true,\"data\":{\"token\":\"test-session\",\"must_change_password\":true}}"
            : "{\"ok\":true,\"data\":{\"token\":\"test-session\",\"must_change_password\":false}}");
    } else {
        const char *session = string_item(message, "token");
        if (!name || !session || strcmp(name, "update.bulk") || strcmp(session, "test-session"))
            return USB_INTERRUPTED;
        if (fixture->error) {
            *answer = error_reply(fixture->error);
        } else {
            *answer = cJSON_Parse("{\"ok\":true,\"data\":{\"accepted\":true,"
                "\"ticket\":\"0123456789abcdef0123456789abcdef\"}}");
        }
    }
    return *answer ? USB_OK : USB_INTERRUPTED;
}

/** Verify exactly two HID exchanges, safe media refusal and first-login behavior. */
int companion_update_test(void)
{
    const HANDLE cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!cancel)
        return 10;
    static const EnrollFixture cases[] = {{0}, {.error = "in_use"}, {.first_login = TRUE}};
    int code = 0;
    for (unsigned i = 0; i < _countof(cases); ++i) {
        EnrollFixture fixture = cases[i];
        UpdateAccess access = {0};
        UpdateResult result = {0};
        char password[UPDATE_PASSWORD_BYTES] = "sample-password";
        const UsbResult state = update_enroll(test_enroll_exchange, &fixture, "tester",
                                              password, cancel, &access, &result);
        if (state != USB_OK || password[0] || fixture.requests != (i == 2 ? 1u : 2u) ||
            access.may_switch != (i == 0) ||
            (i == 0 && (strcmp(access.ticket, "0123456789abcdef0123456789abcdef") || result.message[0])) ||
            (i == 1 && (access.ticket[0] || !wcsstr(result.message, L"安全弹出"))) ||
            (i == 2 && (access.ticket[0] || !wcsstr(result.message, L"出厂密码")))) {
            code = 11 + (int)i;
            break;
        }
    }
    CloseHandle(cancel);
    return code;
}

/** Verify microphone defaults, the minimal patch fields and the control enabling rules. */
int companion_audio_test(void)
{
    cJSON *config = cJSON_Parse("{\"panel\":{\"brightness\":50},\"usb\":{\"storage\":false}}");
    if (!config)
        return 1;
    MicSettings now = {0}, before = {0};
    mic_settings_read(config, &now);
    cJSON_Delete(config);
    if (!now.directional || !now.denoise_auto || now.strength != 40 || now.key3_ref || now.gtcrn)
        return 2;

    config = cJSON_Parse("{\"microphone\":{\"directional\":true,\"denoise_auto\":true,"
                         "\"denoise_strength\":40,\"layout\":\"key4\",\"postfilter\":\"wiener\"}}");
    if (!config)
        return 3;
    mic_settings_read(config, &before);
    cJSON_Delete(config);
    if (!before.directional || !before.denoise_auto || before.strength != 40 || before.key3_ref ||
        before.gtcrn)
        return 4;
    if (mic_settings_patch(&before, &before))
        return 5;

    now = before;
    now.denoise_auto = FALSE;
    now.strength = 70;
    cJSON *patch = mic_settings_patch(&before, &now);
    char *text = patch ? cJSON_PrintUnformatted(patch) : NULL;
    const BOOL auto_patch = text &&
        strcmp(text, "{\"denoise_auto\":false,\"denoise_strength\":70}") == 0;
    free(text);
    cJSON_Delete(patch);
    if (!auto_patch)
        return 6;

    now = before;
    now.key3_ref = TRUE;
    patch = mic_settings_patch(&before, &now);
    text = patch ? cJSON_PrintUnformatted(patch) : NULL;
    const BOOL layout_patch = text && strcmp(text, "{\"layout\":\"key3_ref\"}") == 0;
    free(text);
    cJSON_Delete(patch);
    if (!layout_patch)
        return 7;

    static const struct { BOOL directional, denoise_auto, gtcrn_missing, slider, auto_box, postfilter; }
        rules[] = {
            {TRUE, TRUE, FALSE, FALSE, TRUE, TRUE}, {TRUE, FALSE, FALSE, TRUE, TRUE, TRUE},
            {FALSE, TRUE, FALSE, FALSE, FALSE, FALSE}, {FALSE, FALSE, FALSE, FALSE, FALSE, FALSE},
            {TRUE, TRUE, TRUE, FALSE, TRUE, FALSE}, {FALSE, FALSE, TRUE, FALSE, FALSE, FALSE},
        };
    for (unsigned i = 0; i < _countof(rules); ++i) {
        BOOL slider = FALSE, auto_box = FALSE, postfilter = FALSE;
        audio_controls_enabled(rules[i].directional, rules[i].denoise_auto, rules[i].gtcrn_missing,
                               &slider, &auto_box, &postfilter);
        if (slider != rules[i].slider || auto_box != rules[i].auto_box || postfilter != rules[i].postfilter)
            return 8 + (int)i;
    }

    config = cJSON_Parse("{\"microphone\":{\"postfilter\":\"gtcrn\"}}");
    if (!config)
        return 20;
    mic_settings_read(config, &now);
    cJSON_Delete(config);
    if (!now.gtcrn)
        return 21;
    now = before;
    now.gtcrn = TRUE;
    patch = mic_settings_patch(&before, &now);
    text = patch ? cJSON_PrintUnformatted(patch) : NULL;
    const BOOL postfilter_patch = text && strcmp(text, "{\"postfilter\":\"gtcrn\"}") == 0;
    free(text);
    cJSON_Delete(patch);
    if (!postfilter_patch)
        return 22;
    patch = mic_settings_patch(&now, &before);
    text = patch ? cJSON_PrintUnformatted(patch) : NULL;
    const BOOL back_patch = text && strcmp(text, "{\"postfilter\":\"wiener\"}") == 0;
    free(text);
    cJSON_Delete(patch);
    if (!back_patch)
        return 23;
    return 0;
}

static UsbResult authorized_get(Usb *usb, cJSON **result, HANDLE cancel)
{
    cJSON *query = method("config.get");
    cJSON_AddStringToObject(query, "token", token);
    const UsbResult status_code = exchange(usb, query, result, cancel, HOST_TRANSFER_MS);
    free_message(query);
    return status_code;
}

static UsbResult run_operation(Usb *usb, Message job, HANDLE cancel)
{
    cJSON *result = NULL;
    UsbResult status_code = USB_OK;
    if (!usb || !usb_input_event(usb)) {
        result = error_reply("usb_disconnected");
    } else if (job.operation != JOB_LOGIN && !token[0]) {
        result = error_reply("auth_required");
    } else {
        if (job.operation != JOB_LOGIN)
            cJSON_AddStringToObject(job.json, "token", token);
        status_code = exchange(usb, job.json, &result, cancel, HOST_TRANSFER_MS);
        if (result)
            peer = TRUE;
        if (job.operation == JOB_LOGIN && successful(result)) {
            const cJSON *data = cJSON_GetObjectItemCaseSensitive(result, "data");
            char *received = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                data, "token"));
            const BOOL change = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(data, "must_change_password"));
            if (!received || !*received || strlen(received) >= sizeof(token)) {
                free_message(result);
                result = error_reply("invalid_login_response");
            } else {
                strcpy_s(token, sizeof(token), received);
                SecureZeroMemory(received, strlen(received));
                cJSON_Delete(result);
                result = change ? error_reply("password_change_required") : NULL;
                if (!change)
                    status_code = authorized_get(usb, &result, cancel);
            }
        } else if (job.operation == JOB_PASSWORD && successful(result)) {
            cJSON_Delete(result);
            result = NULL;
            status_code = authorized_get(usb, &result, cancel);
        } else if (job.operation == JOB_APPLY && successful(result)) {
            verify_at = GetTickCount64() + 1400;
            verify_until = verify_at + 12000;
        }
    }
    free_message(job.json);
    complete(job.operation, result ? result : error_reply("usb_timeout"));
    return status_code;
}

UsbResult companion_ui_service(Usb *usb, HANDLE cancel)
{
    if (!usb)
        companion_ui_detach();
    AcquireSRWLockExclusive(&lock);
    const Message job = request;
    request = (Message){0};
    ReleaseSRWLockExclusive(&lock);
    if (job.operation != JOB_NONE)
        return run_operation(usb, job, cancel);

    const ULONGLONG now = GetTickCount64();
    if (verify_until && now >= verify_at) {
        if (now >= verify_until) {
            verify_at = verify_until = 0;
            complete(JOB_VERIFY, error_reply("usb_reconnect_timeout"));
        } else if (usb && usb_input_event(usb)) {
            cJSON *result = NULL;
            const UsbResult status_code = authorized_get(usb, &result, cancel);
            const cJSON *data = cJSON_GetObjectItemCaseSensitive(result, "data");
            const cJSON *cfg = cJSON_GetObjectItemCaseSensitive(data, "config");
            const cJSON *applied = cJSON_GetObjectItemCaseSensitive(data, "applied_usb");
            if (successful(result) && cJSON_Compare(cJSON_GetObjectItemCaseSensitive(cfg, "usb"), applied, TRUE)) {
                verify_at = verify_until = 0;
                complete(JOB_VERIFY, result);
            } else {
                cJSON_Delete(result);
                verify_at = GetTickCount64() + 650;
            }
            return status_code;
        } else {
            verify_at = now + 400;
        }
    }
    if (usb && usb_input_event(usb) && !peer && now >= next_ping) {
        cJSON *ping = method("ping"), *data = NULL;
        const UsbResult status_code = exchange(usb, ping, &data, cancel, 400);
        peer = successful(data);
        cJSON_Delete(data);
        cJSON_Delete(ping);
        next_ping = now + 20000;
        return status_code == USB_LOST ? status_code : USB_OK;
    }
    return USB_OK;
}

void companion_ui_detach(void)
{
    peer = FALSE;
    next_ping = 0;
    if (!verify_until)
        SecureZeroMemory(token, sizeof(token));
}

ULONGLONG companion_ui_deadline(void)
{
    return verify_at ? verify_at : ULLONG_MAX;
}

BOOL companion_ui_peer(void)
{
    return peer && !verify_until;
}

BOOL companion_ui_pending(void)
{
    AcquireSRWLockShared(&lock);
    const BOOL pending = request.operation != JOB_NONE;
    ReleaseSRWLockShared(&lock);
    return pending;
}
