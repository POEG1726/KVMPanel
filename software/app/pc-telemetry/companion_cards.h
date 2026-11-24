/*
 * companion_cards.h
 * Created on Nov 24, 2026
 * Author: @POEG1726
 */

#ifndef _COMPANION_CARDS_H_
#define _COMPANION_CARDS_H_

#include "telemetry.h"

/** Start and stop card providers outside the USB worker's lifetime. */
void companion_cards_start(void);
void companion_cards_stop(void);

/** Publish one card update and handle queued media controls on the USB worker. */
UsbResult companion_cards_tick(Usb *usb, HANDLE cancel);
ULONGLONG companion_cards_deadline(void);
void companion_cards_detach(void);

#endif // _COMPANION_CARDS_H_
