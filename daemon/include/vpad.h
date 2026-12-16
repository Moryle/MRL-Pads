#ifndef VPAD_H
#define VPAD_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "ds4.h"

#ifndef CONFIG_MODE_DEFINED
#define CONFIG_MODE_DEFINED
typedef enum {
    CONFIG_MODE_AUTO = 0,       // Merge if 1 user, Secondary if >= 2 users
    CONFIG_MODE_MERGE,          // Force Player 1 (Merge)
    CONFIG_MODE_SECONDARY       // Force Player 2 (Secondary)
} ConfigMode;
#endif

#define VPAD_MAX_SLOTS 12

typedef enum {
    VPAD_SOURCE_NONE = 0,
    VPAD_SOURCE_USB,
    VPAD_SOURCE_BT
} VPadSource;

#ifdef __cplusplus
extern "C" {
#endif

// Multi-Slot Device Lifecycle
int  vpad_slot_open(VPadSource source, int *out_slot);
int  vpad_slot_open_dev(VPadSource source, uint64_t device_key, int *out_slot);
/*
 * party_handset: this slot is one handset of a multi-player hub (Buzz!). It is
 * added to the account in front, alongside whatever pad already has it, and
 * never shows "Who is using this controller?" -- so unplugging the hub takes
 * no account away from anyone. Which handset is which player reaches Buzz!
 * games through the party state file (vpad_poll_party_state), not accounts.
 */
int  vpad_slot_open_dev_ex(VPadSource source, uint64_t device_key, bool party_handset, int *out_slot);
void vpad_slot_close(int slot);
void vpad_slot_close_dev(VPadSource source, uint64_t device_key);
bool vpad_slot_is_active(int slot);
int  vpad_send_data_slot(int slot, const OrbisPadData *data);
void vpad_pulse_ps_button_slot(int slot);
void vpad_reactivate_slot(int slot);
int  vpad_get_assigned_slot_num(int slot);
const char* vpad_get_assigned_user_slot(int slot);
bool vpad_slot_is_user_confirmed(int slot);
int  vpad_get_confirmed_slot_count(void);
bool vpad_slot_is_copilot(int slot);
int  vpad_slot_get_copilot_target_player(int slot);
bool vpad_cycle_copilot_target(int slot);
int  vpad_total_active_count(void);

// Buzz! party state for PS2-emulated Buzz! games: see vpad.c, "party state file".
void vpad_slot_set_party_bits(int slot, uint8_t mask);
void vpad_poll_party_state(void);

// Subsystem Lifecycle (initializes / unloads PRXs)
int  vpad_init(void);
void vpad_shutdown(void);
bool vpad_is_active(void);

// Backwards-compatible single-pad helpers
int  vpad_bind_user(ConfigMode mode, int *out_slot, char *out_username, size_t username_len);
int  vpad_get_assigned_slot(void);
const char* vpad_get_assigned_user(void);
void vpad_check_user_rebind(ConfigMode mode);
void vpad_pulse_ps_button(void);
int  vpad_send_data(const OrbisPadData *data);

// Rumble / Vibration Callback & Polling
typedef void (*vpad_rumble_cb_t)(uint8_t large_motor, uint8_t small_motor);
typedef void (*vpad_slot_rumble_cb_t)(int slot, uint8_t large_motor, uint8_t small_motor, const uint8_t color[3]);
void vpad_set_rumble_callback(vpad_rumble_cb_t cb);
void vpad_set_slot_rumble_callback(vpad_slot_rumble_cb_t cb);
void vpad_poll_rumble(void);
void vpad_set_vibe_override(bool active, uint8_t lg, uint8_t sm);

#ifdef __cplusplus
}
#endif

#endif // VPAD_H
