#ifndef BUZZ_H
#define BUZZ_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "ds4.h"

#define BUZZ_MAX_CONTROLLERS        4

/*
 * USB ids the hardware actually ships with.
 *
 * Read out of BUZZER.IRX, the IOP driver on the Buzz! Junior RoboJam disc
 * (SCES-54676): its probe at .text 0x0023A4..0x0025DC compares idVendor at
 * descriptor offset 8 and idProduct at offset 10 against this exact set, and
 * the same ids sit in its .rodata table at 0x2A88. Nine Sony ids in three
 * groups -- base, +0x20, +0x40 -- which is how a second and third hub on the
 * same bus enumerate, plus one id matched on product alone whatever the vendor
 * (the Logitech-built hub, 0x046D:0xC220).
 */
#define SONY_BUZZ_PID_WIRELESS      0x0002  // Sony Buzz! 4-player USB receiver, hub 1
#define SONY_BUZZ_PID_WIRELESS_2    0x0022  // same receiver, hub 2
#define SONY_BUZZ_PID_WIRELESS_3    0x0042  // same receiver, hub 3
#define SONY_BUZZ_PID_WIRED         0x1000  // Namtai wired Buzz! controller set, hub 1
#define SONY_BUZZ_PID_WIRED_2       0x1020  // same set, hub 2
#define SONY_BUZZ_PID_WIRED_3       0x1040  // same set, hub 3
#define SONY_BUZZ_PID_ALT           0x0001  // early/alternate firmware, hub 1
#define SONY_BUZZ_PID_ALT_2         0x0021  // same, hub 2
#define SONY_BUZZ_PID_ALT_3         0x0041  // same, hub 3
#define BUZZ_PID_ANY_VENDOR         0xC220  // Logitech-built hub, accepted on product id alone

// 5 buttons per Buzz! handset (physical order top-to-bottom: Red, Blue, Orange, Green, Yellow;
// USB HID bit order per 5-bit group: Red, Yellow, Green, Orange, Blue)
#define BUZZ_BTN_RED                (1u << 0)
#define BUZZ_BTN_YELLOW             (1u << 1)
#define BUZZ_BTN_GREEN              (1u << 2)
#define BUZZ_BTN_ORANGE             (1u << 3)
#define BUZZ_BTN_BLUE               (1u << 4)

// Sony-branded hubs: vendor 0x054C plus one of the nine product ids.
static inline bool buzz_is_sony_vid_pid(uint16_t vid, uint16_t pid) {
    if (vid != 0x054C) return false;
    switch (pid) {
        case SONY_BUZZ_PID_WIRELESS:
        case SONY_BUZZ_PID_WIRELESS_2:
        case SONY_BUZZ_PID_WIRELESS_3:
        case SONY_BUZZ_PID_WIRED:
        case SONY_BUZZ_PID_WIRED_2:
        case SONY_BUZZ_PID_WIRED_3:
        case SONY_BUZZ_PID_ALT:
        case SONY_BUZZ_PID_ALT_2:
        case SONY_BUZZ_PID_ALT_3:
            return true;
        default:
            return false;
    }
}

// The Logitech-built hub is matched on product id alone, exactly as the PS2
// driver does -- it is sold under more than one vendor id.
static inline bool buzz_is_third_party_pid(uint16_t vid, uint16_t pid) {
    (void)vid;
    return (pid == BUZZ_PID_ANY_VENDOR);
}

static inline bool buzz_is_supported_vid_pid(uint16_t vid, uint16_t pid) {
    return buzz_is_sony_vid_pid(vid, pid) || buzz_is_third_party_pid(vid, pid);
}

// Which hub of a multi-hub set this id is: 0, 1 or 2. Handsets are numbered
// hub * 4 + buzzer, so two hubs give eight players.
static inline int buzz_hub_index(uint16_t vid, uint16_t pid) {
    if (vid != 0x054C) return 0;
    if ((pid & 0xFF) >= 0x40) return 2;
    if ((pid & 0xFF) >= 0x20) return 1;
    return 0;
}

static inline uint64_t buzz_slot_device_key(uint16_t vid, uint16_t pid, int buzzer_idx) {
    return ((uint64_t)vid << 24) | ((uint64_t)pid << 8) | (uint64_t)(buzzer_idx & 0xFF);
}

static inline uint64_t buzz_slot_device_key_ex(uint16_t vid, uint16_t pid, uint8_t bus, uint8_t addr, int buzzer_idx) {
    return ((uint64_t)vid << 40) | ((uint64_t)pid << 24) | ((uint64_t)bus << 16) | ((uint64_t)addr << 8) | (uint64_t)(buzzer_idx & 0xFF);
}

/*
 * Decode 5-byte (or 6-byte Report-ID-0-prefixed) Sony Buzz! HID input report.
 *
 * Wire layout (raw 5-byte interrupt IN packet):
 *   rx[0..1] : header (typically 0x7F 0x7F or 0x00 0x00)
 *   rx[2..4] : 20 active-high button bits (5 bits x 4 buzzers) + 4 constant high padding bits (0xF0 in rx[4])
 *              Each buzzer N (0..3) at bit offset N*5:
 *                +0 = Red (Big buzzer), +1 = Yellow, +2 = Green, +3 = Orange, +4 = Blue
 *
 * Returns true if packet length was valid (>= 5), filling out_masks[0..3] with BUZZ_BTN_* masks.
 */
static inline bool buzz_decode_report(const uint8_t* rx, int len, uint8_t out_masks[BUZZ_MAX_CONTROLLERS]) {
    if (!rx || !out_masks || len < 5) return false;

    int off = 0;
    // Some HID transport layers prepend Report ID 0x00 before the 5-byte Buzz payload
    if (len >= 6 && rx[0] == 0x00 &&
        ((rx[1] == 0x7F && rx[2] == 0x7F) ||
         ((rx[5] & 0xF0) == 0xF0 && (rx[4] & 0xF0) != 0xF0))) {
        off = 1;
    }

    uint32_t packed = (uint32_t)rx[off + 2]
                    | ((uint32_t)rx[off + 3] << 8)
                    | ((uint32_t)(rx[off + 4] & 0x0F) << 16);

    for (int i = 0; i < BUZZ_MAX_CONTROLLERS; i++) {
        out_masks[i] = (uint8_t)((packed >> (i * 5)) & 0x1F);
    }
    return true;
}

/*
 * Convert a single Buzz! handset's 5-bit button state into DualShock 4 OrbisPadData.
 *
 * One mapping, everywhere. There used to be two: a navigation map for the
 * "Who is using this controller?" screen and a face-button map for everything
 * else, chosen by whether the slot had a confirmed user. The daemon cannot see
 * what is on screen. A handset that sceMbusBindDeviceWithUserId bound to the
 * initial user counts as confirmed the instant it is opened, while the console
 * is still showing the picker, so the picker got the face-button map and the
 * big red buzzer sent R1 -- a button that screen ignores. A flag that cannot be
 * observed is not a flag worth branching on.
 *
 *   Red    = Cross       confirm / select
 *   Blue   = D-pad Left
 *   Orange = D-pad Right
 *   Green  = D-pad Up
 *   Yellow = D-pad Down
 *
 * Held together, with the individual bits suppressed:
 *   Red + Blue + Yellow = PS       home
 *   Blue + Yellow       = Circle   back
 *   Blue + Green        = Options
 *
 * Anything that turns these pad buttons back into colours (a PS2 emulator
 * feature script reading the virtual pad, say) carries the inverse of this
 * table: change one alone and every colour lands on the wrong button. Scripts
 * that read /data/morylepad/buzz.state instead get the raw colour bits per
 * handset and do not depend on this table at all (see vpad.c, "party state
 * file").
 */
static inline void buzz_to_ds4(uint8_t btn_mask, OrbisPadData* ds4) {
    if (!ds4) return;
    memset(ds4, 0, sizeof(*ds4));
    ds4->leftStick.x = DS4_STICK_CENTER;
    ds4->leftStick.y = DS4_STICK_CENTER;
    ds4->rightStick.x = DS4_STICK_CENTER;
    ds4->rightStick.y = DS4_STICK_CENTER;
    ds4->connected = 1;
    ds4->count = 1;

    uint32_t buttons = 0;
    if (btn_mask & BUZZ_BTN_RED)    buttons |= DS4_BUTTON_CROSS;
    if (btn_mask & BUZZ_BTN_BLUE)   buttons |= DS4_BUTTON_DPAD_LEFT;
    if (btn_mask & BUZZ_BTN_ORANGE) buttons |= DS4_BUTTON_DPAD_RIGHT;
    if (btn_mask & BUZZ_BTN_GREEN)  buttons |= DS4_BUTTON_DPAD_UP;
    if (btn_mask & BUZZ_BTN_YELLOW) buttons |= DS4_BUTTON_DPAD_DOWN;

    const uint8_t combo_home    = (uint8_t)(BUZZ_BTN_RED | BUZZ_BTN_BLUE | BUZZ_BTN_YELLOW);
    const uint8_t combo_back    = (uint8_t)(BUZZ_BTN_BLUE | BUZZ_BTN_YELLOW);
    const uint8_t combo_options = (uint8_t)(BUZZ_BTN_BLUE | BUZZ_BTN_GREEN);

    if ((btn_mask & combo_home) == combo_home) {
        buttons &= ~(uint32_t)(DS4_BUTTON_CROSS | DS4_BUTTON_DPAD_LEFT | DS4_BUTTON_DPAD_DOWN);
        buttons |= DS4_BUTTON_PS;
    } else if ((btn_mask & combo_back) == combo_back) {
        buttons &= ~(uint32_t)(DS4_BUTTON_DPAD_LEFT | DS4_BUTTON_DPAD_DOWN);
        buttons |= DS4_BUTTON_CIRCLE;
    } else if ((btn_mask & combo_options) == combo_options) {
        buttons &= ~(uint32_t)(DS4_BUTTON_DPAD_LEFT | DS4_BUTTON_DPAD_UP);
        buttons |= DS4_BUTTON_OPTIONS;
    }

    ds4->buttons = buttons;
}

#endif // BUZZ_H
