/*=========================================================================*//**
@file    usbh_hid.c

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


/*==============================================================================
  Include files
==============================================================================*/
#include "usbh_hid.h"
#include "tusb.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define USAGES_MAX  12 /* usages of one item of report descriptor */
#define REPORTS_MAX 8  /* report IDs of one interface */
#define STACK_MAX   2  /* PUSH and POP of report descriptor */

#define PAGE_DESKTOP  0x01
#define PAGE_SIMULATION 0x02
#define PAGE_KEYBOARD 0x07
#define PAGE_LED      0x08
#define PAGE_BUTTON   0x09
#define PAGE_CONSUMER 0x0C

#define USAGE_X     ((PAGE_DESKTOP << 16) | 0x30)
#define USAGE_Y     ((PAGE_DESKTOP << 16) | 0x31)
#define USAGE_WHEEL ((PAGE_DESKTOP << 16) | 0x38)
#define USAGE_PAN   ((PAGE_CONSUMER << 16) | 0x238)

#define USAGE_JOYSTICK    ((PAGE_DESKTOP << 16) | 0x04)
#define USAGE_GAMEPAD     ((PAGE_DESKTOP << 16) | 0x05)
#define USAGE_MULTI_AXIS  ((PAGE_DESKTOP << 16) | 0x08)
#define USAGE_SLIDER      ((PAGE_DESKTOP << 16) | 0x36)
#define USAGE_DIAL        ((PAGE_DESKTOP << 16) | 0x37)
#define USAGE_HAT         ((PAGE_DESKTOP << 16) | 0x39)
#define USAGE_ACCELERATOR ((PAGE_SIMULATION << 16) | 0xC4)
#define USAGE_BRAKE       ((PAGE_SIMULATION << 16) | 0xC5)

#define AXIS_SLIDER 6
#define AXIS_DIAL   7

/* data of Input and Output items */
#define ITEM_CONSTANT 0x01
#define ITEM_VARIABLE 0x02
#define ITEM_RELATIVE 0x04

#define KEY_ERROR_LAST   0x03 /* codes of errors, e.g. too many pressed keys */
#define KEY_A            0x04
#define KEY_Z            0x1D
#define KEY_BACKSPACE    0x2A
#define KEY_TAB          0x2B
#define KEY_SPACE        0x2C
#define KEY_NONUS_HASH   0x32
#define KEY_NONUS_BSLASH 0x64
#define KEY_KP_1         0x59
#define KEY_KP_DOT       0x63

#define MOD_SHIFT (USBH_KEYBOARD_MOD__LEFT_SHIFT | USBH_KEYBOARD_MOD__RIGHT_SHIFT)
#define MOD_CTRL  (USBH_KEYBOARD_MOD__LEFT_CTRL | USBH_KEYBOARD_MOD__RIGHT_CTRL)

/*==============================================================================
  Local object types
==============================================================================*/
/* global items of report descriptor */
typedef struct {
        u16_t page;
        u8_t size;
        u8_t id;
        u16_t count;
        i32_t logical_min;
        i32_t logical_max;
        u32_t logical_max_raw; /* not signed */
} globals_t;

/* local items of report descriptor */
typedef struct {
        u32_t usage[USAGES_MAX];
        u8_t usages;
        bool range;
        u32_t min;
} locals_t;

/* key with escape sequence: ESC [ <number> ~ (number > 0) or ESC [ <letter>, ESC O <letter> */
typedef struct {
        u8_t key;
        u8_t number;
        char letter;
        bool ss3; /* ESC O <letter> without modifier keys */
} escape_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static u16_t *get_position(u16_t position[REPORTS_MAX], u8_t ids[REPORTS_MAX], u8_t id);
static void add_field(_USBH_HID_layout_t *layout, enum _usbh_hid_field_type type, const globals_t *g, u16_t offset,
        u16_t count, u8_t usage);
static void add_input(_USBH_HID_layout_t *layout, const globals_t *g, const locals_t *l, u32_t flags, u16_t offset);
static void add_pad_input(_USBH_HID_layout_t *layout, const globals_t *g, const locals_t *l, u16_t offset);
static i16_t scale_axis(i32_t val, i32_t min, i32_t max);
static u8_t get_hat(i32_t val, i32_t min, i32_t max);
static u32_t get_usage(const locals_t *l, u16_t page, size_t n);
static i32_t get_bits(const u8_t *buf, u32_t offset, u8_t size, bool is_signed);
static size_t put_escape(const escape_t *esc, u8_t modifiers, char *buf);

/*==============================================================================
  Local objects
==============================================================================*/
static const char KEY_CHARS[][2] = {HID_KEYCODE_TO_ASCII};

static const escape_t ESCAPE[] = {
        {HID_KEY_F1, 0, 'P', true},          {HID_KEY_F2, 0, 'Q', true},
        {HID_KEY_F3, 0, 'R', true},          {HID_KEY_F4, 0, 'S', true},
        {HID_KEY_F5, 15, 0, false},          {HID_KEY_F6, 17, 0, false},
        {HID_KEY_F7, 18, 0, false},          {HID_KEY_F8, 19, 0, false},
        {HID_KEY_F9, 20, 0, false},          {HID_KEY_F10, 21, 0, false},
        {HID_KEY_F11, 23, 0, false},         {HID_KEY_F12, 24, 0, false},
        {HID_KEY_HOME, 1, 0, false},         {HID_KEY_INSERT, 2, 0, false},
        {HID_KEY_DELETE, 3, 0, false},       {HID_KEY_END, 4, 0, false},
        {HID_KEY_PAGE_UP, 5, 0, false},      {HID_KEY_PAGE_DOWN, 6, 0, false},
        {HID_KEY_ARROW_UP, 0, 'A', false},   {HID_KEY_ARROW_DOWN, 0, 'B', false},
        {HID_KEY_ARROW_RIGHT, 0, 'C', false}, {HID_KEY_ARROW_LEFT, 0, 'D', false},
};

/* keypad without Num Lock: keys 1..9, 0, dot */
static const u8_t KEYPAD[] = {HID_KEY_END, HID_KEY_ARROW_DOWN, HID_KEY_PAGE_DOWN, HID_KEY_ARROW_LEFT, 0,
        HID_KEY_ARROW_RIGHT, HID_KEY_HOME, HID_KEY_ARROW_UP, HID_KEY_PAGE_UP, HID_KEY_INSERT, HID_KEY_DELETE};

/* Polish letters written with right Alt, UTF-8 */
static const struct {
        char key;
        char lower[3];
        char upper[3];
} POLISH[] = {
        {'a', "\xC4\x85", "\xC4\x84"}, {'c', "\xC4\x87", "\xC4\x86"}, {'e', "\xC4\x99", "\xC4\x98"},
        {'l', "\xC5\x82", "\xC5\x81"}, {'n', "\xC5\x84", "\xC5\x83"}, {'o', "\xC3\xB3", "\xC3\x93"},
        {'s', "\xC5\x9B", "\xC5\x9A"}, {'x', "\xC5\xBA", "\xC5\xB9"}, {'z', "\xC5\xBC", "\xC5\xBB"},
};

/*==============================================================================
  Function definitions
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
bool _USBH_HID__parse(_USBH_HID_layout_t *layout, const u8_t *desc, size_t len)
{
        memset(layout, 0, sizeof(*layout));

        globals_t g;
        globals_t stack[STACK_MAX];
        locals_t l;
        u8_t depth = 0;
        u8_t collections = 0;
        bool pad = false;
        u16_t position[REPORTS_MAX];
        u8_t ids[REPORTS_MAX];

        memset(&g, 0, sizeof(g));
        memset(&l, 0, sizeof(l));
        memset(position, 0, sizeof(position));
        memset(ids, 0, sizeof(ids));

        while (len > 0) {
                const u8_t prefix = *desc++;
                len--;

                if (prefix == 0xFE) { /* long item: skipped */
                        size_t skip = (len > 0) ? (2U + desc[0]) : 1U;
                        if (skip > len) {
                                break;
                        }
                        desc += skip;
                        len -= skip;
                        continue;
                }

                const u8_t size = ((prefix & 3) == 3) ? 4 : (prefix & 3);
                if (size > len) {
                        break;
                }

                u32_t data = 0;
                for (size_t i = 0; i < size; i++) {
                        data |= cast(u32_t, desc[i]) << (8 * i);
                }
                const i32_t sdata = (size == 1) ? cast(i8_t, data) : (size == 2) ? cast(i16_t, data) : cast(i32_t, data);

                desc += size;
                len -= size;

                switch (prefix & 0xFC) {
                case 0x04: /* Usage Page */
                        g.page = data;
                        break;

                case 0x14: /* Logical Minimum */
                        g.logical_min = sdata;
                        break;

                case 0x24: /* Logical Maximum */
                        g.logical_max = sdata;
                        g.logical_max_raw = data;
                        break;

                case 0x74: /* Report Size */
                        g.size = min(data, 255UL);
                        break;

                case 0x84: /* Report ID */
                        g.id = data;
                        layout->numbered = true;
                        break;

                case 0x94: /* Report Count */
                        g.count = min(data, 1024UL);
                        break;

                case 0xA4: /* Push */
                        if (depth < STACK_MAX) {
                                stack[depth] = g;
                        }
                        depth++;
                        break;

                case 0xB4: /* Pop */
                        if (depth > 0) {
                                depth--;
                                if (depth < STACK_MAX) {
                                        g = stack[depth];
                                }
                        }
                        break;

                case 0x08: /* Usage, 4 bytes: with page */
                        if (l.usages < USAGES_MAX) {
                                l.usage[l.usages++] = (size == 4) ? data : ((cast(u32_t, g.page) << 16) | data);
                        }
                        break;

                case 0x18: /* Usage Minimum */
                        l.range = true;
                        l.min = data & 0xFFFF;
                        break;

                case 0x80: { /* Input */
                        u16_t *pos = get_position(position, ids, g.id);
                        if (pos) {
                                if (!pad) {
                                        add_input(layout, &g, &l, data, *pos);
                                } else if ((data & (ITEM_CONSTANT | ITEM_VARIABLE | ITEM_RELATIVE)) == ITEM_VARIABLE) {
                                        add_pad_input(layout, &g, &l, *pos);
                                }
                                *pos += g.size * g.count;
                        }
                        memset(&l, 0, sizeof(l));
                        break;
                }

                case 0x90: /* Output */
                        /* only LEDs at the beginning of the report: byte of LEDs */
                        if ((g.page == PAGE_LED) && !(data & ITEM_CONSTANT) && (g.size == 1) && !layout->leds &&
                                (get_usage(&l, g.page, 0) == ((PAGE_LED << 16) | 1))) {
                                layout->leds = true;
                                layout->led_id = g.id;
                        }
                        memset(&l, 0, sizeof(l));
                        break;

                case 0xA0: /* Collection */
                        if (collections++ == 0) {
                                const u32_t usage = get_usage(&l, g.page, 0);
                                pad = (usage == USAGE_JOYSTICK) || (usage == USAGE_GAMEPAD) ||
                                        (usage == USAGE_MULTI_AXIS);
                        }
                        memset(&l, 0, sizeof(l));
                        break;

                case 0xC0: /* End Collection */
                        collections -= (collections > 0) ? 1 : 0;
                        memset(&l, 0, sizeof(l));
                        break;

                case 0xB0: /* Feature */
                        memset(&l, 0, sizeof(l));
                        break;

                default:
                        break;
                }
        }

        return layout->keyboard || layout->mouse || layout->gamepad;
}

//==============================================================================
/**
 * @brief  Function returns layout of reports in the boot protocol.
 *
 * @param  layout       layout of reports
 * @param  mouse        true: mouse, false: keyboard
 */
//==============================================================================
void _USBH_HID__set_boot_layout(_USBH_HID_layout_t *layout, bool mouse)
{
        static const _USBH_HID_layout_t KEYBOARD = {
                .field = {{.type = _USBH_HID_FIELD__KEY_BITS, .size = 1, .count = 8, .usage = HID_KEY_CONTROL_LEFT},
                        {.type = _USBH_HID_FIELD__KEY_ARRAY, .size = 8, .count = 6, .offset = 16}},
                .fields = 2,
                .keyboard = true,
                .leds = true,
        };

        static const _USBH_HID_layout_t MOUSE = {
                .field = {{.type = _USBH_HID_FIELD__BUTTONS, .size = 1, .count = 3},
                        {.type = _USBH_HID_FIELD__X, .size = 8, .count = 1, .offset = 8},
                        {.type = _USBH_HID_FIELD__Y, .size = 8, .count = 1, .offset = 16}},
                .fields = 3,
                .mouse = true,
        };

        *layout = mouse ? MOUSE : KEYBOARD;
}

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
void _USBH_HID__decode(const _USBH_HID_layout_t *layout, const u8_t *report, size_t len, _USBH_HID_state_t *state)
{
        memset(state, 0, sizeof(*state));

        u8_t id = 0;
        if (layout->numbered && (len > 0)) {
                id = *report++;
                len--;
        }

        for (size_t n = 0; n < layout->fields; n++) {
                const _USBH_HID_field_t *f = &layout->field[n];

                if ((f->id != id) || ((f->offset + (cast(u32_t, f->size) * f->count)) > (len * 8))) {
                        continue;
                }

                switch (f->type) {
                case _USBH_HID_FIELD__KEY_BITS:
                case _USBH_HID_FIELD__KEY_ARRAY:
                        state->keyboard = true;

                        for (size_t i = 0; i < f->count; i++) {
                                const u32_t val = get_bits(report, f->offset + (i * f->size), f->size, false);
                                const u32_t key = (f->type == _USBH_HID_FIELD__KEY_BITS) ? (val ? (f->usage + i) : 0)
                                                                                         : val;

                                if ((key > 0) && (key <= KEY_ERROR_LAST)) {
                                        state->keyboard = false; /* unknown state of keys */
                                        return;
                                }

                                if ((key != 0) && (key <= UINT8_MAX)) {
                                        state->keys[key / 8] |= 1 << (key % 8);
                                }
                        }
                        break;

                case _USBH_HID_FIELD__BUTTONS:
                        for (size_t i = 0; i < f->count; i++) {
                                state->buttons |= get_bits(report, f->offset + i, 1, false) << (f->usage + i);
                        }
                        state->mouse = true;
                        break;

                case _USBH_HID_FIELD__PAD_BUTTONS:
                        for (size_t i = 0; i < f->count; i++) {
                                state->pad.buttons |= cast(u32_t, get_bits(report, f->offset + i, 1, false))
                                        << (f->usage + i);
                        }
                        state->gamepad = true;
                        break;

                case _USBH_HID_FIELD__PAD_AXIS:
                        state->pad.axis[f->usage] = scale_axis(get_bits(report, f->offset, f->size, f->min < 0), f->min,
                                f->max);
                        state->gamepad = true;
                        break;

                case _USBH_HID_FIELD__PAD_HAT:
                        state->pad.hat = get_hat(get_bits(report, f->offset, f->size, false), f->min, f->max);
                        state->gamepad = true;
                        break;

                default: {
                        i16_t val = get_bits(report, f->offset, f->size, true);
                        state->mouse = true;

                        if (f->type == _USBH_HID_FIELD__X) {
                                state->x = val;
                        } else if (f->type == _USBH_HID_FIELD__Y) {
                                state->y = val;
                        } else if (f->type == _USBH_HID_FIELD__WHEEL) {
                                state->wheel = val;
                        } else {
                                state->pan = val;
                        }
                        break;
                }
                }
        }
}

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
bool _USBH_HID__decode_xbox(const u8_t *report, size_t len, USBH_gamepad_state_t *pad)
{
        /* bits of bytes 2 and 3: A, B, X, Y, LB, RB, Back, Start, Xbox, left stick, right stick */
        static const u8_t BUTTON[] = {12, 13, 14, 15, 8, 9, 5, 4, 10, 6, 7};
        static const u8_t HAT[] = {USBH_GAMEPAD_HAT__UP, USBH_GAMEPAD_HAT__DOWN, USBH_GAMEPAD_HAT__LEFT,
                USBH_GAMEPAD_HAT__RIGHT};

        memset(pad, 0, sizeof(*pad));

        if ((len < 14) || (report[0] != 0x00)) {
                return false; /* other message, e.g. state of LEDs */
        }

        const u16_t bits = report[2] | (report[3] << 8);

        for (size_t i = 0; i < ARRAY_SIZE(BUTTON); i++) {
                pad->buttons |= ((bits >> BUTTON[i]) & 1UL) << i;
        }

        for (size_t i = 0; i < ARRAY_SIZE(HAT); i++) {
                pad->hat |= ((bits >> i) & 1) ? HAT[i] : 0;
        }

        /* left stick: X, Y, right stick: Rx, Ry; positive Y of the gamepad is up, HID: down */
        for (size_t i = 0; i < 4; i++) {
                const i32_t val = cast(i16_t, report[6 + (2 * i)] | (report[7 + (2 * i)] << 8));
                pad->axis[i + ((i >= 2) ? 1 : 0)] = min(max((i & 1) ? -val : val, -INT16_MAX), INT16_MAX);
        }

        pad->axis[2] = scale_axis(report[4], 0, UINT8_MAX); /* Z: left trigger */
        pad->axis[5] = scale_axis(report[5], 0, UINT8_MAX); /* Rz: right trigger */

        return true;
}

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
size_t _USBH_HID__key_to_text(u8_t key, u8_t modifiers, u8_t leds, USBH_keymap_t keymap, char *buf)
{
        const bool shift = modifiers & MOD_SHIFT;
        const bool ctrl = modifiers & MOD_CTRL;
        const bool polish = (keymap == USBH_KEYMAP__PL) && (modifiers & USBH_KEYBOARD_MOD__RIGHT_ALT);
        const bool alt = (modifiers & USBH_KEYBOARD_MOD__LEFT_ALT) ||
                (!polish && (modifiers & USBH_KEYBOARD_MOD__RIGHT_ALT));

        if ((key >= KEY_KP_1) && (key <= KEY_KP_DOT) && !(leds & USBH_KEYBOARD_LED__NUM_LOCK)) {
                key = KEYPAD[key - KEY_KP_1];
        }

        for (size_t i = 0; i < ARRAY_SIZE(ESCAPE); i++) {
                if (ESCAPE[i].key == key) {
                        return put_escape(&ESCAPE[i], modifiers, buf);
                }
        }

        const bool letter = (key >= KEY_A) && (key <= KEY_Z);
        const bool upper = letter && (shift != ((leds & USBH_KEYBOARD_LED__CAPS_LOCK) != 0));
        size_t n = 0;
        char c = '\0';

        if (key == KEY_BACKSPACE) {
                c = 0x7F;

        } else if ((key == KEY_TAB) && shift) {
                memcpy(buf, "\033[Z", 3);
                return 3;

        } else if (key == KEY_NONUS_HASH) {
                c = shift ? '|' : '\\';

        } else if (key == KEY_NONUS_BSLASH) {
                c = shift ? '>' : '<';

        } else if ((key >= KEY_KP_1) && (key <= KEY_KP_DOT)) {
                c = KEY_CHARS[key][0];

        } else if (key < ARRAY_SIZE(KEY_CHARS)) {
                c = KEY_CHARS[key][letter ? upper : shift];
        }

        if (letter && polish && !ctrl) {
                for (size_t i = 0; i < ARRAY_SIZE(POLISH); i++) {
                        if (POLISH[i].key == KEY_CHARS[key][0]) {
                                memcpy(buf, upper ? POLISH[i].upper : POLISH[i].lower, 2);
                                return 2;
                        }
                }
        }

        if (ctrl) {
                if (letter || (c == '[') || (c == '\\') || (c == ']') || (c == '^') || (c == '_')) {
                        c &= 0x1F;
                } else if (c == '/') {
                        c = 0x1F;
                } else if (key == KEY_SPACE) {
                        c = '\0'; /* NUL cannot be used in terminal */
                }
        }

        if (c != '\0') {
                if (alt) {
                        buf[n++] = '\033';
                }
                buf[n++] = c;
        }

        return n;
}

//==============================================================================
/**
 * @brief  Function returns position of the next field of the report.
 *
 * @param  position     positions of reports [bits]
 * @param  ids          IDs of reports (0: free or not numbered)
 * @param  id           ID of report
 *
 * @return Position or NULL if there are too many reports.
 */
//==============================================================================
static u16_t *get_position(u16_t position[REPORTS_MAX], u8_t ids[REPORTS_MAX], u8_t id)
{
        for (size_t i = 0; i < REPORTS_MAX; i++) {
                if ((ids[i] == id) || (ids[i] == 0)) {
                        ids[i] = id;
                        return &position[i];
                }
        }

        return NULL;
}

//==============================================================================
/**
 * @brief  Function adds field to the layout.
 *
 * @param  layout       layout of reports
 * @param  type         type of field
 * @param  g            global items
 * @param  offset       position in the report [bits]
 * @param  count        number of items
 * @param  usage        the first key or button
 */
//==============================================================================
static void add_field(_USBH_HID_layout_t *layout, enum _usbh_hid_field_type type, const globals_t *g, u16_t offset,
        u16_t count, u8_t usage)
{
        if (layout->fields < _USBH_HID_FIELDS) {
                layout->field[layout->fields++] = (_USBH_HID_field_t){
                        .type = type, .id = g->id, .size = g->size, .usage = usage, .count = count, .offset = offset,
                        .min = g->logical_min,
                        .max = (g->logical_min < 0) ? g->logical_max : cast(i32_t, min(g->logical_max_raw, 0x7FFFFFFFUL))};

                if (type <= _USBH_HID_FIELD__KEY_ARRAY) {
                        layout->keyboard = true;
                } else if ((type == _USBH_HID_FIELD__X) || (type == _USBH_HID_FIELD__Y)) {
                        layout->mouse = true; /* buttons and wheel are used also by other devices */
                } else if (type >= _USBH_HID_FIELD__PAD_BUTTONS) {
                        layout->gamepad = true;
                        layout->pad_id = g->id;
                }
        }
}

//==============================================================================
/**
 * @brief  Function adds fields of Input item.
 *
 * @param  layout       layout of reports
 * @param  g            global items
 * @param  l            local items
 * @param  flags        data of the item
 * @param  offset       position in the report [bits]
 */
//==============================================================================
static void add_input(_USBH_HID_layout_t *layout, const globals_t *g, const locals_t *l, u32_t flags, u16_t offset)
{
        if ((flags & ITEM_CONSTANT) || (g->size == 0) || (g->size > 32)) {
                return;
        }

        if (g->page == PAGE_KEYBOARD) {
                const u8_t first = get_usage(l, g->page, 0) & 0xFF;

                if ((flags & ITEM_VARIABLE) && (g->size == 1)) {
                        add_field(layout, _USBH_HID_FIELD__KEY_BITS, g, offset, min(g->count, 256U - first), first);
                } else if (!(flags & ITEM_VARIABLE) && (g->size == 8) && (g->logical_min == 0)) {
                        add_field(layout, _USBH_HID_FIELD__KEY_ARRAY, g, offset, g->count, 0);
                }

        } else if (g->page == PAGE_BUTTON) {
                const u16_t first = get_usage(l, g->page, 0) & 0xFFFF;

                if ((flags & ITEM_VARIABLE) && (g->size == 1) && (first >= 1) && (first <= 8)) {
                        add_field(layout, _USBH_HID_FIELD__BUTTONS, g, offset, min(g->count, 9U - first), first - 1);
                }

        } else if ((flags & ITEM_VARIABLE) && (flags & ITEM_RELATIVE)) {
                for (size_t i = 0; i < min(g->count, cast(u16_t, USAGES_MAX)); i++) {
                        const u32_t usage = get_usage(l, g->page, i);
                        const u16_t pos = offset + (i * g->size);

                        if (usage == USAGE_X) {
                                add_field(layout, _USBH_HID_FIELD__X, g, pos, 1, 0);
                        } else if (usage == USAGE_Y) {
                                add_field(layout, _USBH_HID_FIELD__Y, g, pos, 1, 0);
                        } else if (usage == USAGE_WHEEL) {
                                add_field(layout, _USBH_HID_FIELD__WHEEL, g, pos, 1, 0);
                        } else if (usage == USAGE_PAN) {
                                add_field(layout, _USBH_HID_FIELD__PAN, g, pos, 1, 0);
                        }
                }
        }
}

//==============================================================================
/**
 * @brief  Function adds fields of Input item of gamepad. Only the first report is
 *         used (other ones: next gamepads of adapter, sensors).
 *
 * @param  layout       layout of reports
 * @param  g            global items
 * @param  l            local items
 * @param  offset       position in the report [bits]
 */
//==============================================================================
static void add_pad_input(_USBH_HID_layout_t *layout, const globals_t *g, const locals_t *l, u16_t offset)
{
        if ((g->size == 0) || (g->size > 16) || (layout->gamepad && (layout->pad_id != g->id))) {
                return;
        }

        if (g->page == PAGE_BUTTON) {
                const u16_t first = get_usage(l, g->page, 0) & 0xFFFF;

                if ((g->size == 1) && (first >= 1) && (first <= 32)) {
                        add_field(layout, _USBH_HID_FIELD__PAD_BUTTONS, g, offset, min(g->count, 33U - first), first - 1);
                }
                return;
        }

        for (size_t i = 0; i < min(g->count, cast(u16_t, USAGES_MAX)); i++) {
                const u32_t usage = get_usage(l, g->page, i);
                const u16_t pos = offset + (i * g->size);
                int axis = -1;

                if (usage == USAGE_HAT) {
                        add_field(layout, _USBH_HID_FIELD__PAD_HAT, g, pos, 1, 0);
                } else if ((usage >= USAGE_X) && (usage < (USAGE_X + AXIS_SLIDER))) {
                        axis = usage - USAGE_X; /* X, Y, Z, Rx, Ry, Rz */
                } else if ((usage == USAGE_SLIDER) || (usage == USAGE_ACCELERATOR)) {
                        axis = AXIS_SLIDER;
                } else if ((usage == USAGE_DIAL) || (usage == USAGE_BRAKE)) {
                        axis = AXIS_DIAL;
                }

                /* the same axis described many times (cheap gamepads): the next free one */
                while ((axis >= 0) && (axis < USBH_GAMEPAD_AXES) && (layout->axes & (1 << axis))) {
                        axis++;
                }

                if ((axis >= 0) && (axis < USBH_GAMEPAD_AXES)) {
                        layout->axes |= 1 << axis;
                        add_field(layout, _USBH_HID_FIELD__PAD_AXIS, g, pos, 1, axis);
                }
        }
}

//==============================================================================
/**
 * @brief  Function scales position of axis to the range -32767..32767.
 *
 * @param  val          position
 * @param  min          minimal value
 * @param  max          maximal value
 *
 * @return Scaled position, 0 if the range is not correct.
 */
//==============================================================================
static i16_t scale_axis(i32_t val, i32_t min, i32_t max)
{
        if ((max <= min) || (val < min) || (val > max)) {
                return (max <= min) ? 0 : (val < min) ? -INT16_MAX : INT16_MAX;
        }

        return cast(i32_t, (cast(i64_t, val - min) * (2 * INT16_MAX)) / (max - min)) - INT16_MAX;
}

//==============================================================================
/**
 * @brief  Function returns directions of hat switch (clockwise from up).
 *
 * @param  val          position
 * @param  min          minimal value
 * @param  max          maximal value, 4 or 8 positions
 *
 * @return Directions (USBH_GAMEPAD_HAT__*), other position: released.
 */
//==============================================================================
static u8_t get_hat(i32_t val, i32_t min, i32_t max)
{
        static const u8_t HAT[8] = {
                USBH_GAMEPAD_HAT__UP,
                USBH_GAMEPAD_HAT__UP | USBH_GAMEPAD_HAT__RIGHT,
                USBH_GAMEPAD_HAT__RIGHT,
                USBH_GAMEPAD_HAT__RIGHT | USBH_GAMEPAD_HAT__DOWN,
                USBH_GAMEPAD_HAT__DOWN,
                USBH_GAMEPAD_HAT__DOWN | USBH_GAMEPAD_HAT__LEFT,
                USBH_GAMEPAD_HAT__LEFT,
                USBH_GAMEPAD_HAT__LEFT | USBH_GAMEPAD_HAT__UP,
        };

        const i32_t n = (val - min) * (((max - min) == 3) ? 2 : 1);

        return ((val >= min) && (val <= max) && (n < 8)) ? HAT[n] : 0;
}

//==============================================================================
/**
 * @brief  Function returns usage of selected field.
 *
 * @param  l            local items
 * @param  page         usage page
 * @param  n            number of field
 *
 * @return Usage with page.
 */
//==============================================================================
static u32_t get_usage(const locals_t *l, u16_t page, size_t n)
{
        if (l->range) {
                return (cast(u32_t, page) << 16) | (l->min + n);
        } else if (l->usages > 0) {
                return l->usage[min(n, cast(size_t, l->usages - 1))];
        } else {
                return 0;
        }
}

//==============================================================================
/**
 * @brief  Function reads value from the report.
 *
 * @param  buf          report
 * @param  offset       position [bits]
 * @param  size         size [bits] (1..32)
 * @param  is_signed    signed value, limited to 16 bits
 *
 * @return Value.
 */
//==============================================================================
static i32_t get_bits(const u8_t *buf, u32_t offset, u8_t size, bool is_signed)
{
        u32_t val = 0;

        for (u8_t i = 0; i < size; i++) {
                val |= cast(u32_t, (buf[(offset + i) / 8] >> ((offset + i) % 8)) & 1) << i;
        }

        if (is_signed) {
                i32_t sval = cast(i32_t, val << (32 - size)) >> (32 - size);
                return min(max(sval, INT16_MIN), INT16_MAX);
        }

        return val;
}

//==============================================================================
/**
 * @brief  Function writes escape sequence of the key. Modifier keys are added as
 *         in xterm: ESC [ 1 ; <modifiers> <letter>, ESC [ <number> ; <modifiers> ~
 *
 * @param  esc          sequence
 * @param  modifiers    pressed modifier keys
 * @param  buf          buffer
 *
 * @return Number of characters.
 */
//==============================================================================
static size_t put_escape(const escape_t *esc, u8_t modifiers, char *buf)
{
        const u8_t mod = ((modifiers & MOD_SHIFT) ? 1 : 0) +
                ((modifiers & (USBH_KEYBOARD_MOD__LEFT_ALT | USBH_KEYBOARD_MOD__RIGHT_ALT)) ? 2 : 0) +
                ((modifiers & MOD_CTRL) ? 4 : 0);
        size_t n = 0;

        buf[n++] = '\033';
        buf[n++] = (esc->ss3 && (mod == 0)) ? 'O' : '[';

        const u8_t number = (esc->number > 0) ? esc->number : ((mod > 0) ? 1 : 0);
        if (number >= 10) {
                buf[n++] = '0' + (number / 10);
        }
        if (number > 0) {
                buf[n++] = '0' + (number % 10);
        }

        if (mod > 0) {
                buf[n++] = ';';
                buf[n++] = '1' + mod;
        }

        buf[n++] = (esc->number > 0) ? '~' : esc->letter;

        return n;
}

/*==============================================================================
  End of file
==============================================================================*/
