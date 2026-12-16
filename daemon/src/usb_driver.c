/*
 * USB Controller Driver Subsystem for MorylePad Daemon
 * Supports multiple concurrent USB controllers (up to 6 physical USB hubs/ports),
 * wired DualSense overflow & charging preservation, Xbox 360/One, Switch Pro/Input,
 * DualShock 3/4, Google Stadia, Sony Buzz! 4-Player, and Generic HID at 250-1000 Hz.
 */

#include "usb_driver.h"
#include "vpad.h"
#include "config.h"
#include "log.h"
#include "ds4.h"
#include "xbox360.h"
#include "xboxone.h"
#include "switch_controller.h"
#include "ps_controllers.h"
#include "controller_detect.h"
#include "buzz.h"
#include "translator.h"
#include "generic_hid.h"
#include "bt_driver.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "daemon_syscalls.h"

#define USB_MAX_SLOTS 6
#define MAX_REMAP_RULES 32
#define MAX_REJECTED_HID_DEVICES 16
#define USB_MAX_SNAPSHOT_DEVICES 16

UsbControllerState g_usb_state;

static int g_hUsbd = 0;

// libSceUsbd dynamic function pointers
typedef int32_t (*sceUsbdInit_t)(void);
typedef void    (*sceUsbdExit_t)(void);
typedef ssize_t (*sceUsbdGetDeviceList_t)(libusb_device***);
typedef void    (*sceUsbdFreeDeviceList_t)(libusb_device**);
typedef int32_t (*sceUsbdGetDeviceDescriptor_t)(libusb_device*, struct libusb_device_descriptor*);
typedef int32_t (*sceUsbdGetActiveConfigDescriptor_t)(libusb_device*, struct libusb_config_descriptor**);
typedef void    (*sceUsbdFreeConfigDescriptor_t)(struct libusb_config_descriptor*);
typedef int32_t (*sceUsbdOpen_t)(libusb_device*, libusb_device_handle**);
typedef void    (*sceUsbdClose_t)(libusb_device_handle*);
typedef int32_t (*sceUsbdClaimInterface_t)(libusb_device_handle*, int32_t);
typedef int32_t (*sceUsbdReleaseInterface_t)(libusb_device_handle*, int32_t);
typedef int32_t (*sceUsbdInterruptTransfer_t)(libusb_device_handle*, uint8_t, uint8_t*, int32_t, int32_t*, uint32_t);
typedef int32_t (*sceUsbdControlTransfer_t)(libusb_device_handle*, uint8_t, uint8_t, uint16_t, uint16_t, unsigned char*, uint16_t, uint32_t);
typedef int32_t (*sceUsbdCheckConnected_t)(libusb_device_handle*);
typedef int32_t (*sceUsbdClearHalt_t)(libusb_device_handle*, uint8_t);
typedef int32_t (*sceUsbdDetachKernelDriver_t)(libusb_device_handle*, int32_t);
typedef int32_t (*sceUsbdKernelDriverActive_t)(libusb_device_handle*, int32_t);
typedef int32_t (*sceUsbdSetInterfaceAltSetting_t)(libusb_device_handle*, int32_t, int32_t);
typedef int32_t (*sceUsbdGetConfiguration_t)(libusb_device_handle*, int32_t*);
typedef int32_t (*sceUsbdSetConfiguration_t)(libusb_device_handle*, int32_t);
typedef int32_t (*sceUsbdGetConfigDescriptor_t)(libusb_device*, uint8_t, struct libusb_config_descriptor**);
typedef uint8_t (*sceUsbdGetBusNumber_t)(libusb_device*);
typedef uint8_t (*sceUsbdGetDeviceAddress_t)(libusb_device*);

static sceUsbdInit_t                       p_sceUsbdInit = NULL;
static sceUsbdExit_t                       p_sceUsbdExit = NULL;
static sceUsbdGetDeviceList_t              p_sceUsbdGetDeviceList = NULL;
static sceUsbdFreeDeviceList_t             p_sceUsbdFreeDeviceList = NULL;
static sceUsbdGetDeviceDescriptor_t        p_sceUsbdGetDeviceDescriptor = NULL;
static sceUsbdGetActiveConfigDescriptor_t  p_sceUsbdGetActiveConfigDescriptor = NULL;
static sceUsbdFreeConfigDescriptor_t       p_sceUsbdFreeConfigDescriptor = NULL;
static sceUsbdOpen_t                       p_sceUsbdOpen = NULL;
static sceUsbdClose_t                      p_sceUsbdClose = NULL;
static sceUsbdClaimInterface_t             p_sceUsbdClaimInterface = NULL;
static sceUsbdReleaseInterface_t           p_sceUsbdReleaseInterface = NULL;
static sceUsbdInterruptTransfer_t          p_sceUsbdInterruptTransfer = NULL;
static sceUsbdControlTransfer_t            p_sceUsbdControlTransfer = NULL;
static sceUsbdCheckConnected_t             p_sceUsbdCheckConnected = NULL;
static sceUsbdClearHalt_t                  p_sceUsbdClearHalt = NULL;
static sceUsbdDetachKernelDriver_t         p_sceUsbdDetachKernelDriver = NULL;
static sceUsbdKernelDriverActive_t         p_sceUsbdKernelDriverActive = NULL;
static sceUsbdSetInterfaceAltSetting_t     p_sceUsbdSetInterfaceAltSetting = NULL;
static sceUsbdGetConfiguration_t           p_sceUsbdGetConfiguration = NULL;
static sceUsbdSetConfiguration_t           p_sceUsbdSetConfiguration = NULL;
static sceUsbdGetConfigDescriptor_t        p_sceUsbdGetConfigDescriptor = NULL;
static sceUsbdGetBusNumber_t               p_sceUsbdGetBusNumber = NULL;
static sceUsbdGetDeviceAddress_t           p_sceUsbdGetDeviceAddress = NULL;

int32_t usbd_get_active_config_descriptor(libusb_device* dev, struct libusb_config_descriptor** config) {
    if (p_sceUsbdGetActiveConfigDescriptor && p_sceUsbdGetActiveConfigDescriptor(dev, config) == 0 && *config) {
        return 0;
    }
    if (p_sceUsbdGetConfigDescriptor && p_sceUsbdGetConfigDescriptor(dev, 0, config) == 0 && *config) {
        return 0;
    }
    return -1;
}

void usbd_free_config_descriptor(struct libusb_config_descriptor* config) {
    if (p_sceUsbdFreeConfigDescriptor && config) {
        p_sceUsbdFreeConfigDescriptor(config);
    }
}

static int load_usbd(void) {
    if (g_hUsbd != 0) return 0;

    int h = 0;
    if (daemon_sys_load_prx("/system/common/lib/libSceUsbd.sprx", &h) < 0 || h == 0) {
        if (daemon_sys_load_prx("libSceUsbd.sprx", &h) < 0 || h == 0) {
            daemon_log(LOG_LEVEL_ERROR, "Failed to load libSceUsbd.sprx");
            return -1;
        }
    }
    g_hUsbd = h;

    daemon_sys_dlsym(g_hUsbd, "sceUsbdInit", (void**)&p_sceUsbdInit);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdExit", (void**)&p_sceUsbdExit);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdGetDeviceList", (void**)&p_sceUsbdGetDeviceList);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdFreeDeviceList", (void**)&p_sceUsbdFreeDeviceList);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdGetDeviceDescriptor", (void**)&p_sceUsbdGetDeviceDescriptor);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdGetActiveConfigDescriptor", (void**)&p_sceUsbdGetActiveConfigDescriptor);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdFreeConfigDescriptor", (void**)&p_sceUsbdFreeConfigDescriptor);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdOpen", (void**)&p_sceUsbdOpen);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdClose", (void**)&p_sceUsbdClose);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdClaimInterface", (void**)&p_sceUsbdClaimInterface);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdReleaseInterface", (void**)&p_sceUsbdReleaseInterface);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdInterruptTransfer", (void**)&p_sceUsbdInterruptTransfer);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdControlTransfer", (void**)&p_sceUsbdControlTransfer);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdCheckConnected", (void**)&p_sceUsbdCheckConnected);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdClearHalt", (void**)&p_sceUsbdClearHalt);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdDetachKernelDriver", (void**)&p_sceUsbdDetachKernelDriver);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdKernelDriverActive", (void**)&p_sceUsbdKernelDriverActive);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdSetInterfaceAltSetting", (void**)&p_sceUsbdSetInterfaceAltSetting);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdGetConfiguration", (void**)&p_sceUsbdGetConfiguration);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdSetConfiguration", (void**)&p_sceUsbdSetConfiguration);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdGetConfigDescriptor", (void**)&p_sceUsbdGetConfigDescriptor);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdGetBusNumber", (void**)&p_sceUsbdGetBusNumber);
    daemon_sys_dlsym(g_hUsbd, "sceUsbdGetDeviceAddress", (void**)&p_sceUsbdGetDeviceAddress);

    if (p_sceUsbdInit) {
        p_sceUsbdInit();
    }
    daemon_log(LOG_LEVEL_INFO, "libSceUsbd initialized successfully (handle=0x%X)", g_hUsbd);
    return 0;
}

typedef struct {
    uint32_t src_bit;
    uint32_t dst_bit;
} ButtonRemapRule;

typedef struct {
    UsbControllerState state;
    libusb_device_handle *dev_handle;
    libusb_device *cur_dev;
    uint8_t bus_num;
    uint8_t dev_addr;
    uint64_t device_key;
    int claimed_interface;
    int kbd_interface;
    int vpad_slot;
    OrbisPadData last_ds4;
    uint64_t connect_time_us;
    bool is_reenum_ds4;
    bool switch_pro_full_mode;
    uint8_t xboxone_guide;
    uint8_t gip_init_seq;
    uint8_t switch_rumble_cnt;
    uint8_t ds_usb_seq;
    bool ds_usb_init_out;
    uint8_t ds_battery_pct;
    uint8_t ds_battery_status;
    int last_logged_ds_batt;
    uint8_t last_logged_ds_batt_st;
    uint64_t ps_down_since_us;
    bool ps_quickmenu_notified;
    uint64_t last_qm_notify_us;
    bool copilot_combo_latched;
    uint64_t bt_mac;
    bool has_bt_mac;
    uint64_t last_ds_output_us;
    uint8_t last_large;
    uint8_t last_small;
    uint8_t last_l2;
    uint8_t last_r2;
    uint8_t last_sent_l2;
    uint8_t last_sent_r2;
    uint8_t last_color[3];
    int logged_first_report;
    int logged_x360_report;
    int logged_xone_report;
    int logged_generic_report;
    int logged_ds4_report;
    int logged_ds3_report;
    int logged_stadia_report;
    int logged_sw_report;
    int logged_ds_usb_report;
    int logged_buzz_report;
    int buzz_leds_primed;
    int last_guide_pressed;
    int consecutive_disconnects;
    int consecutive_transfer_errors;
    int consecutive_timeouts;
    int x360_ep_out_stalls;
    int xone_ep_out_stalls;
    int ds4_ep_out_stalls;
    int ds_ep_out_stalls;
    int x360_wireless_present;
    bool share_combo_active;
    bool share_was_down;
    bool share_hold_forwarded;
    uint64_t share_down_since_us;
    uint64_t share_tap_until_us;
    ButtonRemapRule remap_rules[MAX_REMAP_RULES];
    int remap_rule_count;
    int buzz_vpad_slots[BUZZ_MAX_CONTROLLERS];
    OrbisPadData buzz_last_ds4[BUZZ_MAX_CONTROLLERS];
    uint8_t buzz_last_masks[BUZZ_MAX_CONTROLLERS];
    uint8_t buzz_leds[BUZZ_MAX_CONTROLLERS];
    uint8_t buzz_wants_pad;  // bit per handset: pressed, pad not opened yet
} UsbSlotCtx;

static UsbSlotCtx s_usb_slots[USB_MAX_SLOTS];
static ButtonRemapRule s_bt_remap_rules[MAX_REMAP_RULES];
static int s_bt_remap_rule_count = 0;

static TranslatorConfig s_trans_cfg;
static uint64_t s_last_rescan_us = 0;

// Bus topology discovery / clone caches
static uint16_t s_failed_cooldown_vid = 0;
static uint16_t s_failed_cooldown_pid = 0;
static uint64_t s_failed_cooldown_until_us = 0;
static uint64_t s_last_switch_clone_seen_us = 0;
static uint64_t s_last_unclaimed_ds4_disconnect_us = 0;
static int      s_unclaimed_ds4_cycle_count = 0;
static bool     s_force_claim_cycling_ds4 = false;
static uint16_t s_cached_sony_vid = 0;
static uint16_t s_cached_sony_pid = 0;
static int      s_cached_sony_result = -1;

typedef struct {
    uint16_t vid;
    uint16_t pid;
} RejectedHidEntry;
static RejectedHidEntry s_rejected_hid[MAX_REJECTED_HID_DEVICES];
static int s_rejected_hid_count = 0;

typedef struct {
    uint16_t vid;
    uint16_t pid;
    uint8_t  bDeviceClass;
} UsbDeviceSnapshot;
static UsbDeviceSnapshot s_last_bus_devices[USB_MAX_SNAPSHOT_DEVICES];
static int s_last_bus_device_count = -1;

static const uint8_t s_ds3_output_template[49] = {
    0x01, /* Report ID 0x01 */
    0x00, /* padding */
    0xFF, 0x00, /* right (small) motor duration, on/off */
    0xFF, 0x00, /* left (large) motor duration, force */
    0x00, 0x00, 0x00, 0x00,
    0x02, /* LED_1 = 0x02 */
    0xFF, 0x27, 0x10, 0x00, 0x32, /* LED 4 */
    0xFF, 0x27, 0x10, 0x00, 0x32, /* LED 3 */
    0xFF, 0x27, 0x10, 0x00, 0x32, /* LED 2 */
    0xFF, 0x27, 0x10, 0x00, 0x32, /* LED 1 */
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

static const uint8_t s_usb_color_presets[10][3] = {
    {   0, 112, 209 }, // 0: PlayStation Blue
    { 255,  25,  25 }, // 1: Crimson Red
    {   0, 225,  45 }, // 2: Emerald Green
    { 165,  25, 255 }, // 3: Royal Purple
    {   0, 235, 255 }, // 4: Neon Cyan
    { 255, 255, 255 }, // 5: Crisp White
    { 255, 115,   0 }, // 6: Blaze Orange
    { 255,  25, 150 }, // 7: Magenta Pink
    { 255, 205,   0 }, // 8: Solar Gold
    {   0, 255, 145 }  // 9: Aqua Mint
};

static const uint8_t s_usb_player_palette[12][3] = {
    {   0, 112, 255 }, // P1
    { 255,  25,  25 }, // P2
    {   0, 225,  45 }, // P3
    { 165,  25, 255 }, // P4
    { 255, 115,   0 }, // P5
    {   0, 235, 255 }, // P6
    { 255, 200,   0 }, // P7
    { 255,  25, 150 }, // P8
    { 235, 240, 255 }, // P9
    {   0, 255, 145 }, // P10
    { 255,  60,  30 }, // P11
    {  90,  60, 255 }  // P12
};

static void slot_reset_defaults(UsbSlotCtx *ctx) {
    if (!ctx) return;
    memset(ctx, 0, sizeof(*ctx));
    ctx->claimed_interface = -1;
    ctx->kbd_interface = -1;
    ctx->vpad_slot = -1;
    ctx->x360_wireless_present = -1;
    ctx->gip_init_seq = 1;
    ctx->last_logged_ds_batt = -1;
    ctx->last_ds4.leftStick.x = 128;
    ctx->last_ds4.leftStick.y = 128;
    ctx->last_ds4.rightStick.x = 128;
    ctx->last_ds4.rightStick.y = 128;
    for (int b = 0; b < BUZZ_MAX_CONTROLLERS; b++) {
        ctx->buzz_vpad_slots[b] = -1;
        ctx->buzz_last_ds4[b].leftStick.x = DS4_STICK_CENTER;
        ctx->buzz_last_ds4[b].leftStick.y = DS4_STICK_CENTER;
        ctx->buzz_last_ds4[b].rightStick.x = DS4_STICK_CENTER;
        ctx->buzz_last_ds4[b].rightStick.y = DS4_STICK_CENTER;
    }
}

static void usb_sync_legacy_state(void) {
    UsbSlotCtx *first = NULL;
    uint8_t best_interval = 0;
    for (int i = 0; i < USB_MAX_SLOTS; i++) {
        if (s_usb_slots[i].state.connected) {
            if (!first) first = &s_usb_slots[i];
            if (s_usb_slots[i].state.bInterval > 0 && s_usb_slots[i].state.bInterval < 4) {
                best_interval = s_usb_slots[i].state.bInterval;
            }
        }
    }
    if (first) {
        g_usb_state = first->state;
        if (best_interval > 0) g_usb_state.bInterval = best_interval;
    } else {
        memset(&g_usb_state, 0, sizeof(g_usb_state));
    }
}

int usb_driver_active_count(void) {
    int count = 0;
    for (int i = 0; i < USB_MAX_SLOTS; i++) {
        if (s_usb_slots[i].state.connected) count++;
    }
    return count;
}

static bool has_active_generic_hid_slot(void) {
    for (int i = 0; i < USB_MAX_SLOTS; i++) {
        if (s_usb_slots[i].state.connected && s_usb_slots[i].state.type == CONTROLLER_GENERIC_HID) {
            return true;
        }
    }
    return false;
}

static const char* controller_type_to_str(ControllerType type);
static const char* controller_type_to_id(ControllerType type);
static const char* controller_icon_kind(ControllerType type);
static const char* controller_friendly_name(ControllerType type, uint16_t vid, uint16_t pid);

static void write_status_file(void) {
    bt_driver_write_status();
}

static bool is_rejected_hid_device(uint16_t vid, uint16_t pid) {
    for (int i = 0; i < s_rejected_hid_count; i++) {
        if (s_rejected_hid[i].vid == vid && s_rejected_hid[i].pid == pid) {
            return true;
        }
    }
    return false;
}

static void add_rejected_hid_device(uint16_t vid, uint16_t pid) {
    if (is_rejected_hid_device(vid, pid)) return;
    if (s_rejected_hid_count < MAX_REJECTED_HID_DEVICES) {
        s_rejected_hid[s_rejected_hid_count].vid = vid;
        s_rejected_hid[s_rejected_hid_count].pid = pid;
        s_rejected_hid_count++;
    }
}

#define REMAP_BTN_COUNT 17
typedef struct {
    const char* name;
    uint32_t    bit;
} RemapButtonDef;

static const RemapButtonDef s_remap_btns[REMAP_BTN_COUNT] = {
    { "cross",    DS4_BUTTON_CROSS },
    { "circle",   DS4_BUTTON_CIRCLE },
    { "square",   DS4_BUTTON_SQUARE },
    { "triangle", DS4_BUTTON_TRIANGLE },
    { "l1",       DS4_BUTTON_L1 },
    { "r1",       DS4_BUTTON_R1 },
    { "l2",       DS4_BUTTON_L2 },
    { "r2",       DS4_BUTTON_R2 },
    { "l3",       DS4_BUTTON_L3 },
    { "r3",       DS4_BUTTON_R3 },
    { "share",    DS4_BUTTON_SHARE },
    { "create",   DS4_BUTTON_SHARE },
    { "options",  DS4_BUTTON_OPTIONS },
    { "touchpad", DS4_BUTTON_TOUCHPAD },
    { "ps",       DS4_BUTTON_PS },
    { "up",       DS4_BUTTON_DPAD_UP },
    { "down",     DS4_BUTTON_DPAD_DOWN }
};

static bool remap_str_eq(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (*b + 32) : *b;
        if (ca != cb) return false;
        a++; b++;
    }
    return (*a == '\0' && *b == '\0');
}

static bool parse_remap_btn_name(const char* name, uint32_t* out_bit) {
    if (!name || !out_bit) return false;
    if (remap_str_eq(name, "none") || remap_str_eq(name, "disabled")) {
        *out_bit = 0;
        return true;
    }
    if (remap_str_eq(name, "left")  || remap_str_eq(name, "dpad_left"))  { *out_bit = DS4_BUTTON_DPAD_LEFT;  return true; }
    if (remap_str_eq(name, "right") || remap_str_eq(name, "dpad_right")) { *out_bit = DS4_BUTTON_DPAD_RIGHT; return true; }
    if (remap_str_eq(name, "dpad_up"))   { *out_bit = DS4_BUTTON_DPAD_UP;   return true; }
    if (remap_str_eq(name, "dpad_down")) { *out_bit = DS4_BUTTON_DPAD_DOWN; return true; }
    if (remap_str_eq(name, "a")) { *out_bit = DS4_BUTTON_CROSS;    return true; }
    if (remap_str_eq(name, "b")) { *out_bit = DS4_BUTTON_CIRCLE;   return true; }
    if (remap_str_eq(name, "x")) { *out_bit = DS4_BUTTON_SQUARE;   return true; }
    if (remap_str_eq(name, "y")) { *out_bit = DS4_BUTTON_TRIANGLE; return true; }
    if (remap_str_eq(name, "lb") || remap_str_eq(name, "l"))  { *out_bit = DS4_BUTTON_L1; return true; }
    if (remap_str_eq(name, "rb") || remap_str_eq(name, "r"))  { *out_bit = DS4_BUTTON_R1; return true; }
    if (remap_str_eq(name, "lt") || remap_str_eq(name, "zl")) { *out_bit = DS4_BUTTON_L2; return true; }
    if (remap_str_eq(name, "rt") || remap_str_eq(name, "zr")) { *out_bit = DS4_BUTTON_R2; return true; }
    if (remap_str_eq(name, "ls")) { *out_bit = DS4_BUTTON_L3; return true; }
    if (remap_str_eq(name, "rs")) { *out_bit = DS4_BUTTON_R3; return true; }
    if (remap_str_eq(name, "view") || remap_str_eq(name, "back") ||
        remap_str_eq(name, "select") || remap_str_eq(name, "minus")) {
        *out_bit = DS4_BUTTON_SHARE;
        return true;
    }
    if (remap_str_eq(name, "menu") || remap_str_eq(name, "start") || remap_str_eq(name, "plus")) {
        *out_bit = DS4_BUTTON_OPTIONS;
        return true;
    }
    if (remap_str_eq(name, "home") || remap_str_eq(name, "guide")) {
        *out_bit = DS4_BUTTON_PS;
        return true;
    }
    for (int i = 0; i < REMAP_BTN_COUNT; i++) {
        if (remap_str_eq(name, s_remap_btns[i].name)) {
            *out_bit = s_remap_btns[i].bit;
            return true;
        }
    }
    return false;
}

static void load_controller_remap_ini_into(uint16_t vid, uint16_t pid, ButtonRemapRule* out_rules, int* out_count) {
    *out_count = 0;
    if (vid == 0 && pid == 0) return;

    char path[128];
    const char* dirs[] = {
        "/data/morylepad/controllers",
        "/user/data/morylepad/controllers",
        "/data/morylefamily/controllers",
        "/user/data/morylefamily/controllers",
        "/data/onefamily/controllers",
        "/user/data/onefamily/controllers"
    };
    int fd = -1;
    for (int d = 0; d < 6 && fd < 0; d++) {
        snprintf(path, sizeof(path), "%s/%04X_%04X.ini", dirs[d], vid, pid);
        fd = daemon_sys_open(path, 0 /* O_RDONLY */, 0);
        if (fd < 0) {
            snprintf(path, sizeof(path), "%s/%04x_%04x.ini", dirs[d], vid, pid);
            fd = daemon_sys_open(path, 0 /* O_RDONLY */, 0);
        }
    }
    if (fd < 0) return;

    char buf[2048];
    memset(buf, 0, sizeof(buf));
    int n = daemon_sys_read(fd, buf, sizeof(buf) - 1);
    daemon_sys_close(fd);
    if (n <= 0) return;

    char* line = buf;
    while (line && *line) {
        char* next = strchr(line, '\n');
        if (next) *next++ = '\0';

        while (*line == ' ' || *line == '\t' || *line == '\r') line++;
        if (*line == '\0' || *line == '#' || *line == ';' || *line == '[') {
            line = next;
            continue;
        }

        char* eq = strchr(line, '=');
        if (eq && *out_count < MAX_REMAP_RULES) {
            *eq = '\0';
            char* key = line;
            char* val = eq + 1;
            char* kend = key + strlen(key) - 1;
            while (kend > key && (*kend == ' ' || *kend == '\t' || *kend == '\r')) *kend-- = '\0';
            while (*val == ' ' || *val == '\t' || *val == '\r') val++;
            char* vend = val + strlen(val) - 1;
            while (vend > val && (*vend == ' ' || *vend == '\t' || *vend == '\r')) *vend-- = '\0';

            if ((strncmp(key, "remap_", 6) == 0 || strncmp(key, "REMAP_", 6) == 0)) {
                key += 6;
            }
            uint32_t src_bit = 0, dst_bit = 0;
            if (parse_remap_btn_name(key, &src_bit) && src_bit != 0 && parse_remap_btn_name(val, &dst_bit)) {
                daemon_log(LOG_LEVEL_INFO, "  Remap rule [%d]: %s (0x%08X) -> %s (0x%08X)",
                           *out_count, key, src_bit, val, dst_bit);
                out_rules[*out_count].src_bit = src_bit;
                out_rules[*out_count].dst_bit = dst_bit;
                (*out_count)++;
            }
        }
        line = next;
    }

    if (*out_count > 0) {
        daemon_log(LOG_LEVEL_INFO, "Loaded %d custom button remap rule(s) from %s", *out_count, path);
    }
}

void usb_driver_load_remap_for_bt(void) {
    load_controller_remap_ini_into(0x054C, 0x0CE6, s_bt_remap_rules, &s_bt_remap_rule_count);
    if (s_bt_remap_rule_count == 0) {
        load_controller_remap_ini_into(0x054C, 0x0DF2, s_bt_remap_rules, &s_bt_remap_rule_count);
    }
}

static void apply_remap_to_ds4(const ButtonRemapRule* rules, int count, OrbisPadData* ds4) {
    if (!ds4 || !rules || count <= 0) return;
    uint32_t orig_btns = ds4->buttons;
    uint32_t new_btns  = orig_btns;
    for (int i = 0; i < count; i++) {
        new_btns &= ~rules[i].src_bit;
        if (orig_btns & rules[i].src_bit) {
            if (rules[i].src_bit == DS4_BUTTON_L2) ds4->analogButtons.l2 = 0;
            else if (rules[i].src_bit == DS4_BUTTON_R2) ds4->analogButtons.r2 = 0;
        }
    }
    for (int i = 0; i < count; i++) {
        if (orig_btns & rules[i].src_bit) {
            new_btns |= rules[i].dst_bit;
            if (rules[i].dst_bit == DS4_BUTTON_L2 && ds4->analogButtons.l2 == 0) {
                ds4->analogButtons.l2 = 255;
            } else if (rules[i].dst_bit == DS4_BUTTON_R2 && ds4->analogButtons.r2 == 0) {
                ds4->analogButtons.r2 = 255;
            }
        }
    }
    ds4->buttons = new_btns;
}

void usb_driver_apply_bt_remap(OrbisPadData* ds4) {
    apply_remap_to_ds4(s_bt_remap_rules, s_bt_remap_rule_count, ds4);
}

void usb_driver_reload_remap(void) {
    for (int i = 0; i < USB_MAX_SLOTS; i++) {
        if (s_usb_slots[i].state.connected) {
            load_controller_remap_ini_into(s_usb_slots[i].state.vid, s_usb_slots[i].state.pid,
                                           s_usb_slots[i].remap_rules, &s_usb_slots[i].remap_rule_count);
            if (s_usb_slots[i].state.type == CONTROLLER_GENERIC_HID) {
                generic_hid_reload(s_usb_slots[i].state.vid, s_usb_slots[i].state.pid);
            }
        }
    }
    usb_driver_load_remap_for_bt();
}

static void buzz_send_leds(libusb_device_handle* h, int intf_num, const uint8_t leds[BUZZ_MAX_CONTROLLERS]) {
    if (!h || intf_num < 0 || !p_sceUsbdControlTransfer) return;
    uint8_t pkt[7] = {
        0x00,
        leds[0] ? 0xFF : 0x00,
        leds[1] ? 0xFF : 0x00,
        leds[2] ? 0xFF : 0x00,
        leds[3] ? 0xFF : 0x00,
        0x00,
        0x00
    };
    p_sceUsbdControlTransfer(h, 0x21, 0x09, 0x0200, (uint16_t)intf_num, pkt, sizeof(pkt), 50);
}

static void close_slot(UsbSlotCtx* ctx) {
    if (!ctx || (!ctx->state.connected && !ctx->dev_handle)) return;

    bool had_vpad = (ctx->vpad_slot >= 0) ? vpad_slot_is_active(ctx->vpad_slot) : false;
    for (int b = 0; b < BUZZ_MAX_CONTROLLERS; b++) {
        if (ctx->buzz_vpad_slots[b] >= 0) {
            had_vpad |= vpad_slot_is_active(ctx->buzz_vpad_slots[b]);
        }
    }
    uint16_t closing_vid = ctx->state.vid;
    uint16_t closing_pid = ctx->state.pid;
    ControllerType closing_type = ctx->state.type;
    int had_any_reports = ctx->logged_first_report;
    int had_errors = ctx->consecutive_transfer_errors;

    uint64_t alive_us = (ctx->connect_time_us > 0) ? (daemon_sys_time_us() - ctx->connect_time_us) : UINT64_MAX;
    bool is_reenum_disconnect = (ctx->is_reenum_ds4 && !had_any_reports && alive_us < 2000000ULL);

    // Handsets riding the hub's pad go first, so closing the pad itself never
    // promotes one of them to a console controller of its own on the way out.
    for (int pass = 0; pass < 2; pass++) {
        for (int b = BUZZ_MAX_CONTROLLERS - 1; b >= 0; b--) {
            int s = ctx->buzz_vpad_slots[b];
            if (s < 0) continue;
            if (pass == 0 && !vpad_slot_is_copilot(s)) continue;
            vpad_slot_close(s);
            ctx->buzz_vpad_slots[b] = -1;
        }
    }
    if (ctx->vpad_slot >= 0) {
        vpad_slot_close(ctx->vpad_slot);
        ctx->vpad_slot = -1;
    }
    if (closing_type == CONTROLLER_GENERIC_HID) {
        generic_hid_reset();
    }
    if (ctx->dev_handle) {
        if (ctx->kbd_interface >= 0 && p_sceUsbdReleaseInterface) {
            p_sceUsbdReleaseInterface(ctx->dev_handle, ctx->kbd_interface);
        }
        if (ctx->claimed_interface >= 0 && p_sceUsbdReleaseInterface) {
            p_sceUsbdReleaseInterface(ctx->dev_handle, ctx->claimed_interface);
        }
        if (p_sceUsbdClose) {
            p_sceUsbdClose(ctx->dev_handle);
        }
    }

    slot_reset_defaults(ctx);
    usb_sync_legacy_state();
    write_status_file();

    if (!had_any_reports && closing_vid != 0 && had_errors >= 25) {
        s_failed_cooldown_vid = closing_vid;
        s_failed_cooldown_pid = closing_pid;
        s_failed_cooldown_until_us = daemon_sys_time_us() + 15000000ULL;
        daemon_log(LOG_LEVEL_WARN, "Controller VID:0x%04X PID:0x%04X entered 15s cooldown (persistent transfer errors=%d)",
                   closing_vid, closing_pid, had_errors);
    }

    if (is_reenum_disconnect) {
        daemon_log(LOG_LEVEL_INFO, "Controller disconnected from USB (re-enumeration: personality switch in progress)");
    } else {
        daemon_log(LOG_LEVEL_INFO, "Controller (VID:0x%04X PID:0x%04X) disconnected from USB", closing_vid, closing_pid);
        if (had_vpad) {
            daemon_notify_icon(controller_icon_kind(closing_type), "MorylePad: %s Disconnected",
                               controller_friendly_name(closing_type, closing_vid, closing_pid));
        }
    }
}

static int send_init_packet_slot(UsbSlotCtx* ctx, const uint8_t* pkt, int len) {
    if (!ctx || !ctx->dev_handle || !p_sceUsbdInterruptTransfer || ctx->state.endpoint_out == 0) return -1;
    int transferred = 0;
    int r = p_sceUsbdInterruptTransfer(ctx->dev_handle, ctx->state.endpoint_out, (uint8_t*)pkt, len, &transferred, 20);
    if (r != 0 && p_sceUsbdClearHalt) {
        p_sceUsbdClearHalt(ctx->dev_handle, ctx->state.endpoint_out);
    }
    return r;
}

static int send_gip_ack_slot(UsbSlotCtx* ctx, const uint8_t* pkt, int len) {
    if (!ctx || !ctx->dev_handle || !p_sceUsbdInterruptTransfer || ctx->state.endpoint_out == 0) return -1;
    int transferred = 0;
    return p_sceUsbdInterruptTransfer(ctx->dev_handle, ctx->state.endpoint_out, (uint8_t*)pkt, len, &transferred, 5);
}

static void send_gip_announce_response_slot(UsbSlotCtx* ctx) {
    uint8_t start_cmd[] = { 0x05, 0x20, ctx->gip_init_seq++, 0x01, 0x00 };
    send_init_packet_slot(ctx, start_cmd, sizeof(start_cmd));
    if (ctx->state.vid == 0x045E) {
        uint8_t led_cmd[] = { 0x0A, 0x20, ctx->gip_init_seq++, 0x03, 0x00, 0x01, 0x14 };
        send_init_packet_slot(ctx, led_cmd, sizeof(led_cmd));
    } else if (ctx->state.vid == 0x0E6F || ctx->state.vid == 0x10F5) {
        uint8_t pdp_init1[] = { 0x0a, 0x20, ctx->gip_init_seq++, 0x03, 0x00, 0x01, 0x14 };
        send_init_packet_slot(ctx, pdp_init1, sizeof(pdp_init1));
        uint8_t pdp_init2[] = { 0x06, 0x20, ctx->gip_init_seq++, 0x02, 0x01, 0x00 };
        send_init_packet_slot(ctx, pdp_init2, sizeof(pdp_init2));
    }
}

static void init_gip_controller_slot(UsbSlotCtx* ctx) {
    daemon_log(LOG_LEVEL_INFO, "Sending GIP initialization handshake (VID=0x%04X, PID=0x%04X)...",
               ctx->state.vid, ctx->state.pid);

    bool is_powera_moga = (ctx->state.vid == 0x20D6 && ctx->state.pid == 0x4005);

    uint8_t start_cmd[] = { 0x05, 0x20, ctx->gip_init_seq++, 0x01, 0x00 };
    send_init_packet_slot(ctx, start_cmd, sizeof(start_cmd));
    daemon_sys_usleep(10000);

    if (ctx->state.vid == 0x045E && ctx->state.pid == 0x02EA) {
        uint8_t s_init[] = { 0x05, 0x20, ctx->gip_init_seq++, 0x0F, 0x06 };
        send_init_packet_slot(ctx, s_init, sizeof(s_init));
        daemon_sys_usleep(10000);
    }

    if (ctx->state.vid == 0x045E) {
        uint8_t led_cmd[] = { 0x0A, 0x20, ctx->gip_init_seq++, 0x03, 0x00, 0x01, 0x14 };
        send_init_packet_slot(ctx, led_cmd, sizeof(led_cmd));
        daemon_sys_usleep(10000);
    }

    if ((ctx->state.vid == 0x20D6 && !is_powera_moga) || ctx->state.vid == 0x0F0D) {
        uint8_t powera_init[] = { 0x01, 0x20, ctx->gip_init_seq++, 0x09, 0x00, 0x04, 0x20, 0x3a, 0x00, 0x00, 0x00, 0x80, 0x00 };
        send_init_packet_slot(ctx, powera_init, sizeof(powera_init));
        daemon_sys_usleep(10000);

        uint8_t powera_rumble_start[] = {
            0x09, 0x00, ctx->gip_init_seq++, 0x09, 0x00, 0x0F, 0x00, 0x00, 0x1D, 0x1D, 0xFF, 0x00, 0x00
        };
        send_init_packet_slot(ctx, powera_rumble_start, sizeof(powera_rumble_start));
        daemon_sys_usleep(10000);

        uint8_t powera_rumble_stop[] = {
            0x09, 0x00, ctx->gip_init_seq++, 0x09, 0x00, 0x0F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
        };
        send_init_packet_slot(ctx, powera_rumble_stop, sizeof(powera_rumble_stop));
        daemon_sys_usleep(10000);
    } else if (ctx->state.vid == 0x0E6F || ctx->state.vid == 0x10F5) {
        uint8_t pdp_init1[] = { 0x0a, 0x20, ctx->gip_init_seq++, 0x03, 0x00, 0x01, 0x14 };
        send_init_packet_slot(ctx, pdp_init1, sizeof(pdp_init1));
        daemon_sys_usleep(10000);

        uint8_t pdp_init2[] = { 0x06, 0x20, ctx->gip_init_seq++, 0x02, 0x01, 0x00 };
        send_init_packet_slot(ctx, pdp_init2, sizeof(pdp_init2));
        daemon_sys_usleep(10000);
    }

    ctx->xone_ep_out_stalls = 0;
}

static void init_xbox360_controller_slot(UsbSlotCtx* ctx) {
    libusb_device_handle* h = ctx->dev_handle;
    uint8_t interface_num = (uint8_t)ctx->claimed_interface;
    uint8_t ep_out = (uint8_t)ctx->state.endpoint_out;
    int is_wireless = ctx->state.is_wireless ? 1 : 0;

    if (h && p_sceUsbdClearHalt && ctx->state.endpoint_in) {
        p_sceUsbdClearHalt(h, ctx->state.endpoint_in);
        daemon_sys_usleep(5000);
    }

    daemon_log(LOG_LEVEL_INFO, "Sending Xbox 360 clone wake-up handshake (Shanwan/xpad, IF=%d)...", interface_num);
    uint8_t dummy[20];
    memset(dummy, 0, sizeof(dummy));
    if (p_sceUsbdControlTransfer && h) {
        int ret = p_sceUsbdControlTransfer(h, 0xC1, 0x01, 0x0100, interface_num, dummy, sizeof(dummy), 100);
        daemon_log(LOG_LEVEL_INFO, "Xbox 360 clone control handshake sent (ret=0x%08X)", ret);
    }

    if (ep_out && p_sceUsbdInterruptTransfer && h) {
        int transferred = 0;
        int ir = 0;
        if (is_wireless) {
            uint8_t led_pkt[12] = { 0x00, 0x00, 0x08, 0x42, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
            ir = p_sceUsbdInterruptTransfer(h, ep_out, led_pkt, sizeof(led_pkt), &transferred, 100);
        } else {
            uint8_t led_pkt[3] = { 0x01, 0x03, 0x02 };
            ir = p_sceUsbdInterruptTransfer(h, ep_out, led_pkt, sizeof(led_pkt), &transferred, 100);
        }
        daemon_log(LOG_LEVEL_INFO, "Xbox 360 LED 1 command sent (ret=0x%08X, wireless=%d)", ir, is_wireless);
        if (ir != 0 && p_sceUsbdClearHalt) {
            daemon_log(LOG_LEVEL_WARN, "Xbox 360 LED command rejected (0x%08X), executing ClearHalt on ep_out=0x%02X", ir, ep_out);
            p_sceUsbdClearHalt(h, ep_out);
            daemon_sys_usleep(5000);
        }
        if (ir == 0x802400FF || ir == 0x80240009) {
            ctx->x360_ep_out_stalls = 5;
        }
    }
}

static int switch_pro_send_and_wait_slot(UsbSlotCtx* ctx, const uint8_t* tx, int tx_len, uint8_t expected_ack, int timeout_ms) {
    if (!ctx || !ctx->dev_handle || !p_sceUsbdInterruptTransfer || ctx->state.endpoint_out == 0 || ctx->state.endpoint_in == 0) return -1;

    int transferred = 0;
    int r = p_sceUsbdInterruptTransfer(ctx->dev_handle, ctx->state.endpoint_out, (uint8_t*)tx, tx_len, &transferred, 100);
    if (r != 0) {
        daemon_log(LOG_LEVEL_WARN, "Switch Pro send failed (ret=0x%08X)", r);
        return r;
    }

    uint64_t end_time = daemon_sys_time_us() + (uint64_t)timeout_ms * 1000;
    uint8_t rx[64];
    while (daemon_sys_time_us() < end_time) {
        transferred = 0;
        int in_ret = p_sceUsbdInterruptTransfer(ctx->dev_handle, ctx->state.endpoint_in, rx, sizeof(rx), &transferred, 20);
        if (in_ret == 0 && transferred > 0) {
            daemon_log(LOG_LEVEL_INFO, "Switch Pro handshake recv [%d bytes]: rx[0]=0x%02X rx[1]=0x%02X",
                       transferred, rx[0], (transferred > 1 ? rx[1] : 0));
            if (expected_ack == 0) return 0;
            if (rx[0] == 0x81 && (expected_ack == 0xFF || rx[1] == expected_ack)) return 0;
        }
        daemon_sys_usleep(2000);
    }
    return -1;
}

static bool is_official_nintendo_switch_pro(libusb_device_handle* h, const struct libusb_device_descriptor* desc) {
    if (!h || !p_sceUsbdControlTransfer || !desc) return false;
    if (desc->idVendor != SWITCH_PRO_VID ||
        (desc->idProduct != SWITCH_PRO_PID && desc->idProduct != SWITCH_JOYCON_GRIP_PID)) {
        return false;
    }

    int any_string_read = 0;

    if (desc->iManufacturer != 0) {
        uint8_t str_buf[64];
        memset(str_buf, 0, sizeof(str_buf));
        int ret = p_sceUsbdControlTransfer(h, 0x80, 0x06, (0x03 << 8) | desc->iManufacturer, 0x0409, str_buf, sizeof(str_buf), 150);
        if (ret < 0) {
            daemon_sys_usleep(5000);
            ret = p_sceUsbdControlTransfer(h, 0x80, 0x06, (0x03 << 8) | desc->iManufacturer, 0x0000, str_buf, sizeof(str_buf), 150);
        }
        if (ret >= 4 && str_buf[1] == 0x03) {
            any_string_read = 1;
            if (ret >= 18 && str_buf[0] >= 18) {
                static const uint8_t nintendo_sig[16] = {
                    'N', 0x00, 'i', 0x00, 'n', 0x00, 't', 0x00,
                    'e', 0x00, 'n', 0x00, 'd', 0x00, 'o', 0x00
                };
                if (memcmp(&str_buf[2], nintendo_sig, sizeof(nintendo_sig)) == 0) {
                    daemon_log(LOG_LEVEL_INFO, "Device verified as Official Nintendo Switch Pro Controller via USB manufacturer descriptor");
                    return true;
                }
            }
        }
    }

    if (desc->iProduct != 0) {
        uint8_t str_buf[64];
        memset(str_buf, 0, sizeof(str_buf));
        int ret = p_sceUsbdControlTransfer(h, 0x80, 0x06, (0x03 << 8) | desc->iProduct, 0x0409, str_buf, sizeof(str_buf), 150);
        if (ret < 0) {
            daemon_sys_usleep(5000);
            ret = p_sceUsbdControlTransfer(h, 0x80, 0x06, (0x03 << 8) | desc->iProduct, 0x0000, str_buf, sizeof(str_buf), 150);
        }
        if (ret >= 4 && str_buf[1] == 0x03) {
            any_string_read = 1;
            if (ret >= 30 && str_buf[0] >= 30) {
                static const uint8_t pro_ctrl_sig[28] = {
                    'P', 0x00, 'r', 0x00, 'o', 0x00, ' ', 0x00,
                    'C', 0x00, 'o', 0x00, 'n', 0x00, 't', 0x00,
                    'r', 0x00, 'o', 0x00, 'l', 0x00, 'l', 0x00,
                    'e', 0x00, 'r', 0x00
                };
                if (memcmp(&str_buf[2], pro_ctrl_sig, sizeof(pro_ctrl_sig)) == 0) {
                    daemon_log(LOG_LEVEL_INFO, "Device verified as Official Nintendo Pro Controller via USB product descriptor");
                    return true;
                }
            }
        }
    }

    if (!any_string_read && desc->iManufacturer != 0 && desc->iProduct != 0) {
        daemon_log(LOG_LEVEL_INFO, "Switch Pro (0x057E:0x2009) string descriptor read failed — attempting official 0x80 handshake");
        return true;
    }

    if (desc->idVendor == SWITCH_PRO_VID && desc->idProduct == SWITCH_PRO_PID) {
        s_last_switch_clone_seen_us = daemon_sys_time_us();
    }
    daemon_log(LOG_LEVEL_INFO, "Device is a Switch Pro Clone (non-Nintendo descriptor) - passive mode enforced");
    return false;
}

static void init_switch_pro_controller_slot(UsbSlotCtx* ctx, const struct libusb_device_descriptor* desc) {
    daemon_log(LOG_LEVEL_INFO, "Starting Switch Pro / Clone wake-up sequence...");
    ctx->switch_pro_full_mode = false;

    bool is_official = is_official_nintendo_switch_pro(ctx->dev_handle, desc);
    if (!is_official) {
        daemon_log(LOG_LEVEL_INFO, "Switch Pro Clone / Non-Pro controller (VID:0x%04X PID:0x%04X) - passive mode (no OUT commands)",
                   desc->idVendor, desc->idProduct);
        return;
    }

    uint8_t probe_rx[64];
    int probe_len = 0;
    for (int i = 0; i < 3; i++) {
        probe_len = 0;
        int dr = p_sceUsbdInterruptTransfer(ctx->dev_handle, ctx->state.endpoint_in, probe_rx, sizeof(probe_rx), &probe_len, 10);
        if (dr != 0 || probe_len == 0) break;
    }

    if (ctx->state.endpoint_out == 0) {
        daemon_log(LOG_LEVEL_INFO, "Switch Pro / Clone has no OUT endpoint — skipping 0x80 wake-up handshake (passive mode)");
        return;
    }

    ctx->switch_pro_full_mode = true;
    uint8_t cmd_pkt[2];
    uint8_t pkt[64];

    cmd_pkt[0] = 0x80; cmd_pkt[1] = 0x01;
    switch_pro_send_and_wait_slot(ctx, cmd_pkt, sizeof(cmd_pkt), 0x01, 200);
    daemon_sys_usleep(5000);

    cmd_pkt[0] = 0x80; cmd_pkt[1] = 0x02;
    int handshake_r = switch_pro_send_and_wait_slot(ctx, cmd_pkt, sizeof(cmd_pkt), 0x02, 300);
    daemon_log(LOG_LEVEL_INFO, "Switch Pro 0x80 0x02 handshake ret=%d", handshake_r);
    daemon_sys_usleep(5000);

    cmd_pkt[0] = 0x80; cmd_pkt[1] = 0x03;
    switch_pro_send_and_wait_slot(ctx, cmd_pkt, sizeof(cmd_pkt), 0x03, 250);
    daemon_sys_usleep(5000);

    cmd_pkt[0] = 0x80; cmd_pkt[1] = 0x02;
    switch_pro_send_and_wait_slot(ctx, cmd_pkt, sizeof(cmd_pkt), 0x02, 250);
    daemon_sys_usleep(5000);

    cmd_pkt[0] = 0x80; cmd_pkt[1] = 0x04;
    switch_pro_send_and_wait_slot(ctx, cmd_pkt, sizeof(cmd_pkt), 0x04, 250);
    daemon_sys_usleep(5000);

    for (int attempt = 1; attempt <= 3; attempt++) {
        memset(pkt, 0, sizeof(pkt));
        pkt[0] = 0x01; pkt[1] = (uint8_t)attempt;
        pkt[2] = 0x00; pkt[3] = 0x01; pkt[4] = 0x40; pkt[5] = 0x40;
        pkt[6] = 0x00; pkt[7] = 0x01; pkt[8] = 0x40; pkt[9] = 0x40;
        pkt[10] = 0x03; pkt[11] = 0x30;
        int r = switch_pro_send_and_wait_slot(ctx, pkt, sizeof(pkt), 0, 100);
        daemon_log(LOG_LEVEL_INFO, "Switch Pro SetInputMode 0x30 attempt %d ret=%d", attempt, r);
        if (r == 0) break;
        daemon_sys_usleep(10000);
    }

    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0x01; pkt[1] = 0x04;
    pkt[2] = 0x00; pkt[3] = 0x01; pkt[4] = 0x40; pkt[5] = 0x40;
    pkt[6] = 0x00; pkt[7] = 0x01; pkt[8] = 0x40; pkt[9] = 0x40;
    pkt[10] = 0x40; pkt[11] = 0x01;
    switch_pro_send_and_wait_slot(ctx, pkt, sizeof(pkt), 0, 50);

    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0x01; pkt[1] = 0x05;
    pkt[2] = 0x00; pkt[3] = 0x01; pkt[4] = 0x40; pkt[5] = 0x40;
    pkt[6] = 0x00; pkt[7] = 0x01; pkt[8] = 0x40; pkt[9] = 0x40;
    pkt[10] = 0x48; pkt[11] = 0x01;
    switch_pro_send_and_wait_slot(ctx, pkt, sizeof(pkt), 0, 50);

    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0x01; pkt[1] = 0x06;
    pkt[2] = 0x00; pkt[3] = 0x01; pkt[4] = 0x40; pkt[5] = 0x40;
    pkt[6] = 0x00; pkt[7] = 0x01; pkt[8] = 0x40; pkt[9] = 0x40;
    pkt[10] = 0x30; pkt[11] = 0x01;
    switch_pro_send_and_wait_slot(ctx, pkt, sizeof(pkt), 0, 50);

    daemon_log(LOG_LEVEL_INFO, "Switch Pro initialization sequence completed");
}

static void usb_blend_rgb(const uint8_t a[3], const uint8_t b[3], uint32_t weight_b_255, uint8_t out[3]) {
    uint32_t wb = (weight_b_255 > 255U) ? 255U : weight_b_255;
    uint32_t wa = 255U - wb;
    out[0] = (uint8_t)(((uint32_t)a[0] * wa + (uint32_t)b[0] * wb) / 255U);
    out[1] = (uint8_t)(((uint32_t)a[1] * wa + (uint32_t)b[1] * wb) / 255U);
    out[2] = (uint8_t)(((uint32_t)a[2] * wa + (uint32_t)b[2] * wb) / 255U);
}

static void usb_rainbow_rgb(uint64_t now_us, uint64_t phase_offset_us, uint64_t period_us, uint8_t out_rgb[3]) {
    if (period_us == 0) period_us = 6000000ULL;
    uint32_t step = (uint32_t)((((now_us + phase_offset_us) % period_us) * 1536ULL) / period_us);
    uint8_t sector = (uint8_t)((step >> 8) % 6U);
    uint8_t frac = (uint8_t)(step & 0xFFU);
    switch (sector) {
        case 0: out_rgb[0] = 255;          out_rgb[1] = frac;         out_rgb[2] = 0;           break;
        case 1: out_rgb[0] = 255U - frac;  out_rgb[1] = 255;          out_rgb[2] = 0;           break;
        case 2: out_rgb[0] = 0;            out_rgb[1] = 255;          out_rgb[2] = frac;        break;
        case 3: out_rgb[0] = 0;            out_rgb[1] = 255U - frac;  out_rgb[2] = 255;         break;
        case 4: out_rgb[0] = frac;         out_rgb[1] = 0;            out_rgb[2] = 255;         break;
        default:out_rgb[0] = 255;          out_rgb[1] = 0;            out_rgb[2] = 255U - frac; break;
    }
}

static void usb_rotate_rgb_hue(uint8_t rgb[3], int deg) {
    deg = ((deg % 360) + 360) % 360;
    if (deg == 0) return;
    int r = rgb[0], g = rgb[1], b = rgb[2];
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    int mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    int diff = mx - mn;
    if (diff == 0) {
        rgb[0] = 255; rgb[1] = 60; rgb[2] = 30;
        return;
    }
    int h = 0;
    if (mx == r)      h = (60 * (g - b)) / diff + (g < b ? 360 : 0);
    else if (mx == g) h = (60 * (b - r)) / diff + 120;
    else              h = (60 * (r - g)) / diff + 240;
    h = ((h + deg) % 360 + 360) % 360;
    int sector = h / 60;
    int rem = h % 60;
    int up = mn + (diff * rem) / 60;
    int dn = mx - (diff * rem) / 60;
    switch (sector) {
        case 0: rgb[0] = (uint8_t)mx; rgb[1] = (uint8_t)up; rgb[2] = (uint8_t)mn; break;
        case 1: rgb[0] = (uint8_t)dn; rgb[1] = (uint8_t)mx; rgb[2] = (uint8_t)mn; break;
        case 2: rgb[0] = (uint8_t)mn; rgb[1] = (uint8_t)mx; rgb[2] = (uint8_t)up; break;
        case 3: rgb[0] = (uint8_t)mn; rgb[1] = (uint8_t)dn; rgb[2] = (uint8_t)mx; break;
        case 4: rgb[0] = (uint8_t)up; rgb[1] = (uint8_t)mn; rgb[2] = (uint8_t)mx; break;
        default:rgb[0] = (uint8_t)mx; rgb[1] = (uint8_t)mn; rgb[2] = (uint8_t)dn; break;
    }
}

static void dualsense_usb_resolve_color(UsbSlotCtx* ctx, uint64_t now_us, const uint8_t game_color[3], uint8_t out_rgb[3]) {
    int p_idx = bt_driver_connected_count();
    int ds_idx = bt_driver_connected_count();
    for (int i = 0; i < USB_MAX_SLOTS; i++) {
        if (&s_usb_slots[i] == ctx) break;
        if (s_usb_slots[i].state.connected && s_usb_slots[i].state.type != CONTROLLER_NONE) {
            p_idx += (s_usb_slots[i].state.type == CONTROLLER_BUZZ) ? BUZZ_MAX_CONTROLLERS : 1;
            if (s_usb_slots[i].state.type == CONTROLLER_DUALSENSE) ds_idx++;
        }
    }
    if (ctx->vpad_slot >= 0 && !vpad_slot_is_copilot(ctx->vpad_slot) && vpad_slot_is_user_confirmed(ctx->vpad_slot)) {
        int pslot = vpad_get_assigned_slot_num(ctx->vpad_slot);
        if (pslot >= 1 && pslot <= 4) p_idx = pslot - 1;
    }
    if (p_idx < 0) p_idx = 0;

    int lb_mode = g_daemon_config.dualsense_lightbar_mode;
    int distinct = g_daemon_config.dualsense_per_controller_color;
    int cr = g_daemon_config.dualsense_custom_r;
    int cg = g_daemon_config.dualsense_custom_g;
    int cb = g_daemon_config.dualsense_custom_b;
    uint8_t primary[3] = {
        (uint8_t)(cr < 0 ? 0 : (cr > 255 ? 255 : cr)),
        (uint8_t)(cg < 0 ? 0 : (cg > 255 ? 255 : cg)),
        (uint8_t)(cb < 0 ? 0 : (cb > 255 ? 255 : cb))
    };

    if (distinct && ds_idx > 0 && lb_mode != 0) {
        usb_rotate_rgb_hue(primary, (ds_idx * 130) % 360);
    }

    int sec_idx = g_daemon_config.dualsense_secondary_color;
    if (sec_idx < 0 || sec_idx > 9) sec_idx = 7;
    uint8_t secondary[3] = {
        s_usb_color_presets[sec_idx][0],
        s_usb_color_presets[sec_idx][1],
        s_usb_color_presets[sec_idx][2]
    };

    int spd = g_daemon_config.dualsense_fx_speed;
    if (spd < 1) spd = 1;
    if (spd > 10) spd = 10;
    uint64_t period_us = (uint64_t)(15400000ULL - (uint64_t)spd * 1400000ULL);

    if (lb_mode == 1) {
        out_rgb[0] = primary[0]; out_rgb[1] = primary[1]; out_rgb[2] = primary[2];
    } else if (lb_mode == 2) {
        uint64_t phase = distinct ? ((period_us / 4ULL) * (uint64_t)(p_idx % 4)) : 0ULL;
        usb_rainbow_rgb(now_us, phase, period_us, out_rgb);
    } else if (lb_mode == 3) {
        uint64_t b_period = period_us / 2ULL;
        if (b_period < 600000ULL) b_period = 600000ULL;
        uint32_t t = (uint32_t)(((now_us % b_period) * 510ULL) / b_period);
        uint32_t tri = (t <= 255U) ? t : (510U - t);
        uint32_t gain = 46U + ((tri * 209U) / 255U);
        out_rgb[0] = (uint8_t)(((uint32_t)primary[0] * gain) / 255U);
        out_rgb[1] = (uint8_t)(((uint32_t)primary[1] * gain) / 255U);
        out_rgb[2] = (uint8_t)(((uint32_t)primary[2] * gain) / 255U);
    } else if (lb_mode == 4) {
        uint64_t m_period = period_us / 2ULL;
        if (m_period < 700000ULL) m_period = 700000ULL;
        uint32_t t = (uint32_t)(((now_us % m_period) * 510ULL) / m_period);
        uint32_t w = (t <= 255U) ? t : (510U - t);
        usb_blend_rgb(primary, secondary, w, out_rgb);
    } else if (lb_mode == 5) {
        if (ctx->ds_battery_status == 1) {
            uint32_t t = (uint32_t)(((now_us % 2000000ULL) * 510ULL) / 2000000ULL);
            uint32_t tri = (t <= 255U) ? t : (510U - t);
            uint8_t c_dim[3] = { 0, 80, 90 };
            uint8_t c_hi[3]  = { 0, 255, 160 };
            usb_blend_rgb(c_dim, c_hi, tri, out_rgb);
        } else if (ctx->ds_battery_pct > 60) {
            out_rgb[0] = 0; out_rgb[1] = 255; out_rgb[2] = 40;
        } else if (ctx->ds_battery_pct >= 25) {
            out_rgb[0] = 255; out_rgb[1] = 190; out_rgb[2] = 0;
        } else {
            out_rgb[0] = 255; out_rgb[1] = 0; out_rgb[2] = 0;
        }
    } else if (lb_mode == 6) {
        uint8_t pull = (ctx->last_l2 > ctx->last_r2) ? ctx->last_l2 : ctx->last_r2;
        usb_blend_rgb(primary, secondary, pull, out_rgb);
    } else if (lb_mode == 7) {
        uint64_t step_us = (uint64_t)(280000ULL - (uint64_t)spd * 22000ULL);
        if (step_us < 50000ULL) step_us = 50000ULL;
        uint32_t phase = (uint32_t)(((now_us / step_us) + (uint64_t)p_idx) & 3U);
        if (phase == 0 || phase == 1) {
            out_rgb[0] = (phase == 0) ? 255 : 40; out_rgb[1] = 0; out_rgb[2] = (phase == 1) ? 40 : 0;
        } else {
            out_rgb[0] = 0; out_rgb[1] = 30; out_rgb[2] = (phase == 2) ? 255 : 40;
        }
    } else if (lb_mode == 8) {
        out_rgb[0] = 0; out_rgb[1] = 0; out_rgb[2] = 0;
        return;
    } else {
        const uint8_t *gc = (game_color && (game_color[0] || game_color[1] || game_color[2])) ? game_color : ctx->last_color;
        bool has_gc = (gc && (gc[0] || gc[1] || gc[2]));
        if (distinct && p_idx > 0) {
            bool generic_blue = (!has_gc) || (gc[0] < 24 && gc[1] < 48 && gc[2] >= 20);
            if (generic_blue) {
                int intensity = 255;
                if (has_gc) {
                    intensity = gc[0];
                    if (gc[1] > intensity) intensity = gc[1];
                    if (gc[2] > intensity) intensity = gc[2];
                }
                const uint8_t *pal = s_usb_player_palette[p_idx % 12];
                out_rgb[0] = (uint8_t)(((int)pal[0] * intensity) / 255);
                out_rgb[1] = (uint8_t)(((int)pal[1] * intensity) / 255);
                out_rgb[2] = (uint8_t)(((int)pal[2] * intensity) / 255);
            } else {
                out_rgb[0] = gc[0]; out_rgb[1] = gc[1]; out_rgb[2] = gc[2];
            }
        } else if (has_gc) {
            out_rgb[0] = gc[0]; out_rgb[1] = gc[1]; out_rgb[2] = gc[2];
        } else {
            const uint8_t *pal = s_usb_player_palette[p_idx % 12];
            out_rgb[0] = pal[0]; out_rgb[1] = pal[1]; out_rgb[2] = pal[2];
        }
    }

    int br_pct = g_daemon_config.dualsense_lightbar_brightness;
    if (br_pct < 5) br_pct = 5;
    if (br_pct > 100) br_pct = 100;
    if (br_pct < 100) {
        for (int c = 0; c < 3; ++c) {
            if (out_rgb[c] > 0) {
                int scaled = ((int)out_rgb[c] * br_pct + 50) / 100;
                out_rgb[c] = (uint8_t)(scaled < 1 ? 1 : scaled);
            }
        }
    }
}

static void dualsense_usb_send_output(UsbSlotCtx* ctx, uint8_t large, uint8_t small, const uint8_t color[3]) {
    if (!ctx || !ctx->dev_handle || !ctx->state.connected) return;
    if (ctx->ds_ep_out_stalls >= 5) return;

    uint64_t now_us = daemon_sys_time_us();
    ctx->last_ds_output_us = now_us;
    ctx->last_large = large;
    ctx->last_small = small;
    if (color && (color[0] || color[1] || color[2])) {
        ctx->last_color[0] = color[0];
        ctx->last_color[1] = color[1];
        ctx->last_color[2] = color[2];
    }

    uint8_t out[48];
    memset(out, 0, sizeof(out));
    out[0] = 0x02; // DualSense USB Output Report ID

    if (!ctx->ds_usb_init_out) {
        // Exit USB fade animation cleanly
        out[39] = 0x02;
        out[42] = 0x02;
    } else {
        out[1] = 0x03 | 0x0C; // Motors + Trigger effects
        out[2] = 0x14;        // Player LEDs (0x10) | Lightbar (0x04)
        out[3] = small;
        out[4] = large;

        int trig = g_daemon_config.dualsense_trigger_mode;
        int target = g_daemon_config.dualsense_trigger_target;
        uint8_t eff[4] = { 0x05, 0x00, 0x00, 0x00 };
        if (trig == 1)      { eff[0] = 0x02; eff[1] = 0x20; eff[2] = 0x50; eff[3] = 0xFF; }
        else if (trig == 2) { eff[0] = 0x01; eff[1] = 0x00; eff[2] = 0x64; eff[3] = 0x00; }
        else if (trig == 3) { eff[0] = 0x06; eff[1] = 0x0C; eff[2] = 0xC8; eff[3] = 0x00; }
        else if (trig == 4) { eff[0] = 0x01; eff[1] = 0xA0; eff[2] = 0xFF; eff[3] = 0x00; }

        if (trig > 0 && (target == 0 || target == 1)) {
            out[11] = eff[0]; out[12] = eff[1]; out[13] = eff[2]; out[14] = eff[3];
        } else {
            out[11] = 0x05;
        }
        if (trig > 0 && (target == 0 || target == 2)) {
            out[22] = eff[0]; out[23] = eff[1]; out[24] = eff[2]; out[25] = eff[3];
        } else {
            out[22] = 0x05;
        }

        int br_pct = g_daemon_config.dualsense_lightbar_brightness;
        int br = g_daemon_config.dualsense_brightness;
        if (br_pct < 38) br = 2;
        else if (br_pct < 73 && br == 0) br = 1;
        if (br < 0 || br > 2) br = 0;
        out[39] = 0x01;
        out[43] = (uint8_t)br;

        int p_led = g_daemon_config.dualsense_player_leds;
        if (p_led == 1) {
            out[44] = 0x1F;
        } else if (p_led == 2) {
            out[44] = 0x00;
        } else {
            int pslot = (ctx->vpad_slot >= 0) ? vpad_get_assigned_slot_num(ctx->vpad_slot) : 1;
            if (pslot == 2)      out[44] = 0x0A;
            else if (pslot == 3) out[44] = 0x15;
            else if (pslot == 4) out[44] = 0x1B;
            else                 out[44] = 0x04;
        }

        dualsense_usb_resolve_color(ctx, now_us, color, &out[45]);
    }

    int transferred = 0;
    int sent = 0;
    if (ctx->state.endpoint_out != 0 && p_sceUsbdInterruptTransfer) {
        int ret = p_sceUsbdInterruptTransfer(ctx->dev_handle, (uint8_t)ctx->state.endpoint_out, out, sizeof(out), &transferred, 15);
        if (ret == 0) {
            sent = 1;
            ctx->ds_ep_out_stalls = 0;
            ctx->ds_usb_init_out = true;
        } else if (ret == 0x802400FF || ret == 0x80240009) {
            ctx->ds_ep_out_stalls++;
            if (p_sceUsbdClearHalt) p_sceUsbdClearHalt(ctx->dev_handle, (uint8_t)ctx->state.endpoint_out);
        }
    }
    if (!sent && p_sceUsbdControlTransfer) {
        int cret = p_sceUsbdControlTransfer(ctx->dev_handle, 0x21, 0x09, 0x0202, (uint16_t)ctx->claimed_interface, out, sizeof(out), 15);
        if (cret >= 0) {
            ctx->ds_usb_init_out = true;
        }
    }
}

static const char* controller_type_to_str(ControllerType type) {
    switch (type) {
        case CONTROLLER_XBOX360:    return "Xbox 360";
        case CONTROLLER_XBOXONE:    return "Xbox One/Series";
        case CONTROLLER_SWITCH:     return "Switch";
        case CONTROLLER_SWITCH_PRO: return "Switch Pro";
        case CONTROLLER_DS3:        return "DualShock 3";
        case CONTROLLER_DUALSENSE:  return "DualSense (USB)";
        case CONTROLLER_STADIA:     return "Google Stadia";
        case CONTROLLER_GENERIC_HID:return "Generic HID Gamepad";
        case CONTROLLER_DS4:        return "DualShock 4";
        case CONTROLLER_BUZZ:       return "Sony Buzz! Controllers";
        default:                    return "Unknown";
    }
}

static const char* controller_friendly_name(ControllerType type, uint16_t vid, uint16_t pid) {
    if (type == CONTROLLER_BUZZ) {
        return (pid == SONY_BUZZ_PID_WIRED) ? "Sony Buzz! Wired (4x)" : "Sony Buzz! Wireless (4x)";
    }
    if (type == CONTROLLER_DUALSENSE) {
        return (pid == SONY_DUALSENSE_EDGE_PID) ? "DualSense Edge (USB)" : "DualSense (USB)";
    }
    if (type == CONTROLLER_GENERIC_HID) {
        if (vid == 0x046D && pid == 0xC218) return "Logitech RumblePad 2";
        if (vid == 0x046D && pid == 0xC216) return "Logitech Dual Action";
        if (vid == 0x046D && (pid == 0xC219 || pid == 0xC21D)) return "Logitech F310/F710 DirectInput";
        if (vid == 0x2563) return "ShanWan Gamepad";
        if (vid == 0x20BC) return "Betop Gamepad";
        if (vid == 0x145F && pid == 0x02CD) return "Trust GXT 540 Yula";
        if (vid == 0x145F && pid == 0x02E3) return "Trust GXT 542 Muta";
        return "Generic HID Gamepad";
    }
    return controller_type_to_str(type);
}

// Which notification picture a controller gets (daemon_notify_icon).
static const char* controller_icon_kind(ControllerType type) {
    switch (type) {
        case CONTROLLER_BUZZ:       return "buzz";
        case CONTROLLER_DUALSENSE:  return "ps5";
        case CONTROLLER_DS4:
        case CONTROLLER_DS3:        return "ps4";
        case CONTROLLER_XBOX360:
        case CONTROLLER_XBOXONE:    return "xbox";
        case CONTROLLER_SWITCH:
        case CONTROLLER_SWITCH_PRO: return "switch";
        default:                    return NULL;
    }
}

static const char* controller_type_to_id(ControllerType type) {
    switch (type) {
        case CONTROLLER_XBOX360:    return "xbox360";
        case CONTROLLER_XBOXONE:    return "xboxone";
        case CONTROLLER_SWITCH:     return "switch";
        case CONTROLLER_SWITCH_PRO: return "switch_pro";
        case CONTROLLER_DS3:        return "ds3";
        case CONTROLLER_DUALSENSE:  return "dualsense";
        case CONTROLLER_STADIA:     return "stadia";
        case CONTROLLER_GENERIC_HID:return "generic_hid";
        case CONTROLLER_DS4:        return "ds4";
        case CONTROLLER_BUZZ:       return "buzz";
        default:                    return "none";
    }
}

int usb_driver_get_dualsense_entries(UsbDualSenseEntry* out, int max_entries) {
    if (!out || max_entries <= 0) return 0;
    int written = 0;
    for (int i = 0; i < USB_MAX_SLOTS && written < max_entries; i++) {
        UsbSlotCtx* ctx = &s_usb_slots[i];
        if (!ctx->state.connected || ctx->state.type != CONTROLLER_DUALSENSE) continue;
        UsbDualSenseEntry* e = &out[written++];
        memset(e, 0, sizeof(*e));
        e->player_slot = (ctx->vpad_slot >= 0) ? vpad_get_assigned_slot_num(ctx->vpad_slot) : (written);
        const char* un = (ctx->vpad_slot >= 0) ? vpad_get_assigned_user_slot(ctx->vpad_slot) : "Selecting Profile...";
        snprintf(e->user_name, sizeof(e->user_name), "%s", un ? un : "Selecting Profile...");
        e->user_confirmed = (ctx->vpad_slot >= 0 && vpad_slot_is_user_confirmed(ctx->vpad_slot));
        e->is_copilot = (ctx->vpad_slot >= 0 && vpad_slot_is_copilot(ctx->vpad_slot));
        e->mac = ctx->has_bt_mac ? ctx->bt_mac : ctx->device_key;
        e->battery_pct = ctx->ds_battery_pct;
        e->battery_charging = (ctx->ds_battery_status == 1);
        e->extended_mode = true;
    }
    return written;
}

int usb_driver_get_device_entries(UsbDeviceEntry* out, int max_entries) {
    if (!out || max_entries <= 0) return 0;
    int written = 0;
    for (int i = 0; i < USB_MAX_SLOTS && written < max_entries; i++) {
        UsbSlotCtx* ctx = &s_usb_slots[i];
        if (!ctx->state.connected || ctx->state.type == CONTROLLER_NONE || ctx->state.type == CONTROLLER_DUALSENSE) continue;
        if (ctx->state.type == CONTROLLER_BUZZ) {
            for (int b = 0; b < BUZZ_MAX_CONTROLLERS && written < max_entries; b++) {
                UsbDeviceEntry* e = &out[written++];
                memset(e, 0, sizeof(*e));
                snprintf(e->kind, sizeof(e->kind), "buzz");
                snprintf(e->name, sizeof(e->name), "Sony Buzz! Buzzer %d", b + 1);
                snprintf(e->conn, sizeof(e->conn), "USB Hub");
                e->vid = ctx->state.vid;
                e->pid = ctx->state.pid;
                if (ctx->buzz_vpad_slots[b] >= 0) {
                    e->player_slot = vpad_get_assigned_slot_num(ctx->buzz_vpad_slots[b]);
                    e->user_confirmed = vpad_slot_is_user_confirmed(ctx->buzz_vpad_slots[b]);
                    e->is_copilot = vpad_slot_is_copilot(ctx->buzz_vpad_slots[b]);
                    const char* bu = vpad_get_assigned_user_slot(ctx->buzz_vpad_slots[b]);
                    snprintf(e->user_name, sizeof(e->user_name), "%s", bu ? bu : "Selecting Profile...");
                } else {
                    e->player_slot = b + 1;
                    snprintf(e->user_name, sizeof(e->user_name), "Initializing...");
                }
                e->mac = buzz_slot_device_key_ex(ctx->state.vid, ctx->state.pid, ctx->bus_num, ctx->dev_addr, b);
            }
        } else {
            UsbDeviceEntry* e = &out[written++];
            memset(e, 0, sizeof(*e));
            snprintf(e->kind, sizeof(e->kind), "%s", controller_type_to_id(ctx->state.type));
            snprintf(e->name, sizeof(e->name), "%s", controller_friendly_name(ctx->state.type, ctx->state.vid, ctx->state.pid));
            snprintf(e->conn, sizeof(e->conn), "USB");
            e->vid = ctx->state.vid;
            e->pid = ctx->state.pid;
            e->player_slot = (ctx->vpad_slot >= 0) ? vpad_get_assigned_slot_num(ctx->vpad_slot) : 1;
            e->user_confirmed = (ctx->vpad_slot >= 0 && vpad_slot_is_user_confirmed(ctx->vpad_slot));
            e->is_copilot = (ctx->vpad_slot >= 0 && vpad_slot_is_copilot(ctx->vpad_slot));
            const char* un = (ctx->vpad_slot >= 0) ? vpad_get_assigned_user_slot(ctx->vpad_slot) : "Selecting Profile...";
            snprintf(e->user_name, sizeof(e->user_name), "%s", un ? un : "Selecting Profile...");
            e->mac = ctx->device_key;
        }
    }
    return written;
}

void usb_driver_get_summary(UsbStatusSummary* out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->type_id = "none";
    out->name = "None";
    out->user_name = "None";

    UsbSlotCtx* primary = NULL;
    for (int i = 0; i < USB_MAX_SLOTS; i++) {
        UsbSlotCtx* ctx = &s_usb_slots[i];
        if (!ctx->state.connected || ctx->state.type == CONTROLLER_NONE) continue;
        if (!primary) primary = ctx;

        switch (ctx->state.type) {
            case CONTROLLER_XBOX360:
            case CONTROLLER_XBOXONE:    out->xbox_count++; break;
            case CONTROLLER_SWITCH:
            case CONTROLLER_SWITCH_PRO: out->switch_count++; break;
            case CONTROLLER_DUALSENSE:  out->ps5_usb_count++; break;
            case CONTROLLER_DS4:        out->ps4_usb_count++; break;
            case CONTROLLER_DS3:        out->ps3_count++; break;
            case CONTROLLER_BUZZ:
                if (out->buzz_count == 0) {
                    for (int b = 0; b < BUZZ_MAX_CONTROLLERS; b++) {
                        out->buzz_masks[b] = ctx->buzz_last_masks[b];
                        if (ctx->buzz_vpad_slots[b] >= 0) {
                            out->buzz_slots[b] = vpad_get_assigned_slot_num(ctx->buzz_vpad_slots[b]);
                            out->buzz_confirmed[b] = vpad_slot_is_user_confirmed(ctx->buzz_vpad_slots[b]);
                            const char* bu = vpad_get_assigned_user_slot(ctx->buzz_vpad_slots[b]);
                            snprintf(out->buzz_users[b], sizeof(out->buzz_users[b]), "%s", bu ? bu : "Selecting Profile...");
                        } else {
                            out->buzz_slots[b] = b + 1;
                            out->buzz_confirmed[b] = false;
                            snprintf(out->buzz_users[b], sizeof(out->buzz_users[b]), "Initializing...");
                        }
                    }
                }
                out->buzz_count += BUZZ_MAX_CONTROLLERS;
                break;
            case CONTROLLER_STADIA:
            case CONTROLLER_GENERIC_HID:
                out->hid_count++;
                break;
            default:
                break;
        }
    }

    if (!primary) return;

    out->connected = true;
    out->type = primary->state.type;
    out->vid = primary->state.vid;
    out->pid = primary->state.pid;
    out->type_id = controller_type_to_id(primary->state.type);
    out->name = controller_friendly_name(primary->state.type, primary->state.vid, primary->state.pid);
    if (primary->state.type == CONTROLLER_BUZZ) {
        out->nbuttons = 5;
        out->player_slot = (primary->buzz_vpad_slots[0] >= 0) ? vpad_get_assigned_slot_num(primary->buzz_vpad_slots[0]) : 1;
        out->user_name = (primary->buzz_vpad_slots[0] >= 0) ? vpad_get_assigned_user_slot(primary->buzz_vpad_slots[0]) : "Selecting Profile...";
    } else {
        out->nbuttons = (primary->state.type == CONTROLLER_GENERIC_HID) ? generic_hid_get_nbuttons() : 16;
        out->player_slot = (primary->vpad_slot >= 0) ? vpad_get_assigned_slot_num(primary->vpad_slot) : 1;
        out->user_name = (primary->vpad_slot >= 0) ? vpad_get_assigned_user_slot(primary->vpad_slot) : "Selecting Profile...";
    }
}

static int usb_get_string_ascii(libusb_device_handle* h, uint8_t idx, char* buf, size_t max_len) {
    if (!h || idx == 0 || !buf || max_len == 0 || !p_sceUsbdControlTransfer) return -1;
    uint8_t desc[256];
    memset(desc, 0, sizeof(desc));
    int ret = p_sceUsbdControlTransfer(h, 0x80, 0x06, (0x03 << 8) | idx, 0x0409, desc, sizeof(desc), 100);
    if (ret < 0) {
        ret = p_sceUsbdControlTransfer(h, 0x80, 0x06, (0x03 << 8) | idx, 0x0000, desc, sizeof(desc), 100);
    }
    if (ret >= 2 && desc[1] == 0x03) {
        int len = desc[0];
        if (len > ret) len = ret;
        size_t out_idx = 0;
        for (int i = 2; i < len && out_idx < max_len - 1; i += 2) {
            buf[out_idx++] = (char)desc[i];
        }
        buf[out_idx] = '\0';
        return (int)out_idx;
    }
    return -1;
}

static bool str_contains_nocase(const char* haystack, const char* needle) {
    if (!haystack || !needle || !*needle) return false;
    for (int i = 0; haystack[i]; i++) {
        int j = 0;
        while (needle[j] && haystack[i + j]) {
            char c1 = haystack[i + j];
            char c2 = needle[j];
            if (c1 >= 'a' && c1 <= 'z') c1 -= 32;
            if (c2 >= 'a' && c2 <= 'z') c2 -= 32;
            if (c1 != c2) break;
            j++;
        }
        if (!needle[j]) return true;
    }
    return false;
}

int usbd_is_sony_device(libusb_device* dev, const struct libusb_device_descriptor* desc) {
    if (!dev || !desc || desc->idVendor != SONY_VID) return 0;

    uint64_t now_us = daemon_sys_time_us();

    if (desc->idProduct == SONY_DS4_V1_PID) {
        if (s_force_claim_cycling_ds4 ||
            (s_last_switch_clone_seen_us != 0 && (now_us - s_last_switch_clone_seen_us) < 25000000ULL)) {
            s_force_claim_cycling_ds4 = true;
            daemon_log(LOG_LEVEL_INFO, "Device 0x%04X:0x%04X detected as multi-mode Switch/DS4 clone — claiming as CONTROLLER_DS4",
                       desc->idVendor, desc->idProduct);
            return 0;
        }
    }

    if (desc->idProduct == SONY_DS4_V1_PID || desc->idProduct == SONY_DS4_V2_PID) {
        struct libusb_config_descriptor* cfg = NULL;
        if (usbd_get_active_config_descriptor(dev, &cfg) == 0 && cfg != NULL) {
            bool has_usb_audio = false;
            for (uint8_t i = 0; i < cfg->bNumInterfaces; i++) {
                const struct libusb_interface* iface = &cfg->interface[i];
                for (int j = 0; j < iface->num_altsetting; j++) {
                    if (iface->altsetting[j].bInterfaceClass == 0x01) {
                        has_usb_audio = true;
                        break;
                    }
                }
                if (has_usb_audio) break;
            }
            uint8_t num_ifaces = cfg->bNumInterfaces;
            usbd_free_config_descriptor(cfg);

            if (!has_usb_audio) {
                daemon_log(LOG_LEVEL_INFO, "Device 0x%04X:0x%04X has %u interface(s) and no USB Audio class — claiming third-party DS4 clone",
                           desc->idVendor, desc->idProduct, (unsigned)num_ifaces);
                s_cached_sony_vid = desc->idVendor;
                s_cached_sony_pid = desc->idProduct;
                s_cached_sony_result = 0;
                return 0;
            }
        }
    }

    int same_vid_pid_count = 0;
    for (int i = 0; i < s_last_bus_device_count && i < USB_MAX_SNAPSHOT_DEVICES; i++) {
        if (s_last_bus_devices[i].vid == desc->idVendor && s_last_bus_devices[i].pid == desc->idProduct) {
            same_vid_pid_count++;
        }
    }
    if (same_vid_pid_count <= 1 && s_cached_sony_result >= 0 &&
        s_cached_sony_vid == desc->idVendor && s_cached_sony_pid == desc->idProduct) {
        return s_cached_sony_result;
    }

    libusb_device_handle* h = NULL;
    if (p_sceUsbdOpen && p_sceUsbdOpen(dev, &h) == 0 && h != NULL) {
        char mfg[128] = {0};
        int r = (desc->iManufacturer != 0) ? usb_get_string_ascii(h, desc->iManufacturer, mfg, sizeof(mfg)) : -1;
        if (p_sceUsbdClose) p_sceUsbdClose(h);

        if (r >= 4) {
            daemon_log(LOG_LEVEL_INFO, "Device 0x%04X:0x%04X iManufacturer='%s'", desc->idVendor, desc->idProduct, mfg);
            if (desc->idProduct == SONY_DS4_V1_PID && str_contains_nocase(mfg, "Interactive")) {
                daemon_log(LOG_LEVEL_INFO, "Device 0x%04X:0x%04X has 'Interactive' on v1 PID 0x05C4 — third-party DS4 controller",
                           desc->idVendor, desc->idProduct);
                s_cached_sony_vid = desc->idVendor;
                s_cached_sony_pid = desc->idProduct;
                s_cached_sony_result = 0;
                return 0;
            }
            if (str_contains_nocase(mfg, "SONY")) {
                s_cached_sony_vid = desc->idVendor;
                s_cached_sony_pid = desc->idProduct;
                s_cached_sony_result = 1;
                return 1;
            }
            s_cached_sony_vid = desc->idVendor;
            s_cached_sony_pid = desc->idProduct;
            s_cached_sony_result = 0;
            return 0;
        }
        if (desc->idProduct == SONY_DS4_V1_PID &&
            s_last_switch_clone_seen_us != 0 && (now_us - s_last_switch_clone_seen_us) < 25000000ULL) {
            daemon_log(LOG_LEVEL_INFO, "Device 0x054C:0x05C4 string read failed after Switch clone cycle — claiming as third-party DS4");
            s_force_claim_cycling_ds4 = true;
            return 0;
        }
    }
    return 1;
}

static bool probe_microsoft_os_descriptor(libusb_device_handle* h) {
    if (!p_sceUsbdControlTransfer || !h) return false;

    uint8_t ms_desc[18];
    memset(ms_desc, 0, sizeof(ms_desc));

    int ret = p_sceUsbdControlTransfer(h, 0x80, 0x06, 0x03EE, 0x0000, ms_desc, sizeof(ms_desc), 100);
    if (ret < 0) {
        ret = p_sceUsbdControlTransfer(h, 0x80, 0x06, 0x03EE, 0x0409, ms_desc, sizeof(ms_desc), 100);
    }

    if (ret >= 14 && ms_desc[0] >= 14 && ms_desc[1] == 0x03) {
        static const uint8_t msft100_sig[14] = {
            'M', 0x00, 'S', 0x00, 'F', 0x00, 'T', 0x00,
            '1', 0x00, '0', 0x00, '0', 0x00
        };
        if (memcmp(&ms_desc[2], msft100_sig, 14) == 0) {
            uint8_t vendor_code = (ret >= 17) ? ms_desc[16] : 0;
            daemon_log(LOG_LEVEL_INFO, "Device acknowledged Microsoft OS Descriptor (MSFT100, vendor_code=0x%02X)", vendor_code);
            if (vendor_code != 0) {
                uint8_t compat_id[40];
                memset(compat_id, 0, sizeof(compat_id));
                int vc_ret = p_sceUsbdControlTransfer(h, 0xC0, vendor_code, 0x0000, 0x0004, compat_id, sizeof(compat_id), 100);
                daemon_log(LOG_LEVEL_INFO, "Microsoft Extended Compat ID query (code=0x%02X) returned %d", vendor_code, vc_ret);
            }
            return true;
        }
    }
    return false;
}

static void get_usb_bus_addr(libusb_device* dev, int fallback_idx, uint8_t* out_bus, uint8_t* out_addr) {
    uint8_t bus = p_sceUsbdGetBusNumber ? p_sceUsbdGetBusNumber(dev) : 0;
    uint8_t addr = p_sceUsbdGetDeviceAddress ? p_sceUsbdGetDeviceAddress(dev) : (uint8_t)(fallback_idx + 1);
    if (addr == 0) addr = (uint8_t)(fallback_idx + 1);
    if (out_bus) *out_bus = bus;
    if (out_addr) *out_addr = addr;
}

static bool is_usb_device_already_claimed(uint8_t bus, uint8_t addr) {
    for (int s = 0; s < USB_MAX_SLOTS; s++) {
        if (!s_usb_slots[s].state.connected) continue;
        if (s_usb_slots[s].bus_num == bus && s_usb_slots[s].dev_addr == addr) {
            return true;
        }
    }
    return false;
}

static UsbSlotCtx* find_free_usb_slot(int* out_slot_idx) {
    for (int s = 0; s < USB_MAX_SLOTS; s++) {
        if (!s_usb_slots[s].state.connected) {
            if (out_slot_idx) *out_slot_idx = s;
            return &s_usb_slots[s];
        }
    }
    return NULL;
}

static bool should_claim_usb_dualsense(void) {
    int mode = g_daemon_config.dualsense_usb_mode;
    if (mode == 0) return false; // Charging Only
    if (mode == 2) return true;  // Always Wired
    // mode == 1: Auto Overflow (4+) -> activate wired DualSense once >= 2 BT/USB/virtual controllers exist
    int active = bt_driver_connected_count() + usb_driver_active_count();
    int vcnt = vpad_total_active_count();
    return (active >= 2 || vcnt >= 2);
}

static bool is_slot_device_present_on_bus(UsbSlotCtx* ctx);

static int scan_and_open(void) {
    if (!p_sceUsbdGetDeviceList || !p_sceUsbdFreeDeviceList) return -1;

    if (s_force_claim_cycling_ds4 && s_last_unclaimed_ds4_disconnect_us != 0 &&
        (daemon_sys_time_us() - s_last_unclaimed_ds4_disconnect_us) > 20000000ULL) {
        s_force_claim_cycling_ds4 = false;
        s_unclaimed_ds4_cycle_count = 0;
    }

    int free_idx = -1;
    if (!find_free_usb_slot(&free_idx)) return 0; // All USB slots occupied

    libusb_device** list = NULL;
    ssize_t count = p_sceUsbdGetDeviceList(&list);
    if (count <= 0 || !list) {
        if (s_last_bus_device_count != 0) {
            uint64_t disc_now_us = daemon_sys_time_us();
            for (int i = 0; i < s_last_bus_device_count && i < USB_MAX_SNAPSHOT_DEVICES; i++) {
                if (s_last_bus_devices[i].vid == SONY_VID && s_last_bus_devices[i].pid == SONY_DS4_V1_PID) {
                    if (s_last_unclaimed_ds4_disconnect_us != 0 && (disc_now_us - s_last_unclaimed_ds4_disconnect_us) < 15000000ULL) {
                        s_unclaimed_ds4_cycle_count++;
                    } else {
                        s_unclaimed_ds4_cycle_count = 1;
                    }
                    s_last_unclaimed_ds4_disconnect_us = disc_now_us;
                }
                if (s_last_bus_devices[i].vid == SWITCH_PRO_VID && s_last_bus_devices[i].pid == SWITCH_PRO_PID) {
                    s_last_switch_clone_seen_us = disc_now_us;
                }
            }
            daemon_log(LOG_LEVEL_INFO, "USB Bus: 0 devices detected (bus empty)");
            s_last_bus_device_count = 0;
            memset(s_last_bus_devices, 0, sizeof(s_last_bus_devices));
            s_cached_sony_result = -1;
            s_rejected_hid_count = 0;
        }
        if (s_force_claim_cycling_ds4 && s_last_unclaimed_ds4_disconnect_us != 0 &&
            (daemon_sys_time_us() - s_last_unclaimed_ds4_disconnect_us) > 20000000ULL) {
            s_force_claim_cycling_ds4 = false;
            s_unclaimed_ds4_cycle_count = 0;
        }
        if (s_failed_cooldown_vid != 0) {
            s_failed_cooldown_vid = 0;
            s_failed_cooldown_pid = 0;
            s_failed_cooldown_until_us = 0;
        }
        if (list) p_sceUsbdFreeDeviceList(list);
        return -1;
    }

    UsbDeviceSnapshot cur_devices[USB_MAX_SNAPSHOT_DEVICES];
    int cur_count = (count > USB_MAX_SNAPSHOT_DEVICES) ? USB_MAX_SNAPSHOT_DEVICES : (int)count;
    memset(cur_devices, 0, sizeof(cur_devices));

    for (int i = 0; i < cur_count; i++) {
        struct libusb_device_descriptor d;
        if (p_sceUsbdGetDeviceDescriptor(list[i], &d) == 0) {
            cur_devices[i].vid = d.idVendor;
            cur_devices[i].pid = d.idProduct;
            cur_devices[i].bDeviceClass = d.bDeviceClass;
        }
    }

    bool bus_changed = (cur_count != s_last_bus_device_count);
    if (!bus_changed) {
        for (int i = 0; i < cur_count; i++) {
            if (cur_devices[i].vid != s_last_bus_devices[i].vid ||
                cur_devices[i].pid != s_last_bus_devices[i].pid ||
                cur_devices[i].bDeviceClass != s_last_bus_devices[i].bDeviceClass) {
                bus_changed = true;
                break;
            }
        }
    }

    if (bus_changed) {
        if (s_last_bus_device_count > 0) {
            for (int i = 0; i < s_last_bus_device_count && i < USB_MAX_SNAPSHOT_DEVICES; i++) {
                uint16_t old_vid = s_last_bus_devices[i].vid;
                uint16_t old_pid = s_last_bus_devices[i].pid;
                bool still_here = false;
                for (int j = 0; j < cur_count; j++) {
                    if (cur_devices[j].vid == old_vid && cur_devices[j].pid == old_pid) {
                        still_here = true;
                        break;
                    }
                }
                if (!still_here) {
                    uint64_t disc_now_us = daemon_sys_time_us();
                    if (old_vid == SONY_VID && old_pid == SONY_DS4_V1_PID) {
                        if (s_last_unclaimed_ds4_disconnect_us != 0 && (disc_now_us - s_last_unclaimed_ds4_disconnect_us) < 15000000ULL) {
                            s_unclaimed_ds4_cycle_count++;
                        } else {
                            s_unclaimed_ds4_cycle_count = 1;
                        }
                        s_last_unclaimed_ds4_disconnect_us = disc_now_us;
                    } else if (old_vid == SWITCH_PRO_VID && old_pid == SWITCH_PRO_PID) {
                        s_last_switch_clone_seen_us = disc_now_us;
                    }
                }
            }
        }
        int write_idx = 0;
        for (int i = 0; i < s_rejected_hid_count; i++) {
            bool present = false;
            for (int j = 0; j < cur_count; j++) {
                if (cur_devices[j].vid == s_rejected_hid[i].vid && cur_devices[j].pid == s_rejected_hid[i].pid) {
                    present = true;
                    break;
                }
            }
            if (present) s_rejected_hid[write_idx++] = s_rejected_hid[i];
        }
        s_rejected_hid_count = write_idx;
        s_cached_sony_result = -1;

        daemon_log(LOG_LEVEL_INFO, "USB Bus topology change detected (%d devices on bus):", (int)count);
        for (int i = 0; i < cur_count; i++) {
            daemon_log(LOG_LEVEL_INFO, "  USB Device [%d]: VID:0x%04X PID:0x%04X (Class:0x%02X)",
                       i, cur_devices[i].vid, cur_devices[i].pid, cur_devices[i].bDeviceClass);
        }
        memcpy(s_last_bus_devices, cur_devices, sizeof(cur_devices));
        s_last_bus_device_count = cur_count;
    }

    int opened_any = 0;
    int cooldown_seen = 0;

    for (ssize_t i = 0; i < count; i++) {
        int slot_idx = -1;
        UsbSlotCtx* ctx = find_free_usb_slot(&slot_idx);
        if (!ctx) break;

        libusb_device* dev = list[i];
        uint8_t bus_num = 0, dev_addr = 0;
        get_usb_bus_addr(dev, (int)i, &bus_num, &dev_addr);
        if (is_usb_device_already_claimed(bus_num, dev_addr)) {
            continue;
        }

        struct libusb_device_descriptor desc;
        if (p_sceUsbdGetDeviceDescriptor(dev, &desc) != 0) continue;

        if (is_rejected_hid_device(desc.idVendor, desc.idProduct)) {
            continue;
        }

        if (s_failed_cooldown_vid != 0 && desc.idVendor == s_failed_cooldown_vid && desc.idProduct == s_failed_cooldown_pid) {
            cooldown_seen = 1;
            uint64_t now_us = daemon_sys_time_us();
            if (now_us < s_failed_cooldown_until_us) {
                continue;
            } else {
                s_failed_cooldown_vid = 0;
                s_failed_cooldown_pid = 0;
                s_failed_cooldown_until_us = 0;
            }
        }

        if (desc.bDeviceClass == 0x09 || desc.bDeviceClass == 0x08) continue;

        DetectedController det;
        memset(&det, 0, sizeof(det));
        if (controller_identify(dev, &desc, &det)) {
            if (det.type == CONTROLLER_DUALSENSE && !should_claim_usb_dualsense()) {
                static bool s_ds_usb_logged = false;
                if (!s_ds_usb_logged) {
                    daemon_log(LOG_LEVEL_INFO, "DualSense detected on USB: leaving in charging mode (BT active / USB mode=%d)",
                               g_daemon_config.dualsense_usb_mode);
                    s_ds_usb_logged = true;
                }
                continue;
            }
            if (det.type == CONTROLLER_GENERIC_HID && has_active_generic_hid_slot()) {
                continue;
            }

            libusb_device_handle* h = NULL;
            if (p_sceUsbdOpen(dev, &h) == 0 && h != NULL) {
                uint64_t ds_bt_mac = 0;
                bool ds_has_mac = false;

                bool is_legacy_hid = (desc.idVendor == 0x046D || desc.idVendor == 0x2563 || desc.idVendor == 0x20BC || desc.idVendor == SWITCH_PRO_VID);
                if (det.type == CONTROLLER_GENERIC_HID && !is_legacy_hid) {
                    if (probe_microsoft_os_descriptor(h)) {
                        daemon_sys_usleep(20000);
                        if (p_sceUsbdCheckConnected && p_sceUsbdCheckConnected(h) != 0) {
                            daemon_log(LOG_LEVEL_INFO, "Device detached following MS OS Descriptor probe (re-enumerating personality)");
                            p_sceUsbdClose(h);
                            continue;
                        }
                    }
                }

                int claimed_kbd = -1;
                if (det.kbd_interface_num != 0xFF) {
                    if (p_sceUsbdDetachKernelDriver) {
                        int dkr = p_sceUsbdDetachKernelDriver(h, det.kbd_interface_num);
                        daemon_log(LOG_LEVEL_INFO, "Secondary Keyboard IF %d DetachKernelDriver = 0x%08X", det.kbd_interface_num, dkr);
                    }
                    if (p_sceUsbdClaimInterface) {
                        int ckr = p_sceUsbdClaimInterface(h, det.kbd_interface_num);
                        daemon_log(LOG_LEVEL_INFO, "Secondary Keyboard IF %d ClaimInterface = 0x%08X", det.kbd_interface_num, ckr);
                        if (ckr == 0) claimed_kbd = det.kbd_interface_num;
                    }
                }

                if (p_sceUsbdDetachKernelDriver) {
                    p_sceUsbdDetachKernelDriver(h, det.interface_num);
                }

                if (p_sceUsbdClaimInterface(h, det.interface_num) == 0) {
                    if (det.type == CONTROLLER_DUALSENSE && p_sceUsbdControlTransfer) {
                        uint8_t feat9[20];
                        memset(feat9, 0, sizeof(feat9));
                        int f9 = p_sceUsbdControlTransfer(h, 0xA1, 0x01, 0x0309, det.interface_num, feat9, sizeof(feat9), 100);
                        if (f9 >= 7) {
                            uint64_t mac_le = 0, mac_be = 0;
                            for (int k = 0; k < 6; k++) {
                                mac_le |= ((uint64_t)feat9[1 + k]) << (8 * k);
                                mac_be = (mac_be << 8) | (uint64_t)feat9[1 + k];
                            }
                            ds_bt_mac = mac_le;
                            ds_has_mac = (mac_le != 0);
                            if (bt_driver_has_connected_address(mac_le, mac_be)) {
                                daemon_log(LOG_LEVEL_INFO, "DualSense USB (MAC 0x%llX) is already active via Bluetooth — leaving USB for charging",
                                           (unsigned long long)mac_le);
                                if (claimed_kbd >= 0 && p_sceUsbdReleaseInterface) p_sceUsbdReleaseInterface(h, claimed_kbd);
                                if (p_sceUsbdReleaseInterface) p_sceUsbdReleaseInterface(h, det.interface_num);
                                p_sceUsbdClose(h);
                                continue;
                            }
                        }
                    }
                    if (det.alt_setting > 0 && p_sceUsbdSetInterfaceAltSetting) {
                        int as_ret = p_sceUsbdSetInterfaceAltSetting(h, det.interface_num, det.alt_setting);
                        daemon_log(LOG_LEVEL_INFO, "SetInterfaceAltSetting(IF=%d, alt=%d) = 0x%08X", det.interface_num, det.alt_setting, as_ret);
                    }

                    slot_reset_defaults(ctx);
                    ctx->dev_handle = h;
                    ctx->cur_dev = dev;
                    ctx->bus_num = bus_num;
                    ctx->dev_addr = dev_addr;
                    ctx->device_key = ((uint64_t)0x555342ULL << 32) | ((uint64_t)bus_num << 16) | ((uint64_t)dev_addr << 8) | (uint64_t)slot_idx;
                    ctx->claimed_interface = det.interface_num;
                    ctx->kbd_interface = claimed_kbd;
                    ctx->state.connected = true;
                    ctx->state.vid = desc.idVendor;
                    ctx->state.pid = desc.idProduct;
                    ctx->state.type = det.type;
                    ctx->state.endpoint_in = det.ep_in;
                    ctx->state.endpoint_out = det.ep_out;
                    ctx->state.is_wireless = det.is_wireless;
                    ctx->state.bInterval = det.bInterval;
                    ctx->state.wMaxPacketSize = det.wMaxPacketSize;
                    ctx->connect_time_us = daemon_sys_time_us();
                    ctx->has_bt_mac = ds_has_mac;
                    ctx->bt_mac = ds_bt_mac;

                    if (det.type == CONTROLLER_GENERIC_HID) {
                        if (!generic_hid_setup(h, desc.idVendor, desc.idProduct, det.interface_num, p_sceUsbdControlTransfer)) {
                            daemon_log(LOG_LEVEL_INFO, "Generic HID (0x%04X:0x%04X) rejected: not an active gamepad — blacklisting",
                                       desc.idVendor, desc.idProduct);
                            add_rejected_hid_device(desc.idVendor, desc.idProduct);
                            if (ctx->kbd_interface >= 0 && p_sceUsbdReleaseInterface) {
                                p_sceUsbdReleaseInterface(h, ctx->kbd_interface);
                            }
                            if (p_sceUsbdReleaseInterface) {
                                p_sceUsbdReleaseInterface(h, det.interface_num);
                            }
                            p_sceUsbdClose(h);
                            slot_reset_defaults(ctx);
                            continue;
                        }
                    }

                    const char* friendly_name = controller_friendly_name(det.type, desc.idVendor, desc.idProduct);
                    load_controller_remap_ini_into(desc.idVendor, desc.idProduct, ctx->remap_rules, &ctx->remap_rule_count);

                    daemon_log(LOG_LEVEL_INFO, "USB Slot %d claimed: %s (VID:0x%04X PID:0x%04X bus=%u addr=%u EP_IN:0x%02X EP_OUT:0x%02X)",
                               slot_idx, friendly_name, desc.idVendor, desc.idProduct, bus_num, dev_addr, det.ep_in, det.ep_out);

                    if (det.type == CONTROLLER_XBOX360) {
                        init_xbox360_controller_slot(ctx);
                    } else if (det.type == CONTROLLER_XBOXONE) {
                        init_gip_controller_slot(ctx);
                    } else if (det.type == CONTROLLER_DS3) {
                        if (h && p_sceUsbdClearHalt && ctx->state.endpoint_in) {
                            p_sceUsbdClearHalt(h, ctx->state.endpoint_in);
                            daemon_sys_usleep(5000);
                        }
                        if (p_sceUsbdControlTransfer) {
                            uint8_t op_buf[17];
                            memset(op_buf, 0, sizeof(op_buf));
                            int r_f2 = p_sceUsbdControlTransfer(h, 0xA1, 0x01, 0x03F2, det.interface_num, op_buf, sizeof(op_buf), 100);
                            uint8_t magic_c[4] = { 0x42, 0x0C, 0x00, 0x00 };
                            int cret = p_sceUsbdControlTransfer(h, DS3_MAGIC_REQ_TYPE, DS3_MAGIC_REQUEST, DS3_MAGIC_VALUE, det.interface_num, magic_c, sizeof(magic_c), 500);
                            if (cret < 0) {
                                uint8_t magic[5] = { 0xF4, 0x42, 0x03, 0x00, 0x00 };
                                cret = p_sceUsbdControlTransfer(h, DS3_MAGIC_REQ_TYPE, DS3_MAGIC_REQUEST, DS3_MAGIC_VALUE, det.interface_num, magic, sizeof(magic), 500);
                            }
                            daemon_log(LOG_LEVEL_INFO, "DualShock 3 handshake sent (f2=%d, f4=%d)", r_f2, cret);
                            if (r_f2 < 0) {
                                uint8_t dummy[64];
                                p_sceUsbdControlTransfer(h, 0xA1, 0x01, 0x03F5, det.interface_num, dummy, 8, 100);
                            }
                        }
                        daemon_sys_usleep(10000);
                        uint8_t ds3_led[49];
                        memcpy(ds3_led, s_ds3_output_template, sizeof(ds3_led));
                        int transferred_led = 0;
                        int led_sent = 0;
                        if (det.ep_out && p_sceUsbdInterruptTransfer) {
                            if (p_sceUsbdInterruptTransfer(h, det.ep_out, ds3_led, sizeof(ds3_led), &transferred_led, 100) == 0) led_sent = 1;
                        }
                        if (!led_sent && p_sceUsbdControlTransfer) {
                            p_sceUsbdControlTransfer(h, 0x21, 0x09, 0x0201, det.interface_num, ds3_led, sizeof(ds3_led), 100);
                        }
                    } else if (det.type == CONTROLLER_DS4) {
                        if (h && p_sceUsbdClearHalt && ctx->state.endpoint_in) {
                            p_sceUsbdClearHalt(h, ctx->state.endpoint_in);
                            daemon_sys_usleep(5000);
                        }
                        if (det.ep_out && p_sceUsbdInterruptTransfer) {
                            DS4OutputReport init_out;
                            memset(&init_out, 0, sizeof(init_out));
                            init_out.report_id = 0x05;
                            init_out.valid_flag0 = 0x07;
                            init_out.lightbar_blue = 255;
                            int transferred_out = 0;
                            int out_ret = p_sceUsbdInterruptTransfer(h, det.ep_out, (uint8_t*)&init_out, sizeof(init_out), &transferred_out, 50);
                            if (out_ret != 0 && p_sceUsbdClearHalt) {
                                // A third-party pad that does not accept the 0x05
                                // output report stalls its OUT endpoint. Left
                                // stalled, the next connect-check reports the
                                // device as gone.
                                p_sceUsbdClearHalt(h, det.ep_out);
                                daemon_sys_usleep(5000);
                            }
                        }
                    } else if (det.type == CONTROLLER_DUALSENSE) {
                        if (h && p_sceUsbdClearHalt && ctx->state.endpoint_in) {
                            p_sceUsbdClearHalt(h, ctx->state.endpoint_in);
                            daemon_sys_usleep(5000);
                        }
                        dualsense_usb_send_output(ctx, 0, 0, NULL);
                    } else if (det.type == CONTROLLER_SWITCH_PRO) {
                        init_switch_pro_controller_slot(ctx, &desc);
                    } else if (det.type == CONTROLLER_GENERIC_HID && desc.idVendor == 0x046D) {
                        // Clear latched Logitech motor state
                        uint8_t stop_cmd[7] = { 0xF3, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
                        int dummy_tx = 0;
                        if (det.ep_out && p_sceUsbdInterruptTransfer) {
                            p_sceUsbdInterruptTransfer(h, det.ep_out, stop_cmd, sizeof(stop_cmd), &dummy_tx, 10);
                        }
                    } else if (det.type == CONTROLLER_BUZZ) {
                        if (h && p_sceUsbdClearHalt && ctx->state.endpoint_in) {
                            p_sceUsbdClearHalt(h, ctx->state.endpoint_in);
                            daemon_sys_usleep(5000);
                        }
                        for (int b = 0; b < BUZZ_MAX_CONTROLLERS; b++) {
                            ctx->buzz_last_masks[b] = 0;
                            ctx->buzz_leds[b] = 1;
                            ctx->buzz_last_ds4[b].connected = 1;
                            ctx->buzz_last_ds4[b].count = 1;
                        }
                        ctx->buzz_wants_pad = 0;
                        /*
                         * The lamp write is deferred until the hub has sent one
                         * input report. This hub advertises no OUT endpoint, so
                         * the write is a SET_REPORT on endpoint 0, and a hub that
                         * stalls it is dropped by the console's USB stack a few
                         * polls later -- claimed, five idle frames, 0x80240004,
                         * gone from the bus, re-enumerated, forever. Reading
                         * first costs nothing and never touches endpoint 0.
                         */
                        ctx->buzz_leds_primed = 0;
                    }

                    // sceUsbdCheckConnected reports non-zero right after an init
                    // transfer on pads that stall an endpoint, while the device is
                    // still enumerated and still answering. The poll loop already
                    // requires three consecutive failures before it believes one;
                    // do the same here, and confirm against the bus before giving
                    // up, or a pad that merely refused one report is claimed and
                    // dropped forever in a tight loop.
                    if (p_sceUsbdCheckConnected) {
                        int cc = p_sceUsbdCheckConnected(h);
                        int retries = 0;
                        while (cc != 0 && retries < 3) {
                            retries++;
                            if (p_sceUsbdClearHalt && ctx->state.endpoint_in) {
                                p_sceUsbdClearHalt(h, ctx->state.endpoint_in);
                            }
                            daemon_sys_usleep(20000);
                            cc = p_sceUsbdCheckConnected(h);
                        }
                        if (cc != 0 && !is_slot_device_present_on_bus(ctx)) {
                            daemon_log(LOG_LEVEL_WARN, "USB Slot %d detached during init — aborting vpad allocation", slot_idx);
                            if (ctx->kbd_interface >= 0 && p_sceUsbdReleaseInterface) p_sceUsbdReleaseInterface(h, ctx->kbd_interface);
                            if (p_sceUsbdReleaseInterface) p_sceUsbdReleaseInterface(h, det.interface_num);
                            p_sceUsbdClose(h);
                            slot_reset_defaults(ctx);
                            continue;
                        }
                        if (cc != 0) {
                            daemon_log(LOG_LEVEL_INFO, "USB Slot %d connect-check still 0x%08X after %d retries but device is on the bus — continuing", slot_idx, cc, retries);
                        } else if (retries > 0) {
                            daemon_log(LOG_LEVEL_INFO, "USB Slot %d connect-check recovered after %d retries", slot_idx, retries);
                        }
                    }

                    opened_any = 1;
                    usb_sync_legacy_state();

                    if (det.type == CONTROLLER_BUZZ) {
                        // No pad is opened here on purpose. The poll loop gives a
                        // handset its pad when that handset presses something, so a
                        // hub whose first handsets have flat batteries still works:
                        // whichever one is alive is the one that gets a slot.
                        write_status_file();
                        daemon_notify_icon("buzz", "MRL Pad's: %s Connected (press a buzzer)", friendly_name);
                    } else {
                        if (ctx->vpad_slot < 0) {
                            vpad_slot_open_dev(VPAD_SOURCE_USB, ctx->device_key, &ctx->vpad_slot);
                        }
                        if (ctx->vpad_slot >= 0) {
                            vpad_send_data_slot(ctx->vpad_slot, &ctx->last_ds4);
                        }
                        write_status_file();
                        if (det.type == CONTROLLER_DUALSENSE) {
                            dualsense_usb_send_output(ctx, 0, 0, NULL);
                        }
                        int pslot = (ctx->vpad_slot >= 0) ? vpad_get_assigned_slot_num(ctx->vpad_slot) : 1;
                        if (ctx->vpad_slot >= 0 && vpad_slot_is_copilot(ctx->vpad_slot)) {
                            // Co-Pilot notification already shown cleanly by vpad_convert_to_copilot
                        } else if (pslot == 2) {
                            daemon_notify_icon(controller_icon_kind(det.type), "MRL Pad's: %s (Player 2)", friendly_name);
                        } else {
                            daemon_notify_icon(controller_icon_kind(det.type), "MRL Pad's: %s Connected", friendly_name);
                        }
                    }
                } else {
                    if (claimed_kbd >= 0 && p_sceUsbdReleaseInterface) {
                        p_sceUsbdReleaseInterface(h, claimed_kbd);
                    }
                    p_sceUsbdClose(h);
                }
            }
        }
    }

    if (s_failed_cooldown_vid != 0 && !cooldown_seen) {
        s_failed_cooldown_vid = 0;
        s_failed_cooldown_pid = 0;
        s_failed_cooldown_until_us = 0;
    }

    p_sceUsbdFreeDeviceList(list);
    usb_sync_legacy_state();
    return opened_any ? 0 : -1;
}

static void encode_switch_rumble(uint8_t* out, uint8_t motor_large, uint8_t motor_small) {
    if (motor_large == 0 && motor_small == 0) {
        out[0] = 0x00; out[1] = 0x01; out[2] = 0x40; out[3] = 0x40;
        return;
    }
    uint16_t hf = 0x0074;
    uint8_t lf = 0x3D;
    uint8_t hf_amp = (uint8_t)(((uint32_t)motor_small * 0xC8) / 255);
    uint16_t lf_amp = (uint16_t)(((uint32_t)motor_large * 0x7F) / 255);
    out[0] = (uint8_t)(hf & 0xFF);
    out[1] = (uint8_t)(hf_amp | ((hf >> 8) & 0x01));
    out[2] = (uint8_t)(lf | ((lf_amp >> 8) & 0x80));
    out[3] = (uint8_t)(lf_amp & 0xFF);
}

static void usb_send_rumble_to_ctx(UsbSlotCtx* ctx, uint8_t large_motor, uint8_t small_motor, const uint8_t color[3]) {
    if (!ctx || !ctx->dev_handle || !ctx->state.connected || !p_sceUsbdInterruptTransfer) {
        return;
    }
    if (ctx->state.type == CONTROLLER_SWITCH) return;

    if (ctx->state.type == CONTROLLER_DUALSENSE) {
        dualsense_usb_send_output(ctx, large_motor, small_motor, color);
        return;
    }

    uint8_t ep = (uint8_t)ctx->state.endpoint_out;
    if (ep == 0) {
        ep = (ctx->state.type == CONTROLLER_XBOXONE) ? 0x02 : 0x01;
    }
    uint32_t rumble_timeout_ms = (large_motor == 0 && small_motor == 0) ? 16 : 12;
    int transferred = 0;

    if (ctx->state.type == CONTROLLER_XBOX360) {
        if (ctx->state.is_wireless) {
            uint8_t pkt12[12] = { 0x00, 0x01, 0x0F, 0xC0, 0x00, large_motor, small_motor, 0x00, 0x00, 0x00, 0x00, 0x00 };
            p_sceUsbdInterruptTransfer(ctx->dev_handle, ep, pkt12, sizeof(pkt12), &transferred, rumble_timeout_ms);
        } else {
            if (ctx->x360_ep_out_stalls >= 5) return;
            uint8_t pkt[8] = { 0x00, 0x08, 0x00, large_motor, small_motor, 0x00, 0x00, 0x00 };
            int ret = p_sceUsbdInterruptTransfer(ctx->dev_handle, ep, pkt, sizeof(pkt), &transferred, rumble_timeout_ms);
            if (ret != 0) {
                if (ret == 0x802400FF || ret == 0x80240009) ctx->x360_ep_out_stalls += 2;
                uint8_t pkt4[4] = { 0x00, 0x04, large_motor, small_motor };
                int ret4 = p_sceUsbdInterruptTransfer(ctx->dev_handle, ep, pkt4, sizeof(pkt4), &transferred, rumble_timeout_ms);
                if (ret4 != 0) ctx->x360_ep_out_stalls += 3;
                else ctx->x360_ep_out_stalls = 0;
            } else {
                ctx->x360_ep_out_stalls = 0;
            }
        }
    } else if (ctx->state.type == CONTROLLER_XBOXONE) {
        if (ctx->xone_ep_out_stalls >= 5) return;
        if (!g_daemon_config.enable_rumble && (large_motor > 0 || small_motor > 0)) return;
        uint8_t pkt[13] = {
            0x09, 0x00, ctx->gip_init_seq++, 0x09,
            0x00, 0x0C, 0x00, 0x00,
            large_motor, small_motor,
            (large_motor > 0 || small_motor > 0) ? 0xFF : 0x00,
            0x00, 0x00
        };
        int ret = p_sceUsbdInterruptTransfer(ctx->dev_handle, ep, pkt, sizeof(pkt), &transferred, 20);
        if (ret != 0) {
            if (ret == 0x802400FF || ret == 0x80240009) {
                ctx->xone_ep_out_stalls += 2;
                if (p_sceUsbdClearHalt) p_sceUsbdClearHalt(ctx->dev_handle, ep);
            } else if (ret != 0x80240007 && ret != -7) {
                ctx->xone_ep_out_stalls++;
            }
        } else {
            ctx->xone_ep_out_stalls = 0;
        }
    } else if (ctx->state.type == CONTROLLER_DS3) {
        uint8_t pkt[49];
        memcpy(pkt, s_ds3_output_template, sizeof(pkt));
        pkt[2] = (small_motor > 0) ? 0xFE : 0x00;
        pkt[3] = (small_motor > 0) ? 0x01 : 0x00;
        pkt[4] = (large_motor > 0) ? 0xFE : 0x00;
        pkt[5] = large_motor;
        int sent = 0;
        if (ep != 0 && p_sceUsbdInterruptTransfer(ctx->dev_handle, ep, pkt, sizeof(pkt), &transferred, rumble_timeout_ms) == 0) {
            sent = 1;
        }
        if (!sent && p_sceUsbdControlTransfer) {
            p_sceUsbdControlTransfer(ctx->dev_handle, 0x21, 0x09, 0x0201, ctx->claimed_interface, pkt, sizeof(pkt), 15);
        }
    } else if (ctx->state.type == CONTROLLER_SWITCH_PRO) {
        if (!ctx->switch_pro_full_mode || ep == 0) return;
        uint8_t pkt[10];
        memset(pkt, 0, sizeof(pkt));
        pkt[0] = 0x10;
        pkt[1] = ctx->switch_rumble_cnt++ & 0x0F;
        encode_switch_rumble(&pkt[2], large_motor, small_motor);
        encode_switch_rumble(&pkt[6], large_motor, small_motor);
        p_sceUsbdInterruptTransfer(ctx->dev_handle, ep, pkt, sizeof(pkt), &transferred, rumble_timeout_ms);
    } else if (ctx->state.type == CONTROLLER_STADIA) {
        uint16_t strong = (uint16_t)large_motor * 257;
        uint16_t weak   = (uint16_t)small_motor * 257;
        uint8_t pkt[5] = {
            STADIA_REPORT_ID_RUMBLE,
            (uint8_t)(strong & 0xFF), (uint8_t)((strong >> 8) & 0xFF),
            (uint8_t)(weak & 0xFF),   (uint8_t)((weak >> 8) & 0xFF)
        };
        int sent = 0;
        if (ep != 0 && p_sceUsbdInterruptTransfer(ctx->dev_handle, ep, pkt, sizeof(pkt), &transferred, rumble_timeout_ms) == 0) sent = 1;
        if (!sent && p_sceUsbdControlTransfer) {
            p_sceUsbdControlTransfer(ctx->dev_handle, 0x21, 0x09, 0x0205, ctx->claimed_interface, pkt, sizeof(pkt), 10);
        }
    } else if (ctx->state.type == CONTROLLER_DS4) {
        if (ctx->ds4_ep_out_stalls >= 5) return;
        DS4OutputReport pkt;
        memset(&pkt, 0, sizeof(pkt));
        pkt.report_id = 0x05;
        pkt.valid_flag0 = 0x07;
        if (g_daemon_config.disable_speaker) pkt.valid_flag0 |= 0x80;
        pkt.motor_right = small_motor;
        pkt.motor_left = large_motor;
        if (color && (color[0] || color[1] || color[2])) {
            pkt.lightbar_red = color[0];
            pkt.lightbar_green = color[1];
            pkt.lightbar_blue = color[2];
        } else {
            pkt.lightbar_blue = 255;
        }
        if (ep != 0) {
            int ret = p_sceUsbdInterruptTransfer(ctx->dev_handle, ep, (uint8_t*)&pkt, sizeof(pkt), &transferred, rumble_timeout_ms);
            if (ret != 0) {
                if (ret == 0x802400FF || ret == 0x80240009) {
                    ctx->ds4_ep_out_stalls += 2;
                    if (p_sceUsbdClearHalt) p_sceUsbdClearHalt(ctx->dev_handle, ep);
                }
            } else {
                ctx->ds4_ep_out_stalls = 0;
            }
        } else if (p_sceUsbdControlTransfer) {
            p_sceUsbdControlTransfer(ctx->dev_handle, 0x21, 0x09, 0x0205, ctx->claimed_interface, (unsigned char*)&pkt, sizeof(pkt), 10);
        }
    } else if (ctx->state.type == CONTROLLER_GENERIC_HID) {
        generic_hid_send_rumble(ctx->dev_handle, ctx->state.vid, ctx->state.pid,
                                ctx->state.endpoint_out, ctx->claimed_interface,
                                large_motor, small_motor,
                                p_sceUsbdInterruptTransfer, p_sceUsbdControlTransfer);
    }
}

void usb_driver_send_rumble_slot(int vpad_slot, uint8_t large_motor, uint8_t small_motor, const uint8_t color[3]) {
    if (vpad_slot < 0) return;
    for (int i = 0; i < USB_MAX_SLOTS; i++) {
        if (s_usb_slots[i].state.connected && s_usb_slots[i].vpad_slot == vpad_slot) {
            usb_send_rumble_to_ctx(&s_usb_slots[i], large_motor, small_motor, color);
            return;
        }
    }
}

void usb_driver_send_rumble(uint8_t large_motor, uint8_t small_motor) {
    for (int i = 0; i < USB_MAX_SLOTS; i++) {
        if (s_usb_slots[i].state.connected) {
            usb_send_rumble_to_ctx(&s_usb_slots[i], large_motor, small_motor, s_usb_slots[i].last_color);
        }
    }
}

void usb_driver_refresh_settings(void) {
    for (int i = 0; i < USB_MAX_SLOTS; i++) {
        if (!s_usb_slots[i].state.connected) continue;
        if (s_usb_slots[i].state.type == CONTROLLER_DUALSENSE) {
            if (g_daemon_config.dualsense_usb_mode == 0) {
                close_slot(&s_usb_slots[i]);
                continue;
            }
            dualsense_usb_send_output(&s_usb_slots[i], s_usb_slots[i].last_large, s_usb_slots[i].last_small, s_usb_slots[i].last_color);
        }
    }
}

static inline uint32_t get_guide_button_mask(void) {
    if (g_daemon_config.guide_action == CONFIG_GUIDE_TOUCHPAD) return DS4_BUTTON_TOUCHPAD;
    if (g_daemon_config.guide_action == CONFIG_GUIDE_SHARE)    return DS4_BUTTON_SHARE;
    return DS4_BUTTON_PS;
}

static bool is_slot_device_present_on_bus(UsbSlotCtx* ctx) {
    if (!p_sceUsbdGetDeviceList || !p_sceUsbdFreeDeviceList || !ctx) return true;
    libusb_device** list = NULL;
    ssize_t count = p_sceUsbdGetDeviceList(&list);
    if (count <= 0 || !list) {
        if (list) p_sceUsbdFreeDeviceList(list);
        return false;
    }
    bool found = false;
    for (ssize_t i = 0; i < count; i++) {
        uint8_t b = 0, a = 0;
        get_usb_bus_addr(list[i], (int)i, &b, &a);
        struct libusb_device_descriptor desc;
        if (p_sceUsbdGetDeviceDescriptor && p_sceUsbdGetDeviceDescriptor(list[i], &desc) == 0) {
            if (p_sceUsbdGetDeviceAddress) {
                if (b == ctx->bus_num && a == ctx->dev_addr &&
                    desc.idVendor == ctx->state.vid && desc.idProduct == ctx->state.pid) {
                    found = true;
                    break;
                }
            } else if (desc.idVendor == ctx->state.vid && desc.idProduct == ctx->state.pid) {
                found = true;
                break;
            }
        }
    }
    p_sceUsbdFreeDeviceList(list);
    return found;
}

int usb_driver_init(void) {
    for (int i = 0; i < USB_MAX_SLOTS; i++) {
        slot_reset_defaults(&s_usb_slots[i]);
    }
    memset(&g_usb_state, 0, sizeof(g_usb_state));
    if (load_usbd() != 0) {
        return -1;
    }
    translator_init(&s_trans_cfg);
    vpad_set_rumble_callback(usb_driver_send_rumble);
    vpad_set_slot_rumble_callback(usb_driver_send_rumble_slot);
    daemon_log(LOG_LEVEL_INFO, "USB Driver initialized successfully (up to %d multi-USB ports/hubs)", USB_MAX_SLOTS);
    return 0;
}

static void apply_universal_shortcuts_slot(UsbSlotCtx* ctx, OrbisPadData* ds4) {
    int combo_mod = g_daemon_config.touchpad_combo_modifier;
    if (combo_mod == CONFIG_COMBO_MOD_DISABLED) {
        ctx->share_combo_active = false;
        ctx->share_was_down = false;
        ctx->share_hold_forwarded = false;
        ctx->share_tap_until_us = 0;
        return;
    }

    uint64_t now_us = daemon_sys_time_us();
    uint32_t mod_bit = (combo_mod == CONFIG_COMBO_MOD_L3) ? DS4_BUTTON_L3 : DS4_BUTTON_SHARE;
    bool mod_phys_down = (ds4->buttons & mod_bit) != 0;

    if (combo_mod == CONFIG_COMBO_MOD_SHARE) {
        if (mod_phys_down && !ctx->share_was_down) {
            ctx->share_was_down = true;
            ctx->share_down_since_us = now_us;
            ctx->share_combo_active = false;
            ctx->share_hold_forwarded = false;
            ctx->share_tap_until_us = 0;
        } else if (!mod_phys_down && ctx->share_was_down) {
            ctx->share_was_down = false;
            if (!ctx->share_combo_active && !ctx->share_hold_forwarded) {
                ctx->share_tap_until_us = now_us + 80000ULL;
            }
            ctx->share_combo_active = false;
            ctx->share_hold_forwarded = false;
        }
    } else {
        ctx->share_was_down = false;
        ctx->share_hold_forwarded = false;
        ctx->share_tap_until_us = 0;
    }

    if (mod_phys_down) {
        bool eval_combos = (combo_mod == CONFIG_COMBO_MOD_L3) || !ctx->share_hold_forwarded;
        bool combo_matched = false;
        if (eval_combos) {
            int rx_delta = (int)ds4->rightStick.x - 128;
            int ry_delta = (int)ds4->rightStick.y - 128;

            if (ds4->buttons & DS4_BUTTON_OPTIONS) {
                ds4->buttons &= ~(mod_bit | DS4_BUTTON_OPTIONS);
                ds4->buttons |= DS4_BUTTON_TOUCHPAD;
                if (ds4->touch.fingers == 0) {
                    ds4->touch.fingers = 1;
                    ds4->touch.touch[0].finger = 1;
                    ds4->touch.touch[0].x = 960;
                    ds4->touch.touch[0].y = 470;
                }
                combo_matched = true;
            } else if (ds4->buttons & DS4_BUTTON_DPAD_UP) {
                ds4->buttons &= ~(mod_bit | DS4_BUTTON_DPAD_UP);
                ds4->buttons |= DS4_BUTTON_TOUCHPAD;
                if (ds4->touch.fingers == 0) {
                    ds4->touch.fingers = 1;
                    ds4->touch.touch[0].finger = 1;
                    ds4->touch.touch[0].x = 960;
                    ds4->touch.touch[0].y = 470;
                }
                combo_matched = true;
            } else if (ds4->buttons & (DS4_BUTTON_L1 | DS4_BUTTON_DPAD_LEFT)) {
                ds4->buttons &= ~(mod_bit | DS4_BUTTON_L1 | DS4_BUTTON_DPAD_LEFT);
                ds4->buttons |= DS4_BUTTON_TOUCHPAD;
                ds4->touch.fingers = 1;
                ds4->touch.touch[0].finger = 1;
                ds4->touch.touch[0].x = 400;
                ds4->touch.touch[0].y = 470;
                combo_matched = true;
            } else if (ds4->buttons & (DS4_BUTTON_R1 | DS4_BUTTON_DPAD_RIGHT)) {
                ds4->buttons &= ~(mod_bit | DS4_BUTTON_R1 | DS4_BUTTON_DPAD_RIGHT);
                ds4->buttons |= DS4_BUTTON_TOUCHPAD;
                ds4->touch.fingers = 1;
                ds4->touch.touch[0].finger = 1;
                ds4->touch.touch[0].x = 1520;
                ds4->touch.touch[0].y = 470;
                combo_matched = true;
            } else if (ds4->buttons & DS4_BUTTON_DPAD_DOWN) {
                ds4->buttons &= ~(mod_bit | DS4_BUTTON_DPAD_DOWN);
                ds4->buttons |= DS4_BUTTON_PS;
                combo_matched = true;
            } else if (rx_delta > 45 || rx_delta < -45 || ry_delta > 45 || ry_delta < -45) {
                ds4->buttons &= ~mod_bit;
                ds4->rightStick.x = 128;
                ds4->rightStick.y = 128;
                uint32_t phase = (uint32_t)((now_us / 1000ULL) % 180ULL);
                int abs_rx = rx_delta < 0 ? -rx_delta : rx_delta;
                int abs_ry = ry_delta < 0 ? -ry_delta : ry_delta;
                ds4->touch.fingers = 1;
                ds4->touch.touch[0].finger = 1;
                if (abs_rx >= abs_ry) {
                    ds4->touch.touch[0].y = 470;
                    ds4->touch.touch[0].x = (rx_delta > 0)
                        ? (uint16_t)(360 + (phase * 1200) / 180)
                        : (uint16_t)(1560 - (phase * 1200) / 180);
                } else {
                    ds4->touch.touch[0].x = 960;
                    ds4->touch.touch[0].y = (ry_delta > 0)
                        ? (uint16_t)(170 + (phase * 600) / 180)
                        : (uint16_t)(770 - (phase * 600) / 180);
                }
                combo_matched = true;
            }
        }

        if (combo_matched) {
            ctx->share_combo_active = true;
        } else if (ctx->share_combo_active) {
            ds4->buttons &= ~mod_bit;
        } else if (combo_mod == CONFIG_COMBO_MOD_SHARE && !ctx->share_hold_forwarded) {
            if ((now_us - ctx->share_down_since_us) >= 600000ULL) {
                ctx->share_hold_forwarded = true;
            } else {
                ds4->buttons &= ~DS4_BUTTON_SHARE;
            }
        }
    } else {
        ctx->share_combo_active = false;
        if (combo_mod == CONFIG_COMBO_MOD_SHARE && ctx->share_tap_until_us != 0) {
            if (now_us < ctx->share_tap_until_us) {
                ds4->buttons |= DS4_BUTTON_SHARE;
            } else {
                ctx->share_tap_until_us = 0;
            }
        }
    }
}

static void update_deferred_share_keepalive_slot(UsbSlotCtx* ctx, uint64_t now_us) {
    if (g_daemon_config.touchpad_combo_modifier != CONFIG_COMBO_MOD_SHARE) return;
    if (ctx->share_tap_until_us != 0) {
        if (now_us < ctx->share_tap_until_us) {
            ctx->last_ds4.buttons |= DS4_BUTTON_SHARE;
        } else {
            ctx->share_tap_until_us = 0;
            ctx->last_ds4.buttons &= ~DS4_BUTTON_SHARE;
        }
    } else if (ctx->share_was_down && !ctx->share_combo_active) {
        if (ctx->share_hold_forwarded || (now_us - ctx->share_down_since_us) >= 600000ULL) {
            ctx->share_hold_forwarded = true;
            ctx->last_ds4.buttons |= DS4_BUTTON_SHARE;
        }
    }
}

static void buzz_send_state_all_slot(UsbSlotCtx* ctx, uint64_t now_us, bool force_retranslate) {
    for (int b = 0; b < BUZZ_MAX_CONTROLLERS; b++) {
        int slot = ctx->buzz_vpad_slots[b];
        if (slot < 0) continue;
        if (!vpad_slot_is_active(slot)) {
            ctx->buzz_vpad_slots[b] = -1;
            continue;
        }
        if (force_retranslate) {
            buzz_to_ds4(ctx->buzz_last_masks[b], &ctx->buzz_last_ds4[b]);
            apply_remap_to_ds4(ctx->remap_rules, ctx->remap_rule_count, &ctx->buzz_last_ds4[b]);
        }
        ctx->buzz_last_ds4[b].timestamp = now_us;
        vpad_slot_set_party_bits(slot, ctx->buzz_last_masks[b]);
        if (vpad_send_data_slot(slot, &ctx->buzz_last_ds4[b]) == -2) {
            ctx->buzz_vpad_slots[b] = -1;
        }
    }
}

static void handle_pad_input_and_send_slot(UsbSlotCtx* ctx, const OrbisPadData* ds4) {
    OrbisPadData out_ds4 = *ds4;

    if (ctx->vpad_slot >= 0 && vpad_slot_is_copilot(ctx->vpad_slot)) {
        const uint32_t cp_combo = DS4_BUTTON_L3 | DS4_BUTTON_R3 | DS4_BUTTON_OPTIONS;
        if ((out_ds4.buttons & cp_combo) == cp_combo) {
            if (!ctx->copilot_combo_latched) {
                ctx->copilot_combo_latched = true;
                vpad_cycle_copilot_target(ctx->vpad_slot);
            }
            out_ds4.buttons &= ~cp_combo;
        } else {
            ctx->copilot_combo_latched = false;
        }
    } else {
        ctx->copilot_combo_latched = false;
    }

    apply_remap_to_ds4(ctx->remap_rules, ctx->remap_rule_count, &out_ds4);
    apply_universal_shortcuts_slot(ctx, &out_ds4);

    if (g_daemon_config.quick_menu_battery && ctx->state.type == CONTROLLER_DUALSENSE && (out_ds4.buttons & DS4_BUTTON_PS)) {
        uint64_t now_ps = daemon_sys_time_us();
        if (ctx->ps_down_since_us == 0) {
            ctx->ps_down_since_us = now_ps;
            ctx->ps_quickmenu_notified = false;
        } else if (!ctx->ps_quickmenu_notified && (now_ps - ctx->ps_down_since_us) >= 450000ULL) {
            ctx->ps_quickmenu_notified = true;
            if (ctx->last_qm_notify_us == 0 || (now_ps - ctx->last_qm_notify_us) >= 6000000ULL) {
                ctx->last_qm_notify_us = now_ps;
                UsbDualSenseEntry uds[6];
                int cnt = usb_driver_get_dualsense_entries(uds, 6);
                if (cnt > 0) {
                    char msg[256];
                    int off = snprintf(msg, sizeof(msg), "MRL Pad's Battery:");
                    for (int u = 0; u < cnt && off < (int)sizeof(msg) - 48; u++) {
                        off += snprintf(msg + off, sizeof(msg) - off, "%s P%d%s %d%%%s",
                                        u > 0 ? " |" : "",
                                        uds[u].player_slot,
                                        uds[u].is_copilot ? "[Co]" : "",
                                        uds[u].battery_pct,
                                        uds[u].battery_charging ? " (Chg)" : " (USB)");
                    }
                    daemon_kernel_notify(msg);
                }
            }
        }
    } else if (!(out_ds4.buttons & DS4_BUTTON_PS)) {
        ctx->ps_down_since_us = 0;
        ctx->ps_quickmenu_notified = false;
    }

    ctx->last_ds4 = out_ds4;
    if (ctx->vpad_slot >= 0) {
        if (vpad_send_data_slot(ctx->vpad_slot, &out_ds4) == -2) {
            ctx->vpad_slot = -1;
        }
    }
}

static void poll_usb_slot(UsbSlotCtx* ctx, uint64_t now_us, int active_usb_count) {
    if (!ctx || !ctx->state.connected || ctx->dev_handle == NULL) return;

    // 1. Complete deferred virtual pad opens (respecting SceLoginMgr settle guard)
    if (ctx->state.type == CONTROLLER_DUALSENSE && ctx->has_bt_mac) {
        uint64_t mac_be = 0;
        for (int k = 0; k < 6; k++) {
            mac_be = (mac_be << 8) | ((ctx->bt_mac >> (8 * k)) & 0xFFULL);
        }
        if (bt_driver_has_connected_address(ctx->bt_mac, mac_be)) {
            daemon_log(LOG_LEVEL_INFO, "DualSense USB (MAC 0x%llX) became active via Bluetooth — releasing USB slot",
                       (unsigned long long)ctx->bt_mac);
            close_slot(ctx);
            return;
        }
    }

    if (ctx->state.type == CONTROLLER_BUZZ) {
        /*
         * A handset earns a virtual pad by pressing something.
         *
         * The old rule walked the handsets in order and stopped at the first
         * one without a slot: handset 1 always got a pad whether or not it was
         * alive, handset 2 waited for handset 1 to be confirmed or for 12
         * seconds, handset 3 for 24, handset 4 for 36. With flat batteries in
         * the first handsets that is fatal -- the profile picker on screen
         * belongs to a handset that cannot answer it, the live handset is stuck
         * behind a queue it cannot advance, and two of the console's four pad
         * slots are spent on handsets that are not there.
         *
         * Pressing any button on any handset now opens that handset's pad at
         * once, in any order, which is what the hub does on a PC. If nobody
         * touches anything for three seconds, handset 1 gets a pad anyway so an
         * idle hub still shows up. One open per pass keeps the pickers from
         * stacking.
         */
        for (int b = 0; b < BUZZ_MAX_CONTROLLERS; b++) {
            if (ctx->buzz_vpad_slots[b] >= 0) continue;

            /*
             * Only a handset that presses something gets a pad. The idle seed
             * that used to hand handset 1 a pad after three seconds spent the
             * account that launches games on a handset with a flat battery:
             * the live handset then landed on the next account along, and
             * nothing bound to that account is visible to a running game.
             */
            /*
             * A press is remembered until it gets its pad. The open is refused
             * for 1.5 s after any other pad opens while the console settles; a
             * quick tap in that window used to be lost, so the second handset
             * looked dead until it was pressed again at the right moment.
             */
            if (ctx->buzz_last_masks[b] == 0 && !(ctx->buzz_wants_pad & (1u << b))) continue;

            // The first handset opens the hub's pad; the rest ride on it (see vpad_slot_open_dev_ex).
            if (vpad_slot_open_dev_ex(VPAD_SOURCE_USB, buzz_slot_device_key_ex(ctx->state.vid, ctx->state.pid, ctx->bus_num, ctx->dev_addr, b), true, &ctx->buzz_vpad_slots[b]) == 0 &&
                ctx->buzz_vpad_slots[b] >= 0) {
                ctx->buzz_wants_pad &= (uint8_t)~(1u << b);
                ctx->buzz_last_ds4[b].timestamp = now_us;
                vpad_send_data_slot(ctx->buzz_vpad_slots[b], &ctx->buzz_last_ds4[b]);
                daemon_log(LOG_LEVEL_INFO, "Sony Buzz! Buzzer %d opened on Virtual Slot %d (pressed)",
                           b + 1, ctx->buzz_vpad_slots[b]);
                write_status_file();
            }
            break;
        }
    } else if (ctx->vpad_slot < 0) {
        if (vpad_slot_open_dev(VPAD_SOURCE_USB, ctx->device_key, &ctx->vpad_slot) == 0 && ctx->vpad_slot >= 0) {
            vpad_send_data_slot(ctx->vpad_slot, &ctx->last_ds4);
            write_status_file();
        }
    }

    // Periodic animated lightbar heartbeat for wired DualSense
    if (ctx->state.type == CONTROLLER_DUALSENSE) {
        int cur_lb = g_daemon_config.dualsense_lightbar_mode;
        bool anim = (cur_lb == 2 || cur_lb == 3 || cur_lb == 4 || cur_lb == 7 ||
                     (cur_lb == 5 && ctx->ds_battery_status == 1));
        bool trig_changed = (cur_lb == 6) &&
                            ((ctx->last_l2 > ctx->last_sent_l2 ? ctx->last_l2 - ctx->last_sent_l2 : ctx->last_sent_l2 - ctx->last_l2) >= 8 ||
                             (ctx->last_r2 > ctx->last_sent_r2 ? ctx->last_r2 - ctx->last_sent_r2 : ctx->last_sent_r2 - ctx->last_r2) >= 8);
        uint64_t interval = !ctx->ds_usb_init_out ? 20000ULL : (anim ? 50000ULL : (trig_changed ? 30000ULL : 2500000ULL));
        if ((now_us - ctx->last_ds_output_us) >= interval) {
            ctx->last_sent_l2 = ctx->last_l2;
            ctx->last_sent_r2 = ctx->last_r2;
            dualsense_usb_send_output(ctx, ctx->last_large, ctx->last_small, ctx->last_color);
        }
    }

    // 2. Read Interrupt IN report
    uint8_t rx[128];
    memset(rx, 0, sizeof(rx));
    int transferred = 0;
    int read_len = sizeof(rx);
    if (ctx->state.type == CONTROLLER_XBOX360) {
        read_len = (ctx->state.wMaxPacketSize >= 20 && ctx->state.wMaxPacketSize <= 64) ? ctx->state.wMaxPacketSize : 32;
    } else if (ctx->state.type == CONTROLLER_BUZZ) {
        read_len = (ctx->state.wMaxPacketSize >= 5 && ctx->state.wMaxPacketSize <= 64) ? ctx->state.wMaxPacketSize : 8;
    } else if (ctx->state.type == CONTROLLER_DUALSENSE ||
               ctx->state.type == CONTROLLER_DS4 ||
               ctx->state.type == CONTROLLER_DS3 ||
               ctx->state.type == CONTROLLER_STADIA ||
               ctx->state.type == CONTROLLER_SWITCH_PRO ||
               ctx->state.type == CONTROLLER_SWITCH) {
        read_len = 64;
    } else if (ctx->state.type == CONTROLLER_GENERIC_HID) {
        read_len = (ctx->state.wMaxPacketSize > 0 && ctx->state.wMaxPacketSize <= 64) ? ctx->state.wMaxPacketSize : 64;
    }

    bool busy_multipad = (active_usb_count > 1 || bt_driver_connected_count() > 0);
    int poll_timeout_ms = busy_multipad
        ? ((ctx->state.bInterval > 0 && ctx->state.bInterval < 4) ? 1 : 2)
        : ((ctx->state.type == CONTROLLER_XBOXONE || (ctx->state.bInterval > 0 && ctx->state.bInterval < 4)) ? 8 : 16);

    uint64_t xfer_start_us = daemon_sys_time_us();
    int ret = p_sceUsbdInterruptTransfer(ctx->dev_handle, (uint8_t)ctx->state.endpoint_in, rx, read_len, &transferred, poll_timeout_ms);
    uint64_t xfer_dur_us = daemon_sys_time_us() - xfer_start_us;

    if (ret == 0) {
        ctx->consecutive_disconnects = 0;
    }

    bool is_high_polling = (ctx->state.bInterval > 0 && ctx->state.bInterval < 4);
    bool should_drain = (is_high_polling || ctx->state.type == CONTROLLER_XBOXONE || ctx->state.type == CONTROLLER_DUALSENSE);
    if (ret == 0 && should_drain && xfer_dur_us < 2000ULL &&
        ((ctx->state.type == CONTROLLER_XBOX360 && transferred >= 14) ||
         (ctx->state.type == CONTROLLER_XBOXONE && transferred >= 4) ||
         (ctx->state.type == CONTROLLER_DUALSENSE && transferred >= 64))) {
        uint8_t next_rx[128];
        int next_transferred = 0;
        int drain_count = 0;
        int max_drain = is_high_polling ? 4 : 6;
        uint8_t xone_burst_btn_low = (ctx->state.type == CONTROLLER_XBOXONE && rx[0] == XBOXONE_REPORT_INPUT && transferred >= 5) ? rx[4] : 0;
        uint8_t xone_burst_btn_high = (ctx->state.type == CONTROLLER_XBOXONE && rx[0] == XBOXONE_REPORT_INPUT && transferred >= 6) ? rx[5] : 0;
        while (drain_count < max_drain) {
            uint64_t d_start = daemon_sys_time_us();
            int drain_ret = p_sceUsbdInterruptTransfer(ctx->dev_handle, (uint8_t)ctx->state.endpoint_in, next_rx, read_len, &next_transferred, 1);
            uint64_t d_dur = daemon_sys_time_us() - d_start;
            if (drain_ret == 0 && next_transferred > 0) {
                if (ctx->state.type == CONTROLLER_XBOX360) {
                    if (ctx->state.is_wireless) {
                        if (next_transferred >= 24 && next_rx[1] == 0x01 && next_rx[4] == XBOX360_REPORT_INPUT) {
                            memcpy(rx, next_rx, (size_t)next_transferred);
                            transferred = next_transferred;
                        } else {
                            if (next_rx[0] & 0x08) ctx->x360_wireless_present = (next_rx[1] & 0x80) ? 1 : 0;
                            if (!(transferred >= 24 && rx[1] == 0x01 && rx[4] == XBOX360_REPORT_INPUT)) {
                                memcpy(rx, next_rx, (size_t)next_transferred);
                                transferred = next_transferred;
                            }
                        }
                    } else if (next_transferred >= 14) {
                        memcpy(rx, next_rx, (size_t)next_transferred);
                        transferred = next_transferred;
                    }
                } else if (ctx->state.type == CONTROLLER_XBOXONE) {
                    if (next_rx[0] == XBOXONE_REPORT_INPUT && next_transferred >= 6) {
                        xone_burst_btn_low |= next_rx[4];
                        xone_burst_btn_high |= next_rx[5];
                        memcpy(rx, next_rx, (size_t)next_transferred);
                        transferred = next_transferred;
                    } else if (next_rx[0] == XBOXONE_REPORT_GUIDE) {
                        if ((next_rx[1] & 0x10) || (next_rx[1] & 0x01)) {
                            uint8_t ack_pkt[13] = { 0x01, 0x20, next_rx[2], 0x09, 0x00, 0x07, 0x20, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00 };
                            send_gip_ack_slot(ctx, ack_pkt, sizeof(ack_pkt));
                        }
                        uint8_t gval = (next_transferred >= 5) ? next_rx[4] : next_rx[3];
                        ctx->xboxone_guide = (gval & 0x01) ? 1 : 0;
                        if (!(rx[0] == XBOXONE_REPORT_INPUT && transferred >= 6)) {
                            memcpy(rx, next_rx, (size_t)next_transferred);
                            transferred = next_transferred;
                        }
                    } else {
                        if (next_transferred >= 3 && ((next_rx[1] & 0x10) || (next_rx[1] & 0x01))) {
                            uint8_t ack_pkt[13] = { 0x01, 0x20, next_rx[2], 0x09, 0x00, next_rx[0], 0x20, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00 };
                            send_gip_ack_slot(ctx, ack_pkt, sizeof(ack_pkt));
                        }
                        if (next_rx[0] == 0x02) send_gip_announce_response_slot(ctx);
                        if (!(rx[0] == XBOXONE_REPORT_INPUT && transferred >= 6)) {
                            memcpy(rx, next_rx, (size_t)next_transferred);
                            transferred = next_transferred;
                        }
                    }
                } else if (ctx->state.type == CONTROLLER_DUALSENSE) {
                    if (next_rx[0] == 0x01 && next_transferred >= 64) {
                        memcpy(rx, next_rx, (size_t)next_transferred);
                        transferred = next_transferred;
                    }
                }
                drain_count++;
                if (d_dur >= 400ULL) break;
            } else {
                break;
            }
        }
        if (ctx->state.type == CONTROLLER_XBOXONE && rx[0] == XBOXONE_REPORT_INPUT && transferred >= 6) {
            rx[4] |= xone_burst_btn_low;
            rx[5] |= xone_burst_btn_high;
        }
    }

    if (ret == 0 && transferred > 0) {
        ctx->consecutive_disconnects = 0;
        ctx->consecutive_transfer_errors = 0;
        ctx->consecutive_timeouts = 0;
        if (!ctx->logged_first_report) {
            daemon_log(LOG_LEVEL_INFO, "USB first input report received (%d bytes) from %s",
                       transferred, controller_type_to_str(ctx->state.type));
            ctx->logged_first_report = 1;
        }

        OrbisPadData ds4;
        memset(&ds4, 0, sizeof(ds4));
        s_trans_cfg.stick_deadzone = g_daemon_config.stick_deadzone;
        s_trans_cfg.trigger_threshold = g_daemon_config.trigger_threshold;

        if (ctx->state.type == CONTROLLER_SWITCH || ctx->state.type == CONTROLLER_SWITCH_PRO) {
            s_trans_cfg.swap_ab = (g_daemon_config.switch_positional == 0);
            s_trans_cfg.swap_xy = (g_daemon_config.switch_positional == 0);
            s_trans_cfg.invert_left_y = 0;
            s_trans_cfg.invert_right_y = 0;
        } else {
            s_trans_cfg.swap_ab = 0;
            s_trans_cfg.swap_xy = 0;
            s_trans_cfg.invert_left_y = 1;
            s_trans_cfg.invert_right_y = 1;
        }

        if (ctx->state.type == CONTROLLER_XBOX360 && transferred >= 14) {
            if (ctx->logged_x360_report < 5) {
                daemon_log(LOG_LEVEL_INFO, "Xbox 360 report [%d bytes, wireless=%d]: rx[0]=0x%02X rx[1]=0x%02X rx[2]=0x%02X rx[3]=0x%02X",
                           transferred, ctx->state.is_wireless, rx[0], rx[1], rx[2], rx[3]);
                ctx->logged_x360_report++;
            }
            const Xbox360Report* x360 = NULL;
            Xbox360Report temp_report;
            if (ctx->state.is_wireless) {
                if (rx[0] & 0x08) {
                    int pad_present = (rx[1] & 0x80) ? 1 : 0;
                    if (pad_present != ctx->x360_wireless_present) {
                        ctx->x360_wireless_present = pad_present;
                        daemon_log(LOG_LEVEL_INFO, "Xbox 360 Wireless pad %s (slot %d, flags=0x%02X)",
                                   pad_present ? "Connected" : "Disconnected / Idle", rx[0] & 0x03, rx[1]);
                        if (!pad_present) {
                            memset(&ds4, 0, sizeof(ds4));
                            ds4.leftStick.x = 128; ds4.leftStick.y = 128;
                            ds4.rightStick.x = 128; ds4.rightStick.y = 128;
                            handle_pad_input_and_send_slot(ctx, &ds4);
                        }
                    }
                }
                if (transferred >= 24 && rx[1] == 0x01 && rx[4] == XBOX360_REPORT_INPUT) {
                    x360 = (const Xbox360Report*)(&rx[4]);
                }
            } else if (!ctx->state.is_wireless && rx[0] == XBOX360_REPORT_INPUT) {
                if (transferred < (int)sizeof(Xbox360Report)) {
                    memset(&temp_report, 0, sizeof(temp_report));
                    memcpy(&temp_report, rx, (size_t)transferred);
                    x360 = &temp_report;
                } else {
                    x360 = (const Xbox360Report*)rx;
                }
            } else if (transferred >= 24 && rx[1] == 0x01 && rx[4] == XBOX360_REPORT_INPUT) {
                x360 = (const Xbox360Report*)(&rx[4]);
            }
            if (x360 != NULL) {
                translator_convert(x360, &ds4, &s_trans_cfg);
                int guide_pressed = (x360->buttons_high & XBOX360_GUIDE) ? 1 : 0;
                if (guide_pressed != ctx->last_guide_pressed) {
                    ctx->last_guide_pressed = guide_pressed;
                }
                if (guide_pressed) ds4.buttons |= get_guide_button_mask();
                handle_pad_input_and_send_slot(ctx, &ds4);
            }
        } else if (ctx->state.type == CONTROLLER_XBOXONE && transferred >= 4) {
            if (rx[0] == XBOXONE_REPORT_INPUT && transferred >= 14) {
                XboxOneReport xone_padded;
                const XboxOneReport* xone_ptr = (const XboxOneReport*)rx;
                if (transferred < (int)sizeof(XboxOneReport)) {
                    memset(&xone_padded, 0, sizeof(xone_padded));
                    memcpy(&xone_padded, rx, (size_t)transferred);
                    xone_ptr = &xone_padded;
                }
                translator_convert_xboxone(xone_ptr, &ds4, &s_trans_cfg);
                if (ctx->xboxone_guide) ds4.buttons |= get_guide_button_mask();
                handle_pad_input_and_send_slot(ctx, &ds4);
            } else if (rx[0] == XBOXONE_REPORT_GUIDE) {
                if ((rx[1] & 0x10) || (rx[1] & 0x01)) {
                    uint8_t ack_pkt[13] = { 0x01, 0x20, rx[2], 0x09, 0x00, 0x07, 0x20, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00 };
                    send_gip_ack_slot(ctx, ack_pkt, sizeof(ack_pkt));
                }
                uint8_t gval = (transferred >= 5) ? rx[4] : rx[3];
                ctx->xboxone_guide = (gval & 0x01) ? 1 : 0;
                uint32_t gmask = get_guide_button_mask();
                ctx->last_ds4.buttons &= ~gmask;
                if (ctx->xboxone_guide) ctx->last_ds4.buttons |= gmask;
                ctx->last_ds4.timestamp = daemon_sys_time_us();
                if (ctx->vpad_slot >= 0) {
                    if (vpad_send_data_slot(ctx->vpad_slot, &ctx->last_ds4) == -2) ctx->vpad_slot = -1;
                }
            } else {
                if (transferred >= 3 && ((rx[1] & 0x10) || (rx[1] & 0x01))) {
                    uint8_t ack_pkt[13] = { 0x01, 0x20, rx[2], 0x09, 0x00, rx[0], 0x20, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00 };
                    send_gip_ack_slot(ctx, ack_pkt, sizeof(ack_pkt));
                }
                if (rx[0] == 0x02) send_gip_announce_response_slot(ctx);
            }
        } else if (ctx->state.type == CONTROLLER_DUALSENSE && rx[0] == 0x01 && transferred >= 12) {
            DualSenseReport ds_pkt;
            const DualSenseReport* ds_ptr = (const DualSenseReport*)rx;
            if (transferred < (int)sizeof(DualSenseReport)) {
                memset(&ds_pkt, 0, sizeof(ds_pkt));
                memcpy(&ds_pkt, rx, (size_t)transferred);
                ds_ptr = &ds_pkt;
            }
            ctx->last_l2 = ds_ptr->left_trigger;
            ctx->last_r2 = ds_ptr->right_trigger;
            if (transferred >= 54) {
                uint8_t raw_bat = ds_ptr->status[0] & 0x0F;
                uint8_t bat_st = (ds_ptr->status[0] >> 4) & 0x0F;
                uint8_t bat_pct = (bat_st == 2) ? 100 : (raw_bat < 10 ? (uint8_t)(raw_bat * 10 + 5) : 100);
                ctx->ds_battery_pct = bat_pct;
                ctx->ds_battery_status = bat_st;
                if ((int)bat_pct != ctx->last_logged_ds_batt || bat_st != ctx->last_logged_ds_batt_st) {
                    ctx->last_logged_ds_batt = (int)bat_pct;
                    ctx->last_logged_ds_batt_st = bat_st;
                    write_status_file();
                }
            }
            translator_convert_dualsense(ds_ptr, &ds4, &s_trans_cfg);
            if (g_daemon_config.dualsense_mute_action == 1 && (ds_ptr->buttons[2] & 0x04)) {
                ds4.buttons |= DS4_BUTTON_TOUCHPAD;
            }
            handle_pad_input_and_send_slot(ctx, &ds4);
        } else if (ctx->state.type == CONTROLLER_SWITCH && transferred >= (int)sizeof(SwitchInputOnlyReport)) {
            translator_convert_switch((const SwitchInputOnlyReport*)rx, &ds4, &s_trans_cfg);
            const SwitchInputOnlyReport* sw = (const SwitchInputOnlyReport*)rx;
            if (sw->buttons1 & SWITCH_BTN_HOME) ds4.buttons |= get_guide_button_mask();
            handle_pad_input_and_send_slot(ctx, &ds4);
        } else if (ctx->state.type == CONTROLLER_SWITCH_PRO && transferred >= (int)sizeof(SwitchInputOnlyReport)) {
            if (rx[0] == 0x30 || rx[0] == 0x21 || rx[0] == 0x31) {
                if (transferred >= 12) {
                    SwitchFullReport sw_pkt;
                    const SwitchFullReport* sw_ptr = (const SwitchFullReport*)rx;
                    if (transferred < (int)sizeof(SwitchFullReport) || rx[0] == 0x21) {
                        memset(&sw_pkt, 0, sizeof(sw_pkt));
                        memcpy(&sw_pkt, rx, transferred < (int)sizeof(sw_pkt) ? (size_t)transferred : sizeof(sw_pkt));
                        if (transferred < 25 || rx[0] == 0x21) memset(sw_pkt.imu_data, 0, sizeof(sw_pkt.imu_data));
                        sw_ptr = &sw_pkt;
                    }
                    translator_convert_switch_pro(sw_ptr, &ds4, &s_trans_cfg);
                    handle_pad_input_and_send_slot(ctx, &ds4);
                }
            } else if (rx[0] == 0x3F && transferred >= (int)sizeof(SwitchSimpleReport)) {
                const SwitchSimpleReport* simple = (const SwitchSimpleReport*)rx;
                SwitchInputOnlyReport sw_fallback;
                sw_fallback.buttons0 = simple->buttons0;
                sw_fallback.buttons1 = simple->buttons1;
                sw_fallback.hat = simple->hat;
                sw_fallback.left_stick_x = (uint8_t)(simple->left_stick_x >> 8);
                sw_fallback.left_stick_y = (uint8_t)(simple->left_stick_y >> 8);
                sw_fallback.right_stick_x = (uint8_t)(simple->right_stick_x >> 8);
                sw_fallback.right_stick_y = (uint8_t)(simple->right_stick_y >> 8);
                translator_convert_switch(&sw_fallback, &ds4, &s_trans_cfg);
                if (sw_fallback.buttons1 & SWITCH_BTN_HOME) ds4.buttons |= get_guide_button_mask();
                handle_pad_input_and_send_slot(ctx, &ds4);
            } else if (transferred >= (int)sizeof(SwitchInputOnlyReport) && rx[0] != 0x81) {
                translator_convert_switch((const SwitchInputOnlyReport*)rx, &ds4, &s_trans_cfg);
                const SwitchInputOnlyReport* sw = (const SwitchInputOnlyReport*)rx;
                if (sw->buttons1 & SWITCH_BTN_HOME) ds4.buttons |= get_guide_button_mask();
                handle_pad_input_and_send_slot(ctx, &ds4);
            }
        } else if (ctx->state.type == CONTROLLER_DS3 && transferred >= 10) {
            DS3Report ds3_pkt;
            const DS3Report* ds3_report = NULL;
            if (rx[0] == 0x01 && transferred >= (int)sizeof(DS3Report)) {
                ds3_report = (const DS3Report*)rx;
            } else if (rx[0] == 0x01) {
                memset(&ds3_pkt, 0, sizeof(ds3_pkt));
                memcpy(&ds3_pkt, rx, transferred < (int)sizeof(ds3_pkt) ? (size_t)transferred : sizeof(ds3_pkt));
                if (transferred < 20) {
                    if (ds3_pkt.buttons2 & (1 << 0)) ds3_pkt.pressure_l2 = 0xFF;
                    if (ds3_pkt.buttons2 & (1 << 1)) ds3_pkt.pressure_r2 = 0xFF;
                }
                ds3_report = &ds3_pkt;
            }
            if (ds3_report) {
                translator_convert_ds3(ds3_report, &ds4, &s_trans_cfg);
                handle_pad_input_and_send_slot(ctx, &ds4);
            }
        } else if (ctx->state.type == CONTROLLER_STADIA && transferred >= 9) {
            const StadiaInputReport* stadia = NULL;
            StadiaInputReport temp_report;
            if (rx[0] == STADIA_REPORT_ID_INPUT && transferred >= (int)sizeof(StadiaInputReport)) {
                stadia = (const StadiaInputReport*)rx;
            } else if (rx[0] == STADIA_REPORT_ID_INPUT) {
                memset(&temp_report, 0, sizeof(temp_report));
                int copy_len = transferred > (int)sizeof(StadiaInputReport) ? (int)sizeof(StadiaInputReport) : transferred;
                memcpy(&temp_report, rx, (size_t)copy_len);
                stadia = &temp_report;
            } else if (transferred >= 9) {
                memset(&temp_report, 0, sizeof(temp_report));
                temp_report.report_id = STADIA_REPORT_ID_INPUT;
                int copy_len = transferred > (int)(sizeof(StadiaInputReport) - 1) ? (int)(sizeof(StadiaInputReport) - 1) : transferred;
                memcpy(&temp_report.dpad, rx, (size_t)copy_len);
                stadia = &temp_report;
            }
            if (stadia) {
                translator_convert_stadia(stadia, &ds4, &s_trans_cfg);
                handle_pad_input_and_send_slot(ctx, &ds4);
            }
        } else if (ctx->state.type == CONTROLLER_DS4 && transferred >= 10) {
            DS4Report ds4_pkt;
            const DS4Report* ds4_report = NULL;
            if (rx[0] == 0x01 && transferred >= (int)sizeof(DS4Report)) {
                ds4_report = (const DS4Report*)rx;
            } else if (rx[0] == 0x01) {
                memset(&ds4_pkt, 0, sizeof(ds4_pkt));
                memcpy(&ds4_pkt, rx, transferred < (int)sizeof(ds4_pkt) ? (size_t)transferred : sizeof(ds4_pkt));
                ds4_report = &ds4_pkt;
            }
            if (ds4_report) {
                translator_convert_ds4(ds4_report, &ds4, &s_trans_cfg);
                handle_pad_input_and_send_slot(ctx, &ds4);
            }
        } else if (ctx->state.type == CONTROLLER_BUZZ && transferred >= 5) {
            uint8_t masks[BUZZ_MAX_CONTROLLERS];
            if (buzz_decode_report(rx, transferred, masks)) {
                /*
                 * The hubs do not all speak the same dialect, and nothing here
                 * ever showed what arrives on the wire. Dump the first few
                 * packets and then every packet whose decode changes, capped,
                 * so a hub that decodes to nothing can be read off the log:
                 * the raw bytes next to the four handset masks they produced.
                 */
                if (ctx->logged_buzz_report < 40) {
                    char hex[3 * 24 + 1];
                    int n = transferred < 24 ? transferred : 24;
                    int o = 0;
                    for (int i = 0; i < n && o < (int)sizeof(hex) - 3; i++) {
                        o += snprintf(hex + o, sizeof(hex) - o, "%02X ", rx[i]);
                    }
                    hex[o > 0 ? o - 1 : 0] = '\0';
                    bool changed_now = (memcmp(ctx->buzz_last_masks, masks, sizeof(masks)) != 0);
                    if (ctx->logged_buzz_report < 8 || changed_now) {
                        ctx->logged_buzz_report++;
                        daemon_log(LOG_LEVEL_INFO,
                                   "Buzz! raw report (%d bytes): %s -> handsets %02X %02X %02X %02X  [slots %d %d %d %d]",
                                   transferred, hex,
                                   masks[0], masks[1], masks[2], masks[3],
                                   ctx->buzz_vpad_slots[0], ctx->buzz_vpad_slots[1],
                                   ctx->buzz_vpad_slots[2], ctx->buzz_vpad_slots[3]);
                    }
                }
                bool changed = (memcmp(ctx->buzz_last_masks, masks, sizeof(ctx->buzz_last_masks)) != 0);
                memcpy(ctx->buzz_last_masks, masks, sizeof(ctx->buzz_last_masks));
                for (int b = 0; b < BUZZ_MAX_CONTROLLERS; b++) {
                    if (masks[b] != 0 && ctx->buzz_vpad_slots[b] < 0) {
                        ctx->buzz_wants_pad |= (uint8_t)(1u << b);
                    }
                }
                buzz_send_state_all_slot(ctx, daemon_sys_time_us(), true);
                if (!ctx->buzz_leds_primed) {
                    ctx->buzz_leds_primed = 1;
                    buzz_send_leds(ctx->dev_handle, ctx->claimed_interface, ctx->buzz_leds);
                    daemon_log(LOG_LEVEL_INFO, "Sony Buzz! hub answered — handset lamps written");
                }
                if (changed) {
                    // Light up active buzzer's handset LED on press & immediately refresh live tester status
                    for (int b = 0; b < BUZZ_MAX_CONTROLLERS; b++) {
                        ctx->buzz_leds[b] = (masks[b] != 0) ? 1 : 0;
                    }
                    if (!masks[0] && !masks[1] && !masks[2] && !masks[3]) {
                        for (int b = 0; b < BUZZ_MAX_CONTROLLERS; b++) ctx->buzz_leds[b] = 1;
                    }
                    buzz_send_leds(ctx->dev_handle, ctx->claimed_interface, ctx->buzz_leds);
                    write_status_file();
                }
            }
        } else if (ctx->state.type == CONTROLLER_GENERIC_HID && transferred > 0) {
            if (generic_hid_parse_report(rx, transferred, &ds4, &s_trans_cfg)) {
                handle_pad_input_and_send_slot(ctx, &ds4);
            }
        }
    } else {
        if (ret == 0x80240004 || ret == -4) {
            /*
             * Rest Mode and a real unplug both land here, and so does a device
             * that merely refused a transfer. Closing on the first one is what
             * put the Buzz! hub in a claim/drop loop. Ask the bus: if the
             * device is still enumerated, clear the endpoint and keep it.
             */
            if (is_slot_device_present_on_bus(ctx)) {
                ctx->consecutive_disconnects++;
                if (ctx->consecutive_disconnects < 5) {
                    if (p_sceUsbdClearHalt && ctx->state.endpoint_in) {
                        p_sceUsbdClearHalt(ctx->dev_handle, ctx->state.endpoint_in);
                    }
                    daemon_log(LOG_LEVEL_INFO, "USB transfer returned 0x%08X but device is still on the bus (strike %d/5) — clearing endpoint 0x%02X and holding the slot",
                               ret, ctx->consecutive_disconnects, ctx->state.endpoint_in);
                    return;
                }
            }
            daemon_log(LOG_LEVEL_INFO, "USB controller removed or system entering Rest Mode (ret=0x%08X) — releasing immediately", ret);
            close_slot(ctx);
            return;
        }

        if (p_sceUsbdCheckConnected != NULL && p_sceUsbdCheckConnected(ctx->dev_handle) != 0) {
            ctx->consecutive_disconnects++;
            if (ctx->consecutive_disconnects >= 3) {
                daemon_log(LOG_LEVEL_INFO, "USB controller disconnect confirmed via CheckConnected (ret=0x%08X)", ret);
                close_slot(ctx);
                return;
            }
        } else {
            ctx->consecutive_disconnects = 0;
        }

        if (ret == 0x80240007 || ret == -7) {
            ctx->consecutive_timeouts++;
            if (ctx->consecutive_timeouts >= 30) {
                if (!is_slot_device_present_on_bus(ctx)) {
                    daemon_log(LOG_LEVEL_INFO, "USB controller physical disconnect confirmed (device gone from bus)");
                    close_slot(ctx);
                    return;
                }
                ctx->consecutive_timeouts = 0;
            }

            if (ctx->state.type == CONTROLLER_BUZZ) {
                buzz_send_state_all_slot(ctx, daemon_sys_time_us(), true);
            } else if (ctx->last_ds4.connected && ctx->vpad_slot >= 0 && vpad_slot_is_active(ctx->vpad_slot)) {
                uint64_t now_to = daemon_sys_time_us();
                update_deferred_share_keepalive_slot(ctx, now_to);
                ctx->last_ds4.timestamp = now_to;
                if (vpad_send_data_slot(ctx->vpad_slot, &ctx->last_ds4) == -2) ctx->vpad_slot = -1;
            }
        } else if (ret != 0) {
            ctx->consecutive_transfer_errors++;
            int is_ep_error = (ret == 0x80240009 || ret == 0x802400FF);
            if (is_ep_error && p_sceUsbdClearHalt &&
                (ctx->consecutive_transfer_errors == 1 || ctx->consecutive_transfer_errors % 10 == 0)) {
                if (!(ctx->state.type == CONTROLLER_GENERIC_HID && ctx->state.vid == 0x046D)) {
                    p_sceUsbdClearHalt(ctx->dev_handle, (uint8_t)ctx->state.endpoint_in);
                    daemon_sys_usleep(10000);
                }
            }

            int max_allowed_errors = 100;
            if (ctx->state.type == CONTROLLER_GENERIC_HID) max_allowed_errors = 250;
            else if (ctx->state.type == CONTROLLER_DS4) max_allowed_errors = 25;

            if (ctx->consecutive_transfer_errors >= max_allowed_errors) {
                daemon_log(LOG_LEVEL_INFO, "Closing USB controller after persistent transfer failure (ret=0x%08X, errs=%d)",
                           ret, ctx->consecutive_transfer_errors);
                close_slot(ctx);
            } else {
                if (ctx->consecutive_transfer_errors >= 3) {
                    ctx->last_ds4.buttons = 0;
                    ctx->last_ds4.analogButtons.l2 = 0;
                    ctx->last_ds4.analogButtons.r2 = 0;
                    ctx->last_ds4.leftStick.x = 128; ctx->last_ds4.leftStick.y = 128;
                    ctx->last_ds4.rightStick.x = 128; ctx->last_ds4.rightStick.y = 128;
                    memset(ctx->buzz_last_masks, 0, sizeof(ctx->buzz_last_masks));
                }
                if (ctx->state.type == CONTROLLER_BUZZ) {
                    buzz_send_state_all_slot(ctx, daemon_sys_time_us(), ctx->consecutive_transfer_errors >= 3);
                } else if (ctx->last_ds4.connected && ctx->vpad_slot >= 0 && vpad_slot_is_active(ctx->vpad_slot)) {
                    uint64_t now_err = daemon_sys_time_us();
                    update_deferred_share_keepalive_slot(ctx, now_err);
                    ctx->last_ds4.timestamp = now_err;
                    if (vpad_send_data_slot(ctx->vpad_slot, &ctx->last_ds4) == -2) ctx->vpad_slot = -1;
                }
            }
        }
    }
}

void usb_driver_poll_step(void) {
    uint64_t now_us = daemon_sys_time_us();

    // Scan periodically (every 1.5s) even while USB controllers are connected so 2nd..6th USB pads hotplug cleanly
    int active_cnt = usb_driver_active_count();
    if (active_cnt < USB_MAX_SLOTS && (now_us - s_last_rescan_us >= 1500000ULL)) {
        s_last_rescan_us = now_us;
        scan_and_open();
        active_cnt = usb_driver_active_count();
    }

    for (int i = 0; i < USB_MAX_SLOTS; i++) {
        if (s_usb_slots[i].state.connected) {
            poll_usb_slot(&s_usb_slots[i], daemon_sys_time_us(), active_cnt);
        }
    }
    usb_sync_legacy_state();
}

void usb_driver_shutdown(void) {
    for (int i = 0; i < USB_MAX_SLOTS; i++) {
        close_slot(&s_usb_slots[i]);
    }
    if (p_sceUsbdExit) {
        p_sceUsbdExit();
    }
}

bool usb_driver_is_connected(void) {
    return usb_driver_active_count() > 0;
}
