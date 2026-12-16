#pragma once

#include <stdint.h>
#include <string>
#include <vector>

#define INI_FILE_PATH              "/data/morylepad/morylepad.ini"
#define INI_FILE_PATH_USER         "/user/data/morylepad/morylepad.ini"
#define MORYLEFAMILY_INI_PATH      "/data/morylefamily/morylefamily.ini"
#define MORYLEFAMILY_INI_PATH_USER "/user/data/morylefamily/morylefamily.ini"
#define ONEFAMILY_INI_PATH         "/data/onefamily/onefamily.ini"
#define ONEFAMILY_INI_PATH_USER    "/user/data/onefamily/onefamily.ini"
#define LEGACY_INI_FILE_PATH       "/data/GoldHEN/onefamily.ini"
#define LEGACY_INI_FILE_PATH_USER  "/user/data/GoldHEN/onefamily.ini"
#define OLD_LEGACY_INI_FILE_PATH   "/data/GoldHEN/xbox_controller.ini"
#define OLD_LEGACY_INI_PATH_USER   "/user/data/GoldHEN/xbox_controller.ini"

struct AppConfig {
    int deadzone_index;     // 0..7 (0%, 5%, 8%, 10%, 12%, 15%, 20%, 25%)
    int trigger_index;      // 0..4 (15, 30, 45, 60, 80)
    int swap_index;          // 0 = Disabled, 1 = Enabled
    int rumble_index;        // 0 = Enabled, 1 = Disabled
    int switch_index;        // 0 = Positional, 1 = By Letter
    int notifications_index; // 0 = Enabled, 1 = Disabled
    int back_button_index;   // 0 = Share, 1 = Touchpad Click
    int combo_modifier_index;// 0 = Share (Deferred), 1 = L3 Click, 2 = Disabled
    int quick_menu_battery_index; // 0 = Enabled, 1 = Disabled
    int overflow_mode;       // 0 = Strict Max 4, 1 = Co-Pilot Share P1-P4, 2 = Takeover Idle
    int disable_speaker;     // 0 = Enabled, 1 = Mute USB DS4 Speaker (INI-only)

    // [DualSense]
    int ds_bt_mode;              // 0=Safe Mode (10-byte Report 0x01), 1=Extended Mode (78-byte Report 0x31)
    int ds_usb_mode;             // 0=Charging Only, 1=Auto Overflow (4+), 2=Always Wired
    int ds_lightbar_mode;        // 0=Game Sync, 1=Custom Color, 2=Rainbow Cycle, 3=Breathing, 4=Color Shift, 5=Battery, 6=Trigger, 7=Police, 8=Off
    int ds_lightbar_color;       // 0..9 Preset Swatches
    int ds_secondary_color;      // 0..9 Accent Swatch for Shift/Trigger FX
    int ds_custom_r;             // 0..255
    int ds_custom_g;             // 0..255
    int ds_custom_b;             // 0..255
    int ds_lightbar_brightness;  // 5..100%
    int ds_fx_speed;             // 1..10 FX speed
    int ds_rainbow_speed;        // Legacy 0..2
    int ds_per_controller_color; // 1=Distinct P1..P12 (Blue/Red/Green/Purple...), 0=Match All
    int ds_edge_slot;            // 0=Standard, 1=Reserve Edge Slot
    int ds_brightness;           // 0=High, 1=Medium, 2=Low (legacy LED dots)
    int ds_trigger_mode;         // 0=Standard / Off, 1=Hair Trigger, 2=Resistance, 3=Vibration, 4=End-Stop Resistance
    int ds_trigger_target;       // 0=Both (L2+R2), 1=R2 Only, 2=L2 Only
    int ds_player_leds;          // 0=Player Slot, 1=All On, 2=Off
    int ds_mute_action;          // 0=Default, 1=Touchpad Click
    int ds_speaker_volume;       // 0..100 (Default: 80)
    int ds_lightbar_schema;      // 2 = Color Studio

    AppConfig() {
        set_defaults();
    }

    void set_defaults() {
        deadzone_index = 4;     // 12% (15/127)
        trigger_index = 1;      // 30 (12%)
        swap_index = 0;         // Disabled
        rumble_index = 0;        // Enabled
        switch_index = 0;        // Positional
        notifications_index = 0; // Enabled
        back_button_index = 0;   // Share
        combo_modifier_index = 0;// Share (Deferred)
        quick_menu_battery_index = 0; // Enabled
        overflow_mode = 1;       // Co-Pilot Share P1-P4
        disable_speaker = 0;     // Enabled
        ds_bt_mode = 1;          // Extended Mode (78-byte Report 0x31)
        ds_usb_mode = 1;         // Auto Overflow (4+)
        ds_lightbar_mode = 0;    // Game Sync (Distinct P1 Blue, P2 Red, P3 Green, P4 Purple...)
        ds_lightbar_color = 0;
        ds_secondary_color = 7;
        ds_custom_r = 0;
        ds_custom_g = 112;
        ds_custom_b = 209;
        ds_lightbar_brightness = 100;
        ds_fx_speed = 5;
        ds_rainbow_speed = 1;
        ds_per_controller_color = 1;
        ds_edge_slot = 0;
        ds_brightness = 0;
        ds_trigger_mode = 0;
        ds_trigger_target = 0;
        ds_player_leds = 0;
        ds_mute_action = 0;
        ds_speaker_volume = 80;
        ds_lightbar_schema = 2;
    }
};

class ConfigManager {
public:
    static const uint8_t DS_PRESET_RGB[10][3];
    static void rgbToHsv(int r, int g, int b, int& outH, int& outS, int& outV);
    static void hsvToRgb(int h, int s, int v, int& outR, int& outG, int& outB);

    static const std::vector<std::string> DEADZONE_OPTIONS;
    static const std::vector<int>         DEADZONE_VALUES;
    static const std::vector<std::string> TRIGGER_OPTIONS;
    static const std::vector<int>         TRIGGER_VALUES;
    static const std::vector<std::string> SWAP_OPTIONS;
    static const std::vector<std::string> RUMBLE_OPTIONS;
    static const std::vector<std::string> SWITCH_OPTIONS;
    static const std::vector<std::string> NOTIFICATIONS_OPTIONS;
    static const std::vector<std::string> BACK_BUTTON_OPTIONS;
    static const std::vector<std::string> COMBO_MODIFIER_OPTIONS;
    static const std::vector<std::string> OVERFLOW_MODE_OPTIONS;

    // DualSense & Color Studio Options
    static const std::vector<std::string> DS_BT_MODE_OPTIONS;
    static const std::vector<std::string> DS_USB_MODE_OPTIONS;
    static const std::vector<std::string> DS_LIGHTBAR_OPTIONS;
    static const std::vector<std::string> DS_COLOR_OPTIONS;
    static const std::vector<std::string> DS_MULTI_COLOR_OPTIONS;
    static const std::vector<std::string> DS_RAINBOW_SPEED_OPTIONS;
    static const std::vector<std::string> DS_EDGE_SLOT_OPTIONS;
    static const std::vector<std::string> DS_BRIGHTNESS_OPTIONS;
    static const std::vector<std::string> DS_TRIGGER_OPTIONS;
    static const std::vector<std::string> DS_TRIGGER_TARGET_OPTIONS;
    static const std::vector<std::string> DS_PLAYER_LEDS_OPTIONS;
    static const std::vector<std::string> DS_MUTE_OPTIONS;

    ConfigManager();
    bool load();
    bool save();

    AppConfig& getConfig() { return config; }

private:
    AppConfig config;
    bool file_exists(const char* path);
};
