#ifndef DAEMON_USB_DRIVER_H
#define DAEMON_USB_DRIVER_H

#include <stdint.h>
#include <stdbool.h>
#include "controller_detect.h"
#include "ds4.h"

typedef struct {
    bool connected;
    uint16_t vid;
    uint16_t pid;
    ControllerType type;
    int device_handle;
    int endpoint_in;
    int endpoint_out;
    bool is_wireless;
    uint8_t bInterval;
    uint16_t wMaxPacketSize;
} UsbControllerState;

typedef struct {
    bool connected;
    ControllerType type;
    uint16_t vid;
    uint16_t pid;
    const char* type_id;
    const char* name;
    int nbuttons;
    int player_slot;
    const char* user_name;
    int ps5_usb_count;
    int ps4_usb_count;
    int xbox_count;
    int buzz_count;
    int switch_count;
    int ps3_count;
    int hid_count;
    int buzz_slots[4];
    bool buzz_confirmed[4];
    char buzz_users[4][32];
    uint8_t buzz_masks[4];
} UsbStatusSummary;

extern UsbControllerState g_usb_state;

int  usb_driver_init(void);
void usb_driver_shutdown(void);
bool usb_driver_is_connected(void);
void usb_driver_poll_step(void);
void usb_driver_send_rumble(uint8_t large_motor, uint8_t small_motor);
void usb_driver_reload_remap(void);
void usb_driver_load_remap_for_bt(void);
void usb_driver_apply_bt_remap(OrbisPadData* ds4);
typedef struct {
    int player_slot;
    char user_name[64];
    bool user_confirmed;
    bool is_copilot;
    uint64_t mac;
    int battery_pct;
    bool battery_charging;
    bool extended_mode;
} UsbDualSenseEntry;

typedef struct {
    char kind[24];
    char name[64];
    char conn[12];
    uint16_t vid;
    uint16_t pid;
    int player_slot;
    char user_name[64];
    bool user_confirmed;
    bool is_copilot;
    uint64_t mac;
} UsbDeviceEntry;

void usb_driver_get_summary(UsbStatusSummary* out);
int  usb_driver_get_dualsense_entries(UsbDualSenseEntry* out, int max_entries);
int  usb_driver_get_device_entries(UsbDeviceEntry* out, int max_entries);
int  usb_driver_active_count(void);
void usb_driver_send_rumble_slot(int vpad_slot, uint8_t large_motor, uint8_t small_motor, const uint8_t color[3]);
void usb_driver_refresh_settings(void);

#endif // DAEMON_USB_DRIVER_H
