/*=========================================================================*//**
@file    usbh_hid.h

@author  Daniel Zorychta

@brief   USB host driver: reports of keyboards, mice and gamepads (without USB transfers).

@note    Copyright (C) 2026 Daniel Zorychta <daniel.zorychta@gmail.com>

         This program is free software; you can redistribute it and/or modify
         it under the terms of the GNU General Public License version 2 as
         published by the Free Software Foundation.

         The dnx RTOS is distributed in the hope that it will be useful,
         but WITHOUT ANY WARRANTY; without even the implied warranty of
         MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
         GNU General Public License for more details.

         Programs using the kernel by system calls are not covered by the license,
         drivers and file systems of drvset partition: exception, see the license
         file: LICENSES/LicenseRef-dnx-RTOS.txt.


*//*==========================================================================*/


#ifndef _USBH_HID_H_
#define _USBH_HID_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "usbh_ioctl.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
#define _USBH_HID_FIELDS    16
#define _USBH_HID_TEXT_SIZE 8
#define _USBH_HID_KEYS_SIZE 32 /* one bit for each key code */

/*==============================================================================
  Exported object types
==============================================================================*/
enum _usbh_hid_field_type {
        _USBH_HID_FIELD__KEY_BITS,  /* one bit for each key */
        _USBH_HID_FIELD__KEY_ARRAY, /* codes of pressed keys */
        _USBH_HID_FIELD__BUTTONS,
        _USBH_HID_FIELD__X,
        _USBH_HID_FIELD__Y,
        _USBH_HID_FIELD__WHEEL,
        _USBH_HID_FIELD__PAN,
        _USBH_HID_FIELD__PAD_BUTTONS, /* gamepad */
        _USBH_HID_FIELD__PAD_AXIS,
        _USBH_HID_FIELD__PAD_HAT,
};

/* field of input report */
typedef struct {
        u8_t type;   /* enum _usbh_hid_field_type */
        u8_t id;     /* report ID */
        u8_t size;   /* size of item [bits] */
        u8_t usage;   /* the first key or button, number of axis */
        u16_t count;  /* number of items */
        u16_t offset; /* position in the report (without ID) [bits] */
        i32_t min;    /* range of values (gamepad) */
        i32_t max;
} _USBH_HID_field_t;

/* layout of reports of HID interface */
typedef struct {
        _USBH_HID_field_t field[_USBH_HID_FIELDS];
        u8_t fields;
        bool numbered; /* reports start with ID */
        bool keyboard;
        bool mouse;
        bool gamepad;
        u8_t pad_id; /* ID of gamepad report */
        u8_t axes;   /* used axes of gamepad (one bit for each) */
        bool leds;   /* keyboard has LEDs */
        u8_t led_id; /* ID of LEDs report */
} _USBH_HID_layout_t;

/* decoded report */
typedef struct {
        bool keyboard; /* report contains keys */
        bool mouse;    /* report contains state of mouse */
        bool gamepad;  /* report contains state of gamepad */
        u8_t keys[_USBH_HID_KEYS_SIZE];
        u8_t buttons;
        i16_t x;
        i16_t y;
        i16_t wheel;
        i16_t pan;
        USBH_gamepad_state_t pad; /* without connection state */
} _USBH_HID_state_t;

/*==============================================================================
  Exported functions
==============================================================================*/
//==============================================================================
/**
 * @brief  Function finds keys, LEDs, buttons and axes in report descriptor.
 *
 * @param  layout       layout of reports
 * @param  desc         report descriptor
 * @param  len          size of descriptor
 *
 * @return If reports of a keyboard, a mouse or a gamepad were found then true is returned.
 */
//==============================================================================
extern bool _USBH_HID__parse(_USBH_HID_layout_t *layout, const u8_t *desc, size_t len);

//==============================================================================
/**
 * @brief  Function returns layout of reports in the boot protocol.
 *
 * @param  layout       layout of reports
 * @param  mouse        true: mouse, false: keyboard
 */
//==============================================================================
extern void _USBH_HID__set_boot_layout(_USBH_HID_layout_t *layout, bool mouse);

//==============================================================================
/**
 * @brief  Function decodes report.
 *
 * @param  layout       layout of reports
 * @param  report       report
 * @param  len          size of report
 * @param  state        decoded state
 */
//==============================================================================
extern void _USBH_HID__decode(const _USBH_HID_layout_t *layout, const u8_t *report, size_t len,
        _USBH_HID_state_t *state);

//==============================================================================
/**
 * @brief  Function converts pressed key to characters (as sent by VT100 terminal).
 *
 * @param  key          key (HID usage page 0x07)
 * @param  modifiers    pressed modifier keys (USBH_KEYBOARD_MOD__*)
 * @param  leds         state of locks (USBH_KEYBOARD_LED__*)
 * @param  keymap       layout of keyboard
 * @param  buf          buffer (_USBH_HID_TEXT_SIZE), not terminated by zero
 *
 * @return Number of characters, 0: the key has no characters.
 */
//==============================================================================
extern size_t _USBH_HID__key_to_text(u8_t key, u8_t modifiers, u8_t leds, USBH_keymap_t keymap, char *buf);

//==============================================================================
/**
 * @brief  Function decodes input report of Xbox 360 gamepad.
 *
 * @param  report       report
 * @param  len          size of report
 * @param  pad          decoded state (without connection state)
 *
 * @return If the report contains state of the gamepad then true is returned.
 */
//==============================================================================
extern bool _USBH_HID__decode_xbox(const u8_t *report, size_t len, USBH_gamepad_state_t *pad);

#ifdef __cplusplus
}
#endif

#endif /* _USBH_HID_H_ */
/*==============================================================================
  End of file
==============================================================================*/
