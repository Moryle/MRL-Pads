/*
 * MorylePad Daemon for PS4 (GoldHEN)
 * Configuration structures and INI loader
 */

#ifndef INI_PARSER_H
#define INI_PARSER_H

#include <stdint.h>

// Configuration file paths on PS4 (/data with /user/data fallback for FW 5.05)
#define MORYLEPAD_CONFIG_PATH               "/data/morylepad/morylepad.ini"
#define MORYLEPAD_CONFIG_PATH_USER          "/user/data/morylepad/morylepad.ini"
#define MORYLEFAMILY_CONFIG_PATH            "/data/morylefamily/morylefamily.ini"
#define MORYLEFAMILY_CONFIG_PATH_USER       "/user/data/morylefamily/morylefamily.ini"
#define ONEFAMILY_CONFIG_PATH               "/data/onefamily/onefamily.ini"
#define ONEFAMILY_CONFIG_PATH_USER          "/user/data/onefamily/onefamily.ini"
#define ONEFAMILY_LEGACY_CONFIG_PATH        "/data/GoldHEN/onefamily.ini"
#define ONEFAMILY_LEGACY_CONFIG_PATH_USER   "/user/data/GoldHEN/onefamily.ini"
#define XBOX_CONFIG_PATH                    "/data/GoldHEN/xbox_controller.ini"
#define XBOX_CONFIG_PATH_USER               "/user/data/GoldHEN/xbox_controller.ini"
#define ONEFAMILY_CONFIG_BUFFER_SIZE 4096
#define XBOX_CONFIG_BUFFER_SIZE 4096

// Mode selection
#ifndef CONFIG_MODE_DEFINED
#define CONFIG_MODE_DEFINED
typedef enum {
    CONFIG_MODE_AUTO = 0,       // Merge if 1 user, Secondary if >= 2 users (v1.4.0 default)
    CONFIG_MODE_MERGE,          // Force Player 1 (Merge)
    CONFIG_MODE_SECONDARY       // Force Player 2 (Secondary)
} ConfigMode;
#endif

// Guide button action
typedef enum {
    CONFIG_GUIDE_TOUCHPAD = 0,  // DS4_BUTTON_TOUCHPAD (v1.4.0 default)
    CONFIG_GUIDE_SHARE,         // DS4_BUTTON_OPTIONS / SHARE
    CONFIG_GUIDE_NONE           // Do nothing
} ConfigGuideAction;

// Back / View button action (Issue #68)
typedef enum {
    CONFIG_BACK_SHARE = 0,      // DS4_BUTTON_SHARE (default)
    CONFIG_BACK_TOUCHPAD        // DS4_BUTTON_TOUCHPAD (Touchpad click)
} ConfigBackAction;

// Touchpad combo modifier selection (Issue #100)
typedef enum {
    CONFIG_COMBO_MOD_SHARE = 0, // Deferred Share/Create modifier (default)
    CONFIG_COMBO_MOD_L3 = 1,    // L3 click modifier
    CONFIG_COMBO_MOD_DISABLED = 2
} ConfigComboModifier;

// Complete plugin configuration
typedef struct {
    // [General]
    ConfigMode          mode;
    ConfigGuideAction   guide_action;
    ConfigBackAction    back_button_action;
    int                 enable_notifications;   // 1 = enabled (default), 0 = disabled
    int                 notification_icons;     // 1 = controller pictures on notifications (default), 0 = plain
    int                 enable_mode_combo;      // 1 = enabled (default), 0 = disabled
    int                 enable_rumble;          // 1 = enabled (default), 0 = disabled
    int                 enable_homebrew;        // 1 = enabled (default), 0 = disabled (retail games only)
    int                 disable_speaker;        // 0 = enabled (default), 1 = mute DS4 USB speaker (Issue #109)
    int                 quick_menu_battery;     // 1 = show live PS5 battery toast when holding PS button (Quick Menu)
    int                 overflow_mode;          // 0=Strict 4 Slots, 1=Auto Co-Pilot Share P1-P4 (default), 2=Replace Idle Slot
    int                 audio_probe;            // 1 = run the one-shot sceAudioOut port probe at first user bind (diagnostic, default 0)

    // [Deadzone]
    uint8_t             stick_deadzone;         // 0-127 (default: 15 ~12%)
    uint8_t             trigger_threshold;      // 0-255 (default: 30)

    // [Remap]
    int                 swap_triggers_bumpers;  // 0 = normal (default), 1 = swapped
    int                 switch_positional;      // 1 = positional (default), 0 = by letter
    int                 touchpad_combo_modifier;// 0=Share (Deferred), 1=L3, 2=Disabled

    // [DualSense]
    int                 dualsense_bt_mode;              // 0=Safe Mode (Report 0x01, 10 bytes), 1=Extended Mode (Report 0x31, 78 bytes)
    int                 dualsense_usb_mode;             // 0=Charging Only, 1=Auto Overflow 4+ (default), 2=Always Wired
    int                 dualsense_lightbar_mode;        // 0=Game Sync, 1=Custom Color, 2=Rainbow Cycle, 3=Breathing Pulse, 4=Color Shift, 5=Battery Level, 6=Trigger Reactive, 7=Police Strobe, 8=Off
    int                 dualsense_lightbar_color;       // 0..9 color presets (sets/tracks Custom RGB)
    int                 dualsense_custom_r;             // 0..255 primary red channel
    int                 dualsense_custom_g;             // 0..255 primary green channel
    int                 dualsense_custom_b;             // 0..255 primary blue channel
    int                 dualsense_secondary_color;      // 0..9 secondary/accent color preset
    int                 dualsense_lightbar_brightness;  // 5..100 LED brightness (%)
    int                 dualsense_fx_speed;             // 1..10 animation speed
    int                 dualsense_rainbow_speed;        // Legacy 0..2 speed
    int                 dualsense_edge_slot;            // 0=Auto (4x DualSense), 1=Reserve Edge Slot (3x + 1 Edge)
    int                 dualsense_brightness;           // 0=Auto/High, 1=Medium, 2=Low (Player LEDs)
    int                 dualsense_trigger_mode;         // 0=Standard/Off, 1=Hair Trigger, 2=Resistance, 3=Vibration, 4=End-Stop Resistance
    int                 dualsense_trigger_target;       // 0=Both (L2+R2), 1=R2 Only, 2=L2 Only
    int                 dualsense_player_leds;          // 0=Player Slot, 1=All On, 2=Off
    int                 dualsense_mute_action;          // 0=Default, 1=Touchpad Click
    int                 dualsense_speaker_volume;       // 0..100 (Default: 80)
    int                 dualsense_per_controller_color; // 1=Distinct P1..P4 colors (Blue/Red/Green/Purple), 0=Uniform
    int                 dualsense_lightbar_schema;      // Internal schema marker (2 = Color Studio)
} PluginConfig;

// Global configuration instance
extern PluginConfig g_config;

// Initialize config with v1.4.0 defaults
void config_init_defaults(PluginConfig *cfg);

// Load configuration from /data/GoldHEN/xbox_controller.ini
// If file does not exist, defaults are retained without any errors.
void config_load(PluginConfig *cfg);

#endif // INI_PARSER_H
