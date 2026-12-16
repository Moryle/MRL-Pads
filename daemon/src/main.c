/*
 * MorylePad Daemon for PS4 (GoldHEN)
 * Entry Point and Service Manager
 */

#include "vpad.h"
#include "usb_driver.h"
#include "bt_driver.h"
#include "config.h"
#include "log.h"
#include "daemon_syscalls.h"
#include "generic_hid.h"
#include "onefamily_version.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>

static volatile bool g_running = true;

static void check_vibe_file(void) {
    static uint8_t s_last_lg = 0;
    static uint8_t s_last_sm = 0;
    static int s_had_file = 0;
    static uint64_t s_last_keepalive_us = 0;

    int fd = daemon_sys_open("/data/morylepad/morylepad.vibe", 0 /* O_RDONLY */, 0);
    if (fd < 0) {
        fd = daemon_sys_open("/user/data/morylepad/morylepad.vibe", 0 /* O_RDONLY */, 0);
    }
    if (fd < 0) {
        fd = daemon_sys_open("/data/morylefamily/morylefamily.vibe", 0 /* O_RDONLY */, 0);
    }
    if (fd < 0) {
        fd = daemon_sys_open("/user/data/morylefamily/morylefamily.vibe", 0 /* O_RDONLY */, 0);
    }
    if (fd < 0) {
        fd = daemon_sys_open("/data/onefamily/onefamily.vibe", 0 /* O_RDONLY */, 0);
    }
    if (fd < 0) {
        fd = daemon_sys_open("/user/data/onefamily/onefamily.vibe", 0 /* O_RDONLY */, 0);
    }
    if (fd >= 0) {
        uint8_t vibe[2] = {0, 0};
        int n = daemon_sys_read(fd, vibe, sizeof(vibe));
        daemon_sys_close(fd);
        if (n >= 2) {
            s_had_file = 1;
            vpad_set_vibe_override(true, vibe[0], vibe[1]);
            uint64_t now_v = daemon_sys_time_us();
            bool ka = ((vibe[0] > 0 || vibe[1] > 0) && (now_v - s_last_keepalive_us >= 100000ULL));
            if (vibe[0] != s_last_lg || vibe[1] != s_last_sm || ka) {
                s_last_lg = vibe[0];
                s_last_sm = vibe[1];
                s_last_keepalive_us = now_v;
                if (usb_driver_active_count() > 0 || g_usb_state.connected) {
                    usb_driver_send_rumble(s_last_lg, s_last_sm);
                }
                if (bt_driver_is_connected()) {
                    bt_driver_send_rumble(s_last_lg, s_last_sm, NULL);
                }
            }
        }
    } else {
        if (s_had_file) {
            s_had_file = 0;
            s_last_lg = 0;
            s_last_sm = 0;
            vpad_set_vibe_override(false, 0, 0);
            if (usb_driver_active_count() > 0 || g_usb_state.connected) {
                usb_driver_send_rumble(0, 0);
            }
            if (bt_driver_is_connected()) {
                bt_driver_send_rumble(0, 0, NULL);
            }
        }
    }
}

int main(int argc, char *argv[]) {
    (void)argc;
    (void)argv;

    // 1. Initialize Safe Kernel resolution and Logging
    daemon_log_init();
    daemon_log(LOG_LEVEL_INFO, "=== MorylePad Daemon " MORYLEFAMILY_VERSION_STRING " (Native) Starting ===");
    daemon_kernel_init();

    // Ensure persistent storage and controller profile directories exist (/data and /user/data for FW 5.05)
    daemon_sys_mkdir("/data", 0777);
    daemon_sys_mkdir("/data/morylepad", 0777);
    daemon_sys_mkdir("/data/morylepad/controllers", 0777);
    daemon_sys_mkdir("/user", 0777);
    daemon_sys_mkdir("/user/data", 0777);
    daemon_sys_mkdir("/user/data/morylepad", 0777);
    daemon_sys_mkdir("/user/data/morylepad/controllers", 0777);

    // 2. Load user configuration from /data/morylepad/morylepad.ini (fallback: legacy/GoldHEN)
    daemon_config_load(&g_daemon_config);
    daemon_log(LOG_LEVEL_INFO, "Configuration loaded: guide_action=%d, deadzone=%d, trigger=%d, rumble=%d",
               g_daemon_config.guide_action,
               g_daemon_config.stick_deadzone,
               g_daemon_config.trigger_threshold,
               g_daemon_config.enable_rumble);

    // 3. Notify user on screen immediately
    daemon_notify("MorylePad Daemon " MORYLEFAMILY_VERSION_STRING " Active");

    // Wipe any stale status snapshot from prior boots/sessions before initializing drivers
    daemon_sys_unlink("/data/morylepad/morylepad.status");
    daemon_sys_unlink("/data/morylefamily/morylefamily.status");
    daemon_sys_unlink("/data/onefamily/onefamily.status");

    // 4. Initialize USB Driver Subsystem
    if (usb_driver_init() != 0) {
        daemon_log(LOG_LEVEL_ERROR, "Failed to initialize USB Driver");
    }

    // 5. Initialize DualSense Bluetooth Subsystem
    if (bt_driver_init() != 0) {
        daemon_log(LOG_LEVEL_INFO, "DualSense Bluetooth Subsystem skipped or not supported on this firmware");
    }

    bt_driver_write_status();

    daemon_log(LOG_LEVEL_INFO, "=== Daemon Ready - Entering USB & BT Polling Loop (250 Hz) ===");

    uint64_t last_vibe_check_us = daemon_sys_time_us();
    uint64_t last_reload_check_us = last_vibe_check_us;
    uint64_t last_cfg_check_us = last_vibe_check_us;
    uint64_t last_user_sync_us = last_vibe_check_us;

    // Main service loop (250 Hz, 1000 Hz on high-polling USB dongles)
    while (g_running) {
        uint64_t loop_start_us = daemon_sys_time_us();

        // Poll USB controller and feed Virtual DualShock 4
        usb_driver_poll_step();

        // Poll Bluetooth DualSense controller and feed Virtual DualShock 4
        bt_driver_poll_step();

        // Poll virtual DS4 rumble from OS/games
        vpad_poll_rumble();

        // Per-handset state for Buzz! games in the PS2 emulator (/data/morylepad/buzz.state)
        vpad_poll_party_state();

        uint64_t now_us = daemon_sys_time_us();

        // Poll companion app vibration test IPC (every 50 ms)
        if ((now_us - last_vibe_check_us) >= 50000ULL) {
            last_vibe_check_us = now_us;
            check_vibe_file();
        }

        // Fast user-slot binding sync (every 250 ms) so PS4 profile selection shows immediately
        if ((now_us - last_user_sync_us) >= 250000ULL) {
            last_user_sync_us = now_us;
            vpad_check_user_rebind(g_daemon_config.mode);
        }

        // Check if config/mapping reload was requested by MorylePad Studio (every 50 ms for instant RGB slider feedback)
        if ((now_us - last_reload_check_us) >= 50000ULL) {
            last_reload_check_us = now_us;
            int reload_fd = daemon_sys_open("/data/morylepad/morylepad.reload", 0 /* O_RDONLY */, 0);
            if (reload_fd < 0) {
                reload_fd = daemon_sys_open("/user/data/morylepad/morylepad.reload", 0 /* O_RDONLY */, 0);
            }
            if (reload_fd < 0) {
                reload_fd = daemon_sys_open("/data/morylefamily/morylefamily.reload", 0 /* O_RDONLY */, 0);
            }
            if (reload_fd < 0) {
                reload_fd = daemon_sys_open("/user/data/morylefamily/morylefamily.reload", 0 /* O_RDONLY */, 0);
            }
            if (reload_fd < 0) {
                reload_fd = daemon_sys_open("/data/onefamily/onefamily.reload", 0 /* O_RDONLY */, 0);
            }
            if (reload_fd < 0) {
                reload_fd = daemon_sys_open("/user/data/onefamily/onefamily.reload", 0 /* O_RDONLY */, 0);
            }
            if (reload_fd >= 0) {
                daemon_sys_close(reload_fd);
                daemon_sys_unlink("/data/morylepad/morylepad.reload");
                daemon_sys_unlink("/user/data/morylepad/morylepad.reload");
                daemon_sys_unlink("/data/morylefamily/morylefamily.reload");
                daemon_sys_unlink("/user/data/morylefamily/morylefamily.reload");
                daemon_sys_unlink("/data/onefamily/onefamily.reload");
                daemon_sys_unlink("/user/data/onefamily/onefamily.reload");
                usb_driver_reload_remap();
                daemon_config_load(&g_daemon_config);
                bt_driver_refresh_settings();
                usb_driver_refresh_settings();
            }
        }

        // Periodically check INI reload AND write status heartbeat every 2s so stale files never linger
        if ((now_us - last_cfg_check_us) >= 2000000ULL) {
            last_cfg_check_us = now_us;
            daemon_config_check_reload(&g_daemon_config);
            bt_driver_write_status();
        }

        // Smart sleep: skip redundant usleep when a high-polling USB xfer already paced the tick
        bool high_poll_usb = (g_usb_state.connected && g_usb_state.bInterval > 0 && g_usb_state.bInterval < 4);
        uint64_t target_loop_us = high_poll_usb ? 1000ULL : 4000ULL;
        uint64_t elapsed_us = daemon_sys_time_us() - loop_start_us;
        if (!high_poll_usb && elapsed_us < target_loop_us) {
            daemon_sys_usleep((uint32_t)(target_loop_us - elapsed_us));
        } else if (high_poll_usb && elapsed_us < 500ULL) {
            daemon_sys_usleep((uint32_t)(target_loop_us - elapsed_us));
        }
    }

    daemon_log(LOG_LEVEL_INFO, "Shutting down MorylePad Daemon...");
    bt_driver_shutdown();
    usb_driver_shutdown();
    vpad_shutdown();
    daemon_sys_unlink("/data/morylepad/morylepad.status");
    daemon_log_close();

    return 0;
}
