/*
 * bclk_ui.h
 * Created on Nov 28, 2026
 * Author: @POEG1726
 */

#ifndef _BCLK_UI_H_
#define _BCLK_UI_H_

#include "bclk_control.h"

/** Open the modeless BCLK settings page. */
void bclk_ui_show(HWND owner);

/** Route keyboard navigation for the modeless BCLK window. */
BOOL bclk_ui_dialog_message(MSG *message);

/** Run a tray action using the same permission and range gates as the page. */
void bclk_ui_action(HWND owner, BclkAction action, unsigned target);

#endif // _BCLK_UI_H_
