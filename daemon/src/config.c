/*
 * Moryle Family Daemon for PS4 (GoldHEN)
 * INI Configuration Loader
 */

#include "config.h"
#include "ini_parser.h"
#include "log.h"
#include "daemon_syscalls.h"
#include "bt_driver.h"
#include "usb_driver.h"
#include <fcntl.h>
#include <string.h>

DaemonConfig g_daemon_config;
PluginConfig g_config;

void daemon_config_init_defaults(DaemonConfig *cfg) {
    if (!cfg) return;

    // [General]
    cfg->mode = CONFIG_MODE_AUTO;
    cfg->guide_action = CONFIG_GUIDE_NONE; // Default: Focus on native PS Button
    cfg->back_button_action = CONFIG_BACK_SHARE; // Default: Back/View -> Share
    cfg->enable_notifications = 1;
    cfg->notification_icons = 1;
    cfg->enable_mode_combo = 1;
    cfg->enable_rumble = 1;
    cfg->enable_homebrew = 1;
    cfg->disable_speaker = 0;
    cfg->audio_probe = 0;
    cfg->quick_menu_battery = 1;
    cfg->overflow_mode = 1; // Auto Co-Pilot share P1-P4 when all 4 PS4 profiles are full

    // [Deadzone]
    cfg->stick_deadzone = 15;        // ~12% deadzone
    cfg->trigger_threshold = 30;      // 30 / 255

    // [Remap]
    cfg->swap_triggers_bumpers = 0;
    cfg->switch_positional = 1;
    cfg->touchpad_combo_modifier = CONFIG_COMBO_MOD_SHARE;

    // [DualSense]
    cfg->dualsense_bt_mode = 1; // 0 = Safe Mode (Report 0x01, 10 bytes), 1 = Extended Mode (Report 0x31, 78 bytes)
    cfg->dualsense_usb_mode = 1; // 0 = Charging Only, 1 = Auto Overflow (4+), 2 = Always Wired
    cfg->dualsense_lightbar_mode = 0;
    cfg->dualsense_lightbar_color = 0;
    cfg->dualsense_secondary_color = 7;
    cfg->dualsense_custom_r = 0;
    cfg->dualsense_custom_g = 112;
    cfg->dualsense_custom_b = 209;
    cfg->dualsense_lightbar_brightness = 100;
    cfg->dualsense_fx_speed = 5;
    cfg->dualsense_rainbow_speed = 1;
    cfg->dualsense_edge_slot = 0;
    cfg->dualsense_brightness = 0;
    cfg->dualsense_trigger_mode = 0;
    cfg->dualsense_trigger_target = 0;
    cfg->dualsense_player_leds = 0;
    cfg->dualsense_mute_action = 0;
    cfg->dualsense_speaker_volume = 80;
    cfg->dualsense_per_controller_color = 1; // Player 1 Blue, Player 2 Red, Player 3 Green, Player 4 Purple
    cfg->dualsense_lightbar_schema = 1; // Updated to 2 if key present; 1 enables v1.3.0 migration on load
}

void config_init_defaults(PluginConfig *cfg) {
    daemon_config_init_defaults(cfg);
}

static char* trim_whitespace(char *str) {
    if (!str) return NULL;
    while (*str == ' ' || *str == '\t' || *str == '\r' || *str == '\n') {
        str++;
    }
    if (*str == 0) return str;

    char *end = str + strlen(str) - 1;
    while (end > str && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')) {
        *end = '\0';
        end--;
    }
    return str;
}

static int parse_int(const char *str, int default_val) {
    if (!str || *str == '\0') return default_val;
    int sign = 1;
    if (*str == '-') {
        sign = -1;
        str++;
    } else if (*str == '+') {
        str++;
    }
    int val = 0;
    int has_digits = 0;
    while (*str >= '0' && *str <= '9') {
        has_digits = 1;
        val = val * 10 + (*str - '0');
        str++;
    }
    return has_digits ? (val * sign) : default_val;
}

static int str_case_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (*a + ('a' - 'A')) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (*b + ('a' - 'A')) : *b;
        if (ca != cb) return 0;
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

void daemon_config_load(DaemonConfig *cfg) {
    if (!cfg) return;

    daemon_config_init_defaults(cfg);

    int fd = daemon_sys_open(MORYLEPAD_CONFIG_PATH, O_RDONLY, 0);
    if (fd < 0) {
        fd = daemon_sys_open(MORYLEPAD_CONFIG_PATH_USER, O_RDONLY, 0);
    }
    if (fd < 0) {
        fd = daemon_sys_open(MORYLEFAMILY_CONFIG_PATH, O_RDONLY, 0);
    }
    if (fd < 0) {
        fd = daemon_sys_open(MORYLEFAMILY_CONFIG_PATH_USER, O_RDONLY, 0);
    }
    if (fd < 0) {
        fd = daemon_sys_open(ONEFAMILY_CONFIG_PATH, O_RDONLY, 0);
    }
    if (fd < 0) {
        fd = daemon_sys_open(ONEFAMILY_CONFIG_PATH_USER, O_RDONLY, 0);
    }
    if (fd < 0) {
        fd = daemon_sys_open(ONEFAMILY_LEGACY_CONFIG_PATH, O_RDONLY, 0);
    }
    if (fd < 0) {
        fd = daemon_sys_open(ONEFAMILY_LEGACY_CONFIG_PATH_USER, O_RDONLY, 0);
    }
    if (fd < 0) {
        fd = daemon_sys_open(XBOX_CONFIG_PATH, O_RDONLY, 0);
    }
    if (fd < 0) {
        fd = daemon_sys_open(XBOX_CONFIG_PATH_USER, O_RDONLY, 0);
    }
    if (fd < 0) {
        cfg->dualsense_lightbar_schema = 2;
        g_config = *cfg;
        return;
    }

    static char buf[ONEFAMILY_CONFIG_BUFFER_SIZE];
    memset(buf, 0, sizeof(buf));
    int bytes_read = daemon_sys_read(fd, buf, sizeof(buf) - 1);
    daemon_sys_close(fd);

    if (bytes_read <= 0) {
        cfg->dualsense_lightbar_schema = 2;
        g_config = *cfg;
        return;
    }

    char *line = buf;
    char *next_line = NULL;

    while (line && *line) {
        next_line = strchr(line, '\n');
        if (next_line) {
            *next_line = '\0';
            next_line++;
        }

        char *trimmed = trim_whitespace(line);
        if (*trimmed == '#' || *trimmed == ';' || *trimmed == '[' || *trimmed == '\0') {
            line = next_line;
            continue;
        }

        char *eq = strchr(trimmed, '=');
        if (eq) {
            *eq = '\0';
            char *key = trim_whitespace(trimmed);
            char *val_raw = eq + 1;
            char *semi = strchr(val_raw, ';');
            if (semi) *semi = '\0';
            char *hash = strchr(val_raw, '#');
            if (hash) *hash = '\0';
            char *val = trim_whitespace(val_raw);

            if (str_case_eq(key, "mode") || str_case_eq(key, "player_slot") || str_case_eq(key, "slot")) {
                if (str_case_eq(val, "merge") || str_case_eq(val, "1") || str_case_eq(val, "p1") || str_case_eq(val, "player1")) {
                    cfg->mode = CONFIG_MODE_MERGE;
                } else if (str_case_eq(val, "secondary") || str_case_eq(val, "2") || str_case_eq(val, "p2") || str_case_eq(val, "player2")) {
                    cfg->mode = CONFIG_MODE_SECONDARY;
                } else {
                    cfg->mode = CONFIG_MODE_AUTO;
                }
            } else if (str_case_eq(key, "guide_action")) {
                if (str_case_eq(val, "share")) {
                    cfg->guide_action = CONFIG_GUIDE_SHARE;
                } else if (str_case_eq(val, "touchpad")) {
                    cfg->guide_action = CONFIG_GUIDE_TOUCHPAD;
                } else {
                    // "none", "disabled", "ps", or default -> Focus on native PS Button
                    cfg->guide_action = CONFIG_GUIDE_NONE;
                }
            } else if (str_case_eq(key, "back_button_action") || str_case_eq(key, "view_action") || str_case_eq(key, "back_action")) {
                if (str_case_eq(val, "touchpad") || str_case_eq(val, "touchpad_click") || str_case_eq(val, "1")) {
                    cfg->back_button_action = CONFIG_BACK_TOUCHPAD;
                } else {
                    cfg->back_button_action = CONFIG_BACK_SHARE;
                }
            } else if (str_case_eq(key, "enable_notifications") || str_case_eq(key, "notifications")) {
                cfg->enable_notifications = parse_int(val, 1);
            } else if (str_case_eq(key, "notification_icons")) {
                cfg->notification_icons = parse_int(val, 1);
            } else if (str_case_eq(key, "enable_mode_combo")) {
                cfg->enable_mode_combo = parse_int(val, 1);
            } else if (str_case_eq(key, "enable_rumble") || str_case_eq(key, "rumble")) {
                if (str_case_eq(val, "enabled") || str_case_eq(val, "true") ||
                    str_case_eq(val, "yes") || str_case_eq(val, "on")) {
                    cfg->enable_rumble = 1;
                } else if (str_case_eq(val, "disabled") || str_case_eq(val, "false") ||
                           str_case_eq(val, "no") || str_case_eq(val, "off")) {
                    cfg->enable_rumble = 0;
                } else {
                    cfg->enable_rumble = parse_int(val, 1) ? 1 : 0;
                }
            } else if (str_case_eq(key, "enable_homebrew")) {
                cfg->enable_homebrew = parse_int(val, 1);
            } else if (str_case_eq(key, "disable_speaker")) {
                cfg->disable_speaker = parse_int(val, 0) ? 1 : 0;
            } else if (str_case_eq(key, "audio_probe")) {
                cfg->audio_probe = parse_int(val, 0) ? 1 : 0;
            } else if (str_case_eq(key, "quick_menu_battery")) {
                cfg->quick_menu_battery = parse_int(val, 1) ? 1 : 0;
            } else if (str_case_eq(key, "overflow_mode")) {
                int om = parse_int(val, 1);
                if (om < 0) om = 0;
                if (om > 2) om = 2;
                cfg->overflow_mode = om;
            } else if (str_case_eq(key, "stick_deadzone") || str_case_eq(key, "deadzone")) {
                int dz = parse_int(val, 15);
                if (dz < 0) dz = 0;
                if (dz > 127) dz = 127;
                cfg->stick_deadzone = (uint8_t)dz;
            } else if (str_case_eq(key, "trigger_threshold")) {
                int tt = parse_int(val, 30);
                if (tt < 0) tt = 0;
                if (tt > 255) tt = 255;
                cfg->trigger_threshold = (uint8_t)tt;
            } else if (str_case_eq(key, "swap_triggers_bumpers")) {
                cfg->swap_triggers_bumpers = parse_int(val, 0);
            } else if (str_case_eq(key, "switch_positional_layout")) {
                cfg->switch_positional = parse_int(val, 1);
            } else if (str_case_eq(key, "touchpad_combo_modifier") || str_case_eq(key, "combo_modifier")) {
                if (str_case_eq(val, "l3") || str_case_eq(val, "1")) {
                    cfg->touchpad_combo_modifier = CONFIG_COMBO_MOD_L3;
                } else if (str_case_eq(val, "disabled") || str_case_eq(val, "off") || str_case_eq(val, "none") || str_case_eq(val, "2")) {
                    cfg->touchpad_combo_modifier = CONFIG_COMBO_MOD_DISABLED;
                } else {
                    cfg->touchpad_combo_modifier = CONFIG_COMBO_MOD_SHARE;
                }
            } else if (str_case_eq(key, "dualsense_bt_mode") || str_case_eq(key, "bt_mode")) {
                int bm = parse_int(val, 1);
                if (bm < 0) bm = 0;
                if (bm > 1) bm = 1;
                cfg->dualsense_bt_mode = bm;
            } else if (str_case_eq(key, "dualsense_usb_mode") || str_case_eq(key, "usb_mode")) {
                int um = parse_int(val, 1);
                if (um < 0) um = 0;
                if (um > 2) um = 2;
                cfg->dualsense_usb_mode = um;
            } else if (str_case_eq(key, "dualsense_lightbar_schema") || str_case_eq(key, "lightbar_schema")) {
                cfg->dualsense_lightbar_schema = parse_int(val, 2);
            } else if (str_case_eq(key, "dualsense_lightbar_mode") || str_case_eq(key, "lightbar_mode")) {
                int lm = parse_int(val, 0);
                if (lm < 0) lm = 0;
                if (lm > 8) lm = 8;
                cfg->dualsense_lightbar_mode = lm;
            } else if (str_case_eq(key, "dualsense_lightbar_color") || str_case_eq(key, "lightbar_color")) {
                int lc = parse_int(val, 0);
                if (lc < 0) lc = 0;
                if (lc > 9) lc = 9;
                cfg->dualsense_lightbar_color = lc;
            } else if (str_case_eq(key, "dualsense_secondary_color") || str_case_eq(key, "secondary_color")) {
                int sc = parse_int(val, 7);
                if (sc < 0) sc = 0;
                if (sc > 9) sc = 9;
                cfg->dualsense_secondary_color = sc;
            } else if (str_case_eq(key, "dualsense_custom_r") || str_case_eq(key, "custom_r")) {
                int cr = parse_int(val, 0);
                if (cr < 0) cr = 0;
                if (cr > 255) cr = 255;
                cfg->dualsense_custom_r = cr;
            } else if (str_case_eq(key, "dualsense_custom_g") || str_case_eq(key, "custom_g")) {
                int cg = parse_int(val, 112);
                if (cg < 0) cg = 0;
                if (cg > 255) cg = 255;
                cfg->dualsense_custom_g = cg;
            } else if (str_case_eq(key, "dualsense_custom_b") || str_case_eq(key, "custom_b")) {
                int cb = parse_int(val, 209);
                if (cb < 0) cb = 0;
                if (cb > 255) cb = 255;
                cfg->dualsense_custom_b = cb;
            } else if (str_case_eq(key, "dualsense_lightbar_brightness") || str_case_eq(key, "lightbar_brightness")) {
                int lb = parse_int(val, 100);
                if (lb < 5) lb = 5;
                if (lb > 100) lb = 100;
                cfg->dualsense_lightbar_brightness = lb;
            } else if (str_case_eq(key, "dualsense_fx_speed") || str_case_eq(key, "fx_speed")) {
                int fs = parse_int(val, 5);
                if (fs < 1) fs = 1;
                if (fs > 10) fs = 10;
                cfg->dualsense_fx_speed = fs;
            } else if (str_case_eq(key, "dualsense_rainbow_speed") || str_case_eq(key, "rainbow_speed")) {
                int rs = parse_int(val, 1);
                if (rs < 0) rs = 0;
                if (rs > 2) rs = 2;
                cfg->dualsense_rainbow_speed = rs;
            } else if (str_case_eq(key, "dualsense_edge_slot") || str_case_eq(key, "edge_slot")) {
                cfg->dualsense_edge_slot = parse_int(val, 0) ? 1 : 0;
            } else if (str_case_eq(key, "dualsense_per_controller_color") || str_case_eq(key, "per_controller_color")) {
                cfg->dualsense_per_controller_color = parse_int(val, 1) ? 1 : 0;
            } else if (str_case_eq(key, "dualsense_brightness") || str_case_eq(key, "brightness")) {
                int br = parse_int(val, 0);
                if (br < 0) br = 0;
                if (br > 2) br = 2;
                cfg->dualsense_brightness = br;
            } else if (str_case_eq(key, "dualsense_trigger_mode") || str_case_eq(key, "trigger_mode")) {
                int tm = parse_int(val, 0);
                if (tm < 0) tm = 0;
                if (tm > 4) tm = 4;
                cfg->dualsense_trigger_mode = tm;
            } else if (str_case_eq(key, "dualsense_trigger_target") || str_case_eq(key, "trigger_target")) {
                int tt = parse_int(val, 0);
                if (tt < 0) tt = 0;
                if (tt > 2) tt = 2;
                cfg->dualsense_trigger_target = tt;
            } else if (str_case_eq(key, "dualsense_player_leds") || str_case_eq(key, "player_leds")) {
                int pl = parse_int(val, 0);
                if (pl < 0) pl = 0;
                if (pl > 2) pl = 2;
                cfg->dualsense_player_leds = pl;
            } else if (str_case_eq(key, "dualsense_mute_action") || str_case_eq(key, "mute_action")) {
                cfg->dualsense_mute_action = parse_int(val, 0) ? 1 : 0;
            } else if (str_case_eq(key, "dualsense_speaker_volume") || str_case_eq(key, "speaker_volume")) {
                int vol = parse_int(val, 80);
                if (vol < 0) vol = 0;
                if (vol > 100) vol = 100;
                cfg->dualsense_speaker_volume = vol;
            }
        }

        line = next_line;
    }

    // Migrate v1.3.0 legacy lightbar_mode ordering if schema < 2
    if (cfg->dualsense_lightbar_schema < 2) {
        switch (cfg->dualsense_lightbar_mode) {
            case 2: cfg->dualsense_lightbar_mode = 5; break; // Battery
            case 3: cfg->dualsense_lightbar_mode = 8; break; // Off
            case 4: cfg->dualsense_lightbar_mode = 1; break; // Custom RGB
            case 5: cfg->dualsense_lightbar_mode = 2; break; // Rainbow Cycle
            default: break;
        }
        if (cfg->dualsense_lightbar_brightness == 100 && cfg->dualsense_brightness == 1) {
            cfg->dualsense_lightbar_brightness = 55;
        } else if (cfg->dualsense_lightbar_brightness == 100 && cfg->dualsense_brightness == 2) {
            cfg->dualsense_lightbar_brightness = 25;
        }
        if (cfg->dualsense_rainbow_speed == 0) cfg->dualsense_fx_speed = 2;
        else if (cfg->dualsense_rainbow_speed == 2) cfg->dualsense_fx_speed = 9;
    }

    // Sync global g_config
    g_config = *cfg;
}

bool daemon_config_check_reload(DaemonConfig *cfg) {
    if (!cfg) return false;
    DaemonConfig old = *cfg;
    daemon_config_load(cfg);

    bool ds_changed = (
        old.dualsense_bt_mode != cfg->dualsense_bt_mode ||
        old.dualsense_usb_mode != cfg->dualsense_usb_mode ||
        old.dualsense_lightbar_mode != cfg->dualsense_lightbar_mode ||
        old.dualsense_lightbar_color != cfg->dualsense_lightbar_color ||
        old.dualsense_secondary_color != cfg->dualsense_secondary_color ||
        old.dualsense_custom_r != cfg->dualsense_custom_r ||
        old.dualsense_custom_g != cfg->dualsense_custom_g ||
        old.dualsense_custom_b != cfg->dualsense_custom_b ||
        old.dualsense_lightbar_brightness != cfg->dualsense_lightbar_brightness ||
        old.dualsense_fx_speed != cfg->dualsense_fx_speed ||
        old.dualsense_rainbow_speed != cfg->dualsense_rainbow_speed ||
        old.dualsense_edge_slot != cfg->dualsense_edge_slot ||
        old.dualsense_per_controller_color != cfg->dualsense_per_controller_color ||
        old.dualsense_brightness != cfg->dualsense_brightness ||
        old.dualsense_trigger_mode != cfg->dualsense_trigger_mode ||
        old.dualsense_trigger_target != cfg->dualsense_trigger_target ||
        old.dualsense_player_leds != cfg->dualsense_player_leds ||
        old.dualsense_mute_action != cfg->dualsense_mute_action ||
        old.dualsense_speaker_volume != cfg->dualsense_speaker_volume
    );

    if (ds_changed) {
        daemon_log(LOG_LEVEL_INFO, "DualSense configuration changed: applying settings on the fly!");
        bt_driver_refresh_settings();
        usb_driver_refresh_settings();
    }

    return true;
}
