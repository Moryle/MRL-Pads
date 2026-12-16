#pragma once

#include <stdint.h>
#include <string>
#include <vector>

struct DualSenseDeviceInfo {
    int slot;
    int player_slot;
    std::string kind;
    std::string name;
    std::string conn;
    std::string user_name;
    bool user_confirmed;
    bool is_copilot;
    std::string mac;
    int battery_pct;
    bool battery_charging;
    bool extended_mode;

    DualSenseDeviceInfo() : slot(1), player_slot(1), kind("dualsense_bt"), name("DualSense Wireless"),
                            conn("Bluetooth"), user_name("Selecting Profile..."),
                            user_confirmed(false), is_copilot(false), mac(""), battery_pct(100),
                            battery_charging(false), extended_mode(true) {}
};

struct BuzzDeviceInfo {
    int player_slot;
    std::string user_name;
    bool user_confirmed;
    uint8_t mask;

    BuzzDeviceInfo() : player_slot(1), user_name("Initializing..."), user_confirmed(false), mask(0) {}
};

struct HidStatus {
    bool connected;
    std::string type;
    uint16_t vid;
    uint16_t pid;
    std::string name;
    int nbuttons;
    int player_slot;
    std::string user_name;
    int battery_pct;
    bool battery_charging;
    bool extended_mode;
    std::string fw_bcd;
    int cap_rc;
    int cap_stage;
    int cap_cands;
    int cap_mac_hits;
    std::string ctx_off;
    int device_count;
    bool usb_connected;
    std::string usb_type;
    std::string usb_name;
    int usb_slot;
    std::string usb_user;
    int ps4_count;
    int ps4_usb_count;
    int ps5_count;
    int xbox_count;
    int buzz_count;
    int switch_count;
    int ps3_count;
    int hid_count;
    int virtual_confirmed;
    std::vector<DualSenseDeviceInfo> devices;
    std::vector<BuzzDeviceInfo> buzz_devices;

    HidStatus() : connected(false), type("none"), vid(0), pid(0), name("Unknown"),
                  nbuttons(16), player_slot(1), user_name("Selecting Profile..."), battery_pct(100),
                  battery_charging(false), extended_mode(true), fw_bcd(""), cap_rc(-1),
                  cap_stage(0), cap_cands(0), cap_mac_hits(0), ctx_off("0x000000"), device_count(0),
                  usb_connected(false), usb_type("none"), usb_name("None"), usb_slot(1), usb_user("None"),
                  ps4_count(0), ps4_usb_count(0), ps5_count(0), xbox_count(0), buzz_count(0),
                  switch_count(0), ps3_count(0), hid_count(0), virtual_confirmed(0) {}
};

enum Ds4ActionId {
    ACT_CROSS = 0,
    ACT_CIRCLE,
    ACT_SQUARE,
    ACT_TRIANGLE,
    ACT_L1,
    ACT_R1,
    ACT_L2,
    ACT_R2,
    ACT_SHARE,
    ACT_OPTIONS,
    ACT_PS,
    ACT_TOUCHPAD,
    ACT_L3,
    ACT_R3,
    ACT_COUNT
};

struct Ds4ActionMeta {
    Ds4ActionId id;
    const char* key_name;      // "cross", "circle", etc.
    const char* display_name;  // "Cross (X)", "Circle (O)", etc.
    uint32_t ds4_bit;
    const char* icon_path;
};

class HidProfile {
public:
    static const Ds4ActionMeta ACTIONS[ACT_COUNT];

    HidProfile();

    static bool read_status(HidStatus& out);
    bool load(uint16_t vid, uint16_t pid, int nbuttons);
    bool save(uint16_t vid, uint16_t pid, const std::string& name);
    void reset_defaults(int nbuttons);

    int get_assigned_button(int action_idx) const; // 0 = None, 1..32 = button1..button32
    void set_assigned_button(int action_idx, int btn);
    void cycle_button(int action_idx, int dir); // dir: +1 or -1

    int get_max_buttons() const { return max_buttons; }
    const std::string& get_current_path() const { return current_path; }

private:
    int assignments[ACT_COUNT]; // Stores button number (0 = none, 1 = button1, etc.)
    int max_buttons;
    std::string current_path;
    std::string custom_rumble;

    static bool file_exists(const char* path);
};
