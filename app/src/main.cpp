#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <orbis/libkernel.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include <orbis/SystemService.h>

#include "common/graphics.h"
#include "common/log.h"
#include "config_manager.h"
#include "installer.h"
#include "ui.h"
#include "hid_profile.h"
#include "pkg_updater.h"

static void notify_daemon_reload() {
    mkdir("/data", 0777);
    mkdir("/data/morylepad", 0777);
    mkdir("/user", 0777);
    mkdir("/user/data", 0777);
    mkdir("/user/data/morylepad", 0777);
    int rfd1 = sceKernelOpen("/data/morylepad/morylepad.reload", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (rfd1 >= 0) {
        sceKernelWrite(rfd1, "1\n", 2);
        sceKernelClose(rfd1);
    }
    int rfd2 = sceKernelOpen("/user/data/morylepad/morylepad.reload", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (rfd2 >= 0) {
        sceKernelWrite(rfd2, "1\n", 2);
        sceKernelClose(rfd2);
    }
}

static void send_vibe_to_daemon(uint8_t lgMotor, uint8_t smMotor) {
    static uint8_t s_last_sent_lg = 0;
    static uint8_t s_last_sent_sm = 0;
    static bool s_has_sent = false;

    if (s_has_sent && lgMotor == s_last_sent_lg && smMotor == s_last_sent_sm) {
        return;
    }
    s_last_sent_lg = lgMotor;
    s_last_sent_sm = smMotor;
    s_has_sent = true;

    if (lgMotor == 0 && smMotor == 0) {
        sceKernelUnlink("/data/morylepad/morylepad.vibe");
        sceKernelUnlink("/user/data/morylepad/morylepad.vibe");
        sceKernelUnlink("/data/morylefamily/morylefamily.vibe");
        sceKernelUnlink("/user/data/morylefamily/morylefamily.vibe");
        sceKernelUnlink("/data/onefamily/onefamily.vibe");
        sceKernelUnlink("/user/data/onefamily/onefamily.vibe");
        sceKernelUnlink("/data/GoldHEN/onefamily.vibe");
        s_has_sent = false;
    } else {
        mkdir("/data", 0777);
        mkdir("/data/morylepad", 0777);
        mkdir("/user", 0777);
        mkdir("/user/data", 0777);
        mkdir("/user/data/morylepad", 0777);
        int fd = sceKernelOpen("/data/morylepad/morylepad.vibe", O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (fd < 0) {
            fd = sceKernelOpen("/user/data/morylepad/morylepad.vibe", O_WRONLY | O_CREAT | O_TRUNC, 0666);
        }
        if (fd >= 0) {
            uint8_t data[2] = { lgMotor, smMotor };
            sceKernelWrite(fd, data, sizeof(data));
            sceKernelClose(fd);
        }
    }
}

static int clamp_channel(int val, int lo = 0, int hi = 255) {
    if (val < lo) return lo;
    if (val > hi) return hi;
    return val;
}

static void ensure_color_editable_mode(AppConfig& cfg) {
    if (cfg.ds_lightbar_mode != 1 && cfg.ds_lightbar_mode != 3 &&
        cfg.ds_lightbar_mode != 4 && cfg.ds_lightbar_mode != 6) {
        cfg.ds_lightbar_mode = 1; // Custom Color
    }
}

static bool adjust_color_studio_card(AppConfig& cfg, int cardIdx, int dir, bool fine) {
    switch (cardIdx) {
        case 0: { // Lighting Effect Mode (0..8)
            int n = (int)ConfigManager::DS_LIGHTBAR_OPTIONS.size();
            cfg.ds_lightbar_mode = (cfg.ds_lightbar_mode + dir + n) % n;
            return true;
        }
        case 1: // Multi-Controller Colors (Match All / Distinct P1-P12)
            cfg.ds_per_controller_color ^= 1;
            return true;
        case 2: { // Lightbar & LED Brightness (5..100%)
            int step = fine ? 2 : 10;
            int next = clamp_channel(cfg.ds_lightbar_brightness + dir * step, 5, 100);
            if (next != cfg.ds_lightbar_brightness) {
                cfg.ds_lightbar_brightness = next;
                if (next < 38) cfg.ds_brightness = 2;
                else if (next < 73) cfg.ds_brightness = 1;
                else cfg.ds_brightness = 0;
                return true;
            }
            return false;
        }
        case 3: { // Hue Spectrum (0..359 deg)
            int h = 0, s = 0, v = 0;
            ConfigManager::rgbToHsv(cfg.ds_custom_r, cfg.ds_custom_g, cfg.ds_custom_b, h, s, v);
            if (s < 35) s = 90;
            if (v < 45) v = 100;
            int step = fine ? 2 : 12;
            h = (h + dir * step + 360) % 360;
            ConfigManager::hsvToRgb(h, s, v, cfg.ds_custom_r, cfg.ds_custom_g, cfg.ds_custom_b);
            ensure_color_editable_mode(cfg);
            return true;
        }
        case 4: { // Saturation (0..100%)
            int h = 0, s = 0, v = 0;
            ConfigManager::rgbToHsv(cfg.ds_custom_r, cfg.ds_custom_g, cfg.ds_custom_b, h, s, v);
            if (v < 35) v = 100;
            int step = fine ? 2 : 10;
            int nextS = clamp_channel(s + dir * step, 0, 100);
            if (nextS != s) {
                ConfigManager::hsvToRgb(h, nextS, v, cfg.ds_custom_r, cfg.ds_custom_g, cfg.ds_custom_b);
                ensure_color_editable_mode(cfg);
                return true;
            }
            return false;
        }
        case 5: { // Quick Color Swatch (0..9)
            int n = (int)ConfigManager::DS_COLOR_OPTIONS.size();
            cfg.ds_lightbar_color = (cfg.ds_lightbar_color + dir + n) % n;
            cfg.ds_custom_r = ConfigManager::DS_PRESET_RGB[cfg.ds_lightbar_color][0];
            cfg.ds_custom_g = ConfigManager::DS_PRESET_RGB[cfg.ds_lightbar_color][1];
            cfg.ds_custom_b = ConfigManager::DS_PRESET_RGB[cfg.ds_lightbar_color][2];
            ensure_color_editable_mode(cfg);
            return true;
        }
        case 6: { // Secondary / Accent Color (0..9)
            int n = (int)ConfigManager::DS_COLOR_OPTIONS.size();
            cfg.ds_secondary_color = (cfg.ds_secondary_color + dir + n) % n;
            return true;
        }
        case 7: { // Animation Speed (1..10)
            int next = clamp_channel(cfg.ds_fx_speed + dir, 1, 10);
            if (next != cfg.ds_fx_speed) {
                cfg.ds_fx_speed = next;
                cfg.ds_rainbow_speed = (next <= 3) ? 0 : (next >= 8 ? 2 : 1);
                return true;
            }
            return false;
        }
        case 8: // Fine Red (0..255)
            cfg.ds_custom_r = clamp_channel(cfg.ds_custom_r + dir * (fine ? 1 : 15), 0, 255);
            ensure_color_editable_mode(cfg);
            return true;
        case 9: // Fine Green (0..255)
            cfg.ds_custom_g = clamp_channel(cfg.ds_custom_g + dir * (fine ? 1 : 15), 0, 255);
            ensure_color_editable_mode(cfg);
            return true;
        case 10: // Fine Blue (0..255)
            cfg.ds_custom_b = clamp_channel(cfg.ds_custom_b + dir * (fine ? 1 : 15), 0, 255);
            ensure_color_editable_mode(cfg);
            return true;
        default:
            return false;
    }
}

static bool adjust_dualsense_card(AppConfig& cfg, int card, int dir, int step_rgb, bool& slotLayoutChanged) {
    (void)step_rgb;
    slotLayoutChanged = false;
    switch (card) {
        case 0: { // Adaptive Triggers
            int n = (int)ConfigManager::DS_TRIGGER_OPTIONS.size();
            int next = cfg.ds_trigger_mode + dir;
            if (next >= 0 && next < n) { cfg.ds_trigger_mode = next; return true; }
            return false;
        }
        case 1: { // Trigger Effect Target
            int n = (int)ConfigManager::DS_TRIGGER_TARGET_OPTIONS.size();
            int next = cfg.ds_trigger_target + dir;
            if (next >= 0 && next < n) { cfg.ds_trigger_target = next; return true; }
            return false;
        }
        case 2: { // Player Indicator LEDs
            int n = (int)ConfigManager::DS_PLAYER_LEDS_OPTIONS.size();
            int next = cfg.ds_player_leds + dir;
            if (next >= 0 && next < n) { cfg.ds_player_leds = next; return true; }
            return false;
        }
        case 3: { // LED Dot Brightness (and sync lightbar % cleanly)
            int n = (int)ConfigManager::DS_BRIGHTNESS_OPTIONS.size();
            int next = cfg.ds_brightness + dir;
            if (next >= 0 && next < n) {
                cfg.ds_brightness = next;
                cfg.ds_lightbar_brightness = (next == 0) ? 100 : (next == 1 ? 55 : 25);
                return true;
            }
            return false;
        }
        case 4: { // Speaker Volume
            int next = clamp_channel(cfg.ds_speaker_volume + dir * 5, 0, 100);
            if (next != cfg.ds_speaker_volume) { cfg.ds_speaker_volume = next; return true; }
            return false;
        }
        case 5: // Mute Button Remap
            cfg.ds_mute_action ^= 1;
            return true;
        case 6: // Bluetooth Stream Mode
            cfg.ds_bt_mode ^= 1;
            return true;
        case 7: // Multi-Controller Slot Allocation
            cfg.ds_edge_slot ^= 1;
            slotLayoutChanged = true;
            return true;
        case 8: { // DualSense USB Mode (Charging Only / Auto Overflow 4+ / Always Wired)
            int n = (int)ConfigManager::DS_USB_MODE_OPTIONS.size();
            int next = (cfg.ds_usb_mode + dir + n) % n;
            if (next != cfg.ds_usb_mode) { cfg.ds_usb_mode = next; return true; }
            return false;
        }
        default:
            return false;
    }
}

static void dismiss_ps4_splash_screen() {
    static bool s_dismissed = false;
    static int s_attempts = 0;
    if (s_dismissed || s_attempts >= 10) return;
    s_attempts++;
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE);
    int32_t rc = sceSystemServiceHideSplashScreen();
    if (rc >= 0) {
        s_dismissed = true;
    }
}

static void refresh_pad_handles(int padHandles[4], int initialUserId, TesterState* tester) {
    OrbisUserServiceLoginUserIdList userList;
    memset(&userList, 0, sizeof(userList));
    bool hasUserList = (sceUserServiceGetLoginUserIdList(&userList) == 0);

    for (int i = 0; i < 4; i++) {
        OrbisUserServiceUserId slotUid = hasUserList ? userList.userId[i] : ((i == 0 && initialUserId >= 0) ? initialUserId : ORBIS_USER_SERVICE_USER_ID_INVALID);
        if (tester) {
            if (slotUid != ORBIS_USER_SERVICE_USER_ID_INVALID) {
                char uname[48] = {0};
                if (sceUserServiceGetUserName(slotUid, uname, sizeof(uname)) == 0 && uname[0] != '\0') {
                    snprintf(tester->slotUserName[i], sizeof(tester->slotUserName[i]), "%s", uname);
                } else {
                    snprintf(tester->slotUserName[i], sizeof(tester->slotUserName[i]), "Player %d", i + 1);
                }
            } else {
                snprintf(tester->slotUserName[i], sizeof(tester->slotUserName[i]), "Player %d", i + 1);
            }
        }

        // If handle is already valid, verify both user sign-in AND live pad connection
        if (padHandles[i] >= 0) {
            OrbisPadInformation info;
            memset(&info, 0, sizeof(info));
            OrbisPadData testData;
            memset(&testData, 0, sizeof(testData));
            bool alive = (slotUid != ORBIS_USER_SERVICE_USER_ID_INVALID) &&
                         (scePadGetControllerInformation(padHandles[i], &info) == 0 && info.connected != 0) &&
                         (scePadReadState(padHandles[i], &testData) == 0 && testData.connected != 0);
            if (alive) {
                if (tester) tester->slotUsb[i] = (info.connectionType == 1);
                continue;
            }
            scePadClose(padHandles[i]);
            padHandles[i] = -1;
            if (tester) {
                tester->slotConnected[i] = false;
                tester->slotUsb[i] = false;
            }
        }

        // Open controller for user slot i if that user is logged in
        if (slotUid != ORBIS_USER_SERVICE_USER_ID_INVALID) {
            padHandles[i] = scePadOpen(slotUid, 0, 0, NULL);
        }
    }
}

int main() {
    setvbuf(stdout, NULL, _IONBF, 0);

    // Initialize 2D Graphics (1920x1080 @ 60 Hz)
    Scene2D* scene = new Scene2D(1920, 1080, 4);
    if (!scene->Init(0xC000000, 2)) {
        sceSystemServiceLoadExec("exit", NULL);
        return -1;
    }

    // Initialize Config Manager
    // NOTE: If /data/morylepad/morylepad.ini does not exist,
    // configMgr.load() automatically creates it with all default settings!
    ConfigManager configMgr;
    configMgr.load();

    // Initialize UI
    UI* ui = new UI();
    if (!ui->init(scene)) {
        sceSystemServiceLoadExec("exit", NULL);
        return -1;
    }

    // Initialize Controller via OpenOrbis scePad
    scePadInit();
    int userId = -1;
    OrbisUserServiceInitializeParams uParam;
    uParam.priority = ORBIS_KERNEL_PRIO_FIFO_LOWEST;
    sceUserServiceInitialize(&uParam);
    sceUserServiceGetInitialUser(&userId);

    TesterState tester;

    // Standard handles for up to 4 player controller slots
    int padHandles[4];
    for (int i = 0; i < 4; i++) padHandles[i] = -1;
    refresh_pad_handles(padHandles, userId, &tester);

    /*
     * Startup update check. "Checking for updates" first; with nothing new (or
     * offline, or GitHub not answering within 8 s) the app just continues. A
     * newer release gets a download screen with a progress bar, then a "ready"
     * screen with the install steps. Circle skips the download screen; the
     * download carries on in the background and the in-app toast reports it.
     */
    PkgUpdater& updater = PkgUpdater::instance();
    updater.start_check();
    {
        int upFrames = 0;
        uint32_t upPrev = 0;
        for (;;) {
            uint32_t btns = 0;
            for (int i = 0; i < 4; i++) {
                if (padHandles[i] < 0) continue;
                OrbisPadData samples[16];
                memset(samples, 0, sizeof(samples));
                int n = scePadRead(padHandles[i], samples, 16);
                for (int k = 0; k < n; k++) if (samples[k].connected) btns |= samples[k].buttons;
            }
            uint32_t pressed = btns & ~upPrev;
            upPrev = btns;

            UpdaterState st = updater.get_state();
            int phase = -1;   // -1: leave this screen
            if (st == UPDATER_CHECKING || st == UPDATER_IDLE) {
                // IDLE before the thread starts, or after "offline": give it a moment, then go
                phase = (upFrames < 480 && !(st == UPDATER_IDLE && upFrames > 30)) ? 0 : -1;
            } else if (st == UPDATER_UPDATE_AVAILABLE || st == UPDATER_DOWNLOADING) {
                phase = (pressed & ORBIS_PAD_BUTTON_CIRCLE) ? -1 : 1;
            } else if (st == UPDATER_DOWNLOAD_SUCCESS) {
                phase = (pressed & (ORBIS_PAD_BUTTON_CROSS | ORBIS_PAD_BUTTON_CIRCLE | ORBIS_PAD_BUTTON_OPTIONS)) ? -1 : 2;
            }
            if (phase < 0) break;   // up to date / error / timed out / dismissed

            UpdaterProgress pr = updater.get_progress();
            ui->render_update_screen(scene, phase, pr.percent, pr.bytesReceived, pr.totalBytes,
                                     updater.get_latest_version(), upFrames);
            scene->SubmitFlip(upFrames);
            scene->FrameWait(upFrames);
            dismiss_ps4_splash_screen();
            scene->FrameBufferSwap();
            upFrames++;
        }
    }

    // Check if First-Launch Setup Wizard or Payload Update is required
    bool isInstalled = Installer::isInstalled();
    bool isUpToDate = Installer::isPayloadUpToDate();

    if (!isInstalled || !isUpToDate) {
        bool isUpdate = isInstalled && !isUpToDate;
        InstallResult res = Installer::runInstallation(isUpdate);

        int wizardFrames = 0;
        uint32_t wizardPrevButtons = 0;

        for (;;) {
            uint32_t anyWizardButtons = 0;
            for (int i = 0; i < 4; i++) {
                if (padHandles[i] >= 0) {
                    OrbisPadData samples[16];
                    memset(samples, 0, sizeof(samples));
                    int n = scePadRead(padHandles[i], samples, 16);
                    if (n > 0) {
                        for (int s = 0; s < n; s++) {
                            if (samples[s].connected) anyWizardButtons |= samples[s].buttons;
                        }
                    } else {
                        OrbisPadData d;
                        memset(&d, 0, sizeof(d));
                        if (scePadReadState(padHandles[i], &d) == 0 && d.connected) {
                            anyWizardButtons |= d.buttons;
                        }
                    }
                }
            }

            uint32_t curButtons = anyWizardButtons;
            uint32_t justPressed = curButtons & ~wizardPrevButtons;
            wizardPrevButtons = curButtons;

            // Exit on CROSS, CIRCLE, or OPTIONS
            if (justPressed & (ORBIS_PAD_BUTTON_CROSS | ORBIS_PAD_BUTTON_CIRCLE | ORBIS_PAD_BUTTON_OPTIONS)) {
                break;
            }

            ui->render_wizard(scene, res, wizardFrames);

            scene->SubmitFlip(wizardFrames);
            scene->FrameWait(wizardFrames);
            dismiss_ps4_splash_screen();
            scene->FrameBufferSwap();
            wizardFrames++;
        }

        for (int i = 0; i < 4; i++) {
            if (padHandles[i] >= 0) {
                scePadClose(padHandles[i]);
            }
        }
        sceSystemServiceLoadExec("exit", NULL);
        exit(0);
        return 0;
    }

    int activeTabIndex = 0;
    int preferredTabId = TAB_CONTROLLERS;
    int ctrlSelectedRow = 0;
    bool controllerEditorOpen = false;
    int controllerEditorSection = 0;
    int quickRumbleFrames = 0;
    int testerSlotHoldFrames = 0;
    int selectedCard = 0;
    int dsSelectedCard = 0;
    int colorSelectedCard = 0;
    int toastFrames = 0;
    std::string toastText = "Settings saved to /data/morylepad/morylepad.ini";
    int frameID = 0;
    uint32_t prevButtons = 0;
    int prevBuzzCount = 0;
    int dpadRepeatHold = 0;
    uint32_t prevDpadLR = 0;

    HidStatus hidStatus;
    HidProfile::read_status(hidStatus);
    HidProfile hidProfile;
    bool hidLoaded = false;
    int remapSelectedRow = 0;
    bool remapTestMode = false;

    // The update check started before the setup wizard; don't repeat the
    // toasts for what the startup screen already showed.
    UpdaterState lastUpdaterState = updater.get_state();

    // Main Interaction Loop
    for (;;) {
        // Periodically refresh controller handles to support dynamic reconnects and multi-user login
        if (frameID % 15 == 0) {
            refresh_pad_handles(padHandles, userId, &tester);
        }

        OrbisPadData padDataSlots[4];
        uint32_t anyButtons = 0;
        for (int i = 0; i < 4; i++) {
            memset(&padDataSlots[i], 0, sizeof(padDataSlots[i]));
            if (padHandles[i] >= 0) {
                OrbisPadInformation info;
                memset(&info, 0, sizeof(info));
                int infoRc = scePadGetControllerInformation(padHandles[i], &info);
                OrbisPadData stateData;
                memset(&stateData, 0, sizeof(stateData));
                int stRc = scePadReadState(padHandles[i], &stateData);

                bool isAlive = (infoRc == 0 && info.connected != 0) && (stRc == 0 && stateData.connected != 0);
                OrbisPadData samples[16];
                memset(samples, 0, sizeof(samples));
                int n = scePadRead(padHandles[i], samples, 16);
                if (isAlive) {
                    if (n > 0) {
                        for (int s = 0; s < n; s++) {
                            if (samples[s].connected) anyButtons |= samples[s].buttons;
                        }
                        padDataSlots[i] = samples[n - 1];
                    } else {
                        padDataSlots[i] = stateData;
                    }
                    anyButtons |= stateData.buttons;
                    padDataSlots[i].connected = 1;
                    tester.slotConnected[i] = true;
                    tester.slotUsb[i] = (info.connectionType == 1);
                    tester.slotCount[i] = info.count;
                } else {
                    tester.slotConnected[i] = false;
                    tester.slotUsb[i] = false;
                    tester.slotCount[i] = 0;
                }
            } else {
                tester.slotConnected[i] = false;
                tester.slotUsb[i] = false;
                tester.slotCount[i] = 0;
            }
        }

        // Smart Active Slot Auto-Detection:
        // Automatically switch tester.selectedSlot to whichever controller slot is actively sending inputs
        // (suspended during Tester Test Mode or right after manual D-Pad Left/Right selection)
        if (testerSlotHoldFrames > 0) testerSlotHoldFrames--;
        if (!tester.testMode && testerSlotHoldFrames == 0) {
            for (int i = 0; i < 4; i++) {
                if (tester.slotConnected[i]) {
                    const OrbisPadData& d = padDataSlots[i];
                    bool hasStick = (abs((int)d.leftStick.x - 128) > 20 ||
                                     abs((int)d.leftStick.y - 128) > 20 ||
                                     abs((int)d.rightStick.x - 128) > 20 ||
                                     abs((int)d.rightStick.y - 128) > 20);
                    bool hasTrig = (d.analogButtons.l2 > 30 || d.analogButtons.r2 > 30);
                    bool hasBtn = (d.buttons != 0);
                    if (hasStick || hasTrig || hasBtn) {
                        tester.selectedSlot = i;
                        break;
                    }
                }
            }
        }
        if (tester.selectedSlot < 0 || tester.selectedSlot >= 4 || !tester.slotConnected[tester.selectedSlot]) {
            for (int i = 0; i < 4; i++) {
                if (tester.slotConnected[i]) {
                    tester.selectedSlot = i;
                    break;
                }
            }
        }
        if (tester.selectedSlot < 0 || tester.selectedSlot >= 4) {
            tester.selectedSlot = 0;
        }
        OrbisPadData padData = padDataSlots[tester.selectedSlot];

        // Left Analog Stick Navigation Emulation (Stick-to-DPad with Auto-Repeat)
        static int s_stickRepeatFrames = 0;
        static uint32_t s_stickNavButtons = 0;

        uint32_t stickNav = 0;
        const int STICK_NAV_THRESHOLD = 64; // < 64 or > 192 from center 128
        if (padData.connected) {
            if (padData.leftStick.y < 128 - STICK_NAV_THRESHOLD) stickNav |= ORBIS_PAD_BUTTON_UP;
            else if (padData.leftStick.y > 128 + STICK_NAV_THRESHOLD) stickNav |= ORBIS_PAD_BUTTON_DOWN;

            if (padData.leftStick.x < 128 - STICK_NAV_THRESHOLD) stickNav |= ORBIS_PAD_BUTTON_LEFT;
            else if (padData.leftStick.x > 128 + STICK_NAV_THRESHOLD) stickNav |= ORBIS_PAD_BUTTON_RIGHT;
        }

        uint32_t stickJustPressed = 0;
        // Suppress stick navigation emulation during Remap Test Mode or Tester Test Mode
        if (remapTestMode || tester.testMode) {
            s_stickNavButtons = 0;
            s_stickRepeatFrames = 0;
        } else if (stickNav != 0) {
            if (stickNav != s_stickNavButtons) {
                stickJustPressed = stickNav;
                s_stickNavButtons = stickNav;
                s_stickRepeatFrames = 20; // ~330ms delay
            } else {
                if (s_stickRepeatFrames > 0) {
                    s_stickRepeatFrames--;
                } else {
                    stickJustPressed = stickNav;
                    s_stickRepeatFrames = 8; // ~130ms repeat rate
                }
            }
        } else {
            s_stickNavButtons = 0;
            s_stickRepeatFrames = 0;
        }

        uint32_t curButtons = anyButtons;
        uint32_t justPressed = (curButtons & ~prevButtons) | stickJustPressed;
        prevButtons = curButtons;

        uint32_t curDpadLR = curButtons & (ORBIS_PAD_BUTTON_LEFT | ORBIS_PAD_BUTTON_RIGHT);
        uint32_t lrRepeatJust = 0;
        if (curDpadLR != 0 && curDpadLR == prevDpadLR) {
            dpadRepeatHold++;
            if (dpadRepeatHold >= 16 && ((dpadRepeatHold - 16) % 3 == 0)) {
                lrRepeatJust = curDpadLR;
            }
        } else {
            dpadRepeatHold = 0;
        }
        prevDpadLR = curDpadLR;

        // Poll HID controller status (20 Hz when live Buzz tester is open, otherwise 4 Hz)
        int pollDiv = (hidStatus.buzz_count > 0) ? 3 : 15;
        if (frameID % pollDiv == 0) {
            HidProfile::read_status(hidStatus);
            if (hidStatus.buzz_count > 0 && prevBuzzCount == 0) {
                tester.buzzViewMode = true;
            } else if (hidStatus.buzz_count == 0 && prevBuzzCount > 0) {
                tester.buzzViewMode = false;
            }
            prevBuzzCount = hidStatus.buzz_count;
        }
        int sysActivePads = 0;
        for (int i = 0; i < 4; i++) {
            if (tester.slotConnected[i]) sysActivePads++;
        }
        int nativePs4 = sysActivePads - hidStatus.virtual_confirmed;
        if (nativePs4 < 0) nativePs4 = 0;
        hidStatus.ps4_count = nativePs4 + hidStatus.ps4_usb_count;

        bool isHidType = (hidStatus.type == "generic_hid" ||
                          hidStatus.type == "Generic HID Gamepad" ||
                          hidStatus.type.find("hid") != std::string::npos ||
                          hidStatus.type.find("HID") != std::string::npos);
        bool hasHid = (hidStatus.connected && isHidType);
        bool hasDualSense = (hidStatus.ps5_count > 0 || (hidStatus.connected && (hidStatus.type == "dualsense_bt" || hidStatus.type == "dualsense" || (hidStatus.vid == 0x054C && (hidStatus.pid == 0x0CE6 || hidStatus.pid == 0x0DF2)))));

        if (hasHid && !hidLoaded) {
            hidProfile.load(hidStatus.vid, hidStatus.pid, hidStatus.nbuttons);
            hidLoaded = true;
        } else if (!hasHid) {
            hidLoaded = false;
        }

        // Dynamically build active tab list (Controllers Hub first, matching MorylePad Studio home)
        std::vector<int> activeTabs;
        activeTabs.push_back(TAB_CONTROLLERS);
        activeTabs.push_back(TAB_COLOR_STUDIO);
        activeTabs.push_back(TAB_DUALSENSE);
        activeTabs.push_back(TAB_SETTINGS);
        activeTabs.push_back(TAB_TESTER);
        if (hasHid) {
            activeTabs.push_back(TAB_REMAP_HID);
        }
        activeTabs.push_back(TAB_INFO);

        int numTabs = (int)activeTabs.size();
        activeTabIndex = -1;
        for (int t = 0; t < numTabs; t++) {
            if (activeTabs[t] == preferredTabId) {
                activeTabIndex = t;
                break;
            }
        }
        if (activeTabIndex < 0) activeTabIndex = 0;
        int currentTabId = activeTabs[activeTabIndex];
        preferredTabId = currentTabId;

        AppConfig& cfg = configMgr.getConfig();

        bool inCtrlEditor = (currentTabId == TAB_CONTROLLERS && controllerEditorOpen);

        // Exit on OPTIONS (always when not in Test Mode), or CIRCLE (when not inside Controller Editor)
        if (!remapTestMode && !tester.testMode) {
            if (justPressed & ORBIS_PAD_BUTTON_OPTIONS) {
                break;
            }
            if (!inCtrlEditor && (justPressed & ORBIS_PAD_BUTTON_CIRCLE)) {
                break;
            }
        }

        // L1 / R1 switches sections inside Controller Editor, or top-level tabs outside it
        if (!remapTestMode && !tester.testMode) {
            if (inCtrlEditor) {
                if (justPressed & ORBIS_PAD_BUTTON_CIRCLE) {
                    controllerEditorOpen = false;
                } else if (justPressed & ORBIS_PAD_BUTTON_L1) {
                    controllerEditorSection = (controllerEditorSection + 4) % 5;
                } else if (justPressed & ORBIS_PAD_BUTTON_R1) {
                    controllerEditorSection = (controllerEditorSection + 1) % 5;
                }
            } else {
                if (justPressed & ORBIS_PAD_BUTTON_L1) {
                    activeTabIndex = (activeTabIndex + numTabs - 1) % numTabs;
                    currentTabId = activeTabs[activeTabIndex];
                    preferredTabId = currentTabId;
                    if (currentTabId != TAB_TESTER && tester.rumblePhase != 0) {
                        tester.rumbleFrames = 0;
                        tester.rumblePhase = 0;
                        OrbisPadVibeParam vibe = { 0, 0 };
                        for (int i = 0; i < 4; i++) {
                            if (padHandles[i] >= 0) scePadSetVibration(padHandles[i], &vibe);
                        }
                        send_vibe_to_daemon(0, 0);
                    }
                }
                if (justPressed & ORBIS_PAD_BUTTON_R1) {
                    activeTabIndex = (activeTabIndex + 1) % numTabs;
                    currentTabId = activeTabs[activeTabIndex];
                    preferredTabId = currentTabId;
                    if (currentTabId != TAB_TESTER && tester.rumblePhase != 0) {
                        tester.rumbleFrames = 0;
                        tester.rumblePhase = 0;
                        OrbisPadVibeParam vibe = { 0, 0 };
                        for (int i = 0; i < 4; i++) {
                            if (padHandles[i] >= 0) scePadSetVibration(padHandles[i], &vibe);
                        }
                        send_vibe_to_daemon(0, 0);
                    }
                }
            }
        }

        int effectiveTabId = currentTabId;
        if (inCtrlEditor) {
            if (controllerEditorSection == 0) effectiveTabId = TAB_COLOR_STUDIO;
            else if (controllerEditorSection == 1) effectiveTabId = TAB_DUALSENSE;
            else if (controllerEditorSection == 2) effectiveTabId = TAB_SETTINGS;
            else if (controllerEditorSection == 3) effectiveTabId = TAB_REMAP_HID;
            else effectiveTabId = TAB_TESTER;
        }

        if (effectiveTabId != TAB_REMAP_HID) {
            remapTestMode = false;
        }
        if (effectiveTabId != TAB_TESTER) {
            tester.testMode = false;
        }

        // Quick 45-frame rumble pulse when triggered from Controllers Hub
        if (quickRumbleFrames > 0) {
            quickRumbleFrames--;
            OrbisPadVibeParam qv = { (uint8_t)(quickRumbleFrames > 0 ? 220 : 0), (uint8_t)(quickRumbleFrames > 0 ? 180 : 0) };
            for (int i = 0; i < 4; i++) {
                if (padHandles[i] >= 0) scePadSetVibration(padHandles[i], &qv);
            }
            send_vibe_to_daemon(qv.lgMotor, qv.smMotor);
        }

        if (currentTabId == TAB_CONTROLLERS && !controllerEditorOpen) {
            int totalCtrls = ui_controller_row_count(hidStatus, tester);
            if (totalCtrls < 1) totalCtrls = 1;
            if (ctrlSelectedRow >= totalCtrls) ctrlSelectedRow = totalCtrls - 1;
            if (justPressed & ORBIS_PAD_BUTTON_UP) {
                ctrlSelectedRow = (ctrlSelectedRow + totalCtrls - 1) % totalCtrls;
            }
            if (justPressed & ORBIS_PAD_BUTTON_DOWN) {
                ctrlSelectedRow = (ctrlSelectedRow + 1) % totalCtrls;
            }
            if (justPressed & ORBIS_PAD_BUTTON_SQUARE) {
                quickRumbleFrames = 45;
                toastText = "Test rumble sent to active controller!";
                toastFrames = 120;
            }
            if (justPressed & ORBIS_PAD_BUTTON_CROSS) {
                controllerEditorOpen = true;
                controllerEditorSection = hasHid ? 3 : (hasDualSense ? 0 : 2);
            }
        } else if (effectiveTabId == TAB_COLOR_STUDIO) {
            // --- COLOR & LIGHT STUDIO TAB ---
            const int TOTAL_COLOR_CARDS = 11;
            if (justPressed & ORBIS_PAD_BUTTON_UP) {
                colorSelectedCard = (colorSelectedCard + TOTAL_COLOR_CARDS - 1) % TOTAL_COLOR_CARDS;
            }
            if (justPressed & ORBIS_PAD_BUTTON_DOWN) {
                colorSelectedCard = (colorSelectedCard + 1) % TOTAL_COLOR_CARDS;
            }

            int dir = 0;
            bool fine = false;
            uint32_t effLR = justPressed | ((colorSelectedCard == 2 || colorSelectedCard == 3 || colorSelectedCard == 4 || colorSelectedCard >= 8) ? lrRepeatJust : 0);
            if (effLR & ORBIS_PAD_BUTTON_LEFT) {
                dir = -1;
            } else if (effLR & ORBIS_PAD_BUTTON_RIGHT) {
                dir = 1;
            } else if (justPressed & ORBIS_PAD_BUTTON_L2) {
                dir = -1;
                fine = true;
            } else if (justPressed & ORBIS_PAD_BUTTON_R2) {
                dir = 1;
                fine = true;
            }

            if (dir != 0 && adjust_color_studio_card(cfg, colorSelectedCard, dir, fine)) {
                configMgr.save();
                notify_daemon_reload();
            }

            // SQUARE: cycle quick preset color & apply immediately
            if (justPressed & ORBIS_PAD_BUTTON_SQUARE) {
                int n = (int)ConfigManager::DS_COLOR_OPTIONS.size();
                cfg.ds_lightbar_color = (cfg.ds_lightbar_color + 1) % n;
                cfg.ds_custom_r = ConfigManager::DS_PRESET_RGB[cfg.ds_lightbar_color][0];
                cfg.ds_custom_g = ConfigManager::DS_PRESET_RGB[cfg.ds_lightbar_color][1];
                cfg.ds_custom_b = ConfigManager::DS_PRESET_RGB[cfg.ds_lightbar_color][2];
                ensure_color_editable_mode(cfg);
                configMgr.save();
                notify_daemon_reload();
                toastText = "Color Preset: " + ConfigManager::DS_COLOR_OPTIONS[cfg.ds_lightbar_color];
                toastFrames = 120;
            }

            // TRIANGLE: quick-reset to Distinct P1-P12 Dynamic Sync
            if (justPressed & ORBIS_PAD_BUTTON_TRIANGLE) {
                cfg.ds_custom_r = 0;
                cfg.ds_custom_g = 112;
                cfg.ds_custom_b = 209;
                cfg.ds_lightbar_color = 0;
                cfg.ds_lightbar_brightness = 100;
                cfg.ds_brightness = 0;
                cfg.ds_per_controller_color = 1;
                cfg.ds_lightbar_mode = 0;
                configMgr.save();
                notify_daemon_reload();
                toastText = "Reset to Dynamic P1-P12 (Blue/Red/Green/Purple)";
                toastFrames = 150;
            }

            if (justPressed & ORBIS_PAD_BUTTON_CROSS) {
                if (configMgr.save()) {
                    notify_daemon_reload();
                    toastText = "Color Studio saved & active!";
                    toastFrames = 150;
                }
            }
        } else if (effectiveTabId == TAB_SETTINGS) {
            const int TOTAL_CARDS = 10;

            // Navigate Cards in Settings
            if (justPressed & ORBIS_PAD_BUTTON_UP) {
                selectedCard = (selectedCard + TOTAL_CARDS - 1) % TOTAL_CARDS;
            }
            if (justPressed & ORBIS_PAD_BUTTON_DOWN) {
                selectedCard = (selectedCard + 1) % TOTAL_CARDS;
            }

            // Value changes (LEFT)
            if (justPressed & ORBIS_PAD_BUTTON_LEFT) {
                bool changed = false;
                if (selectedCard == 0) {
                    if (cfg.deadzone_index > 0) { cfg.deadzone_index--; changed = true; }
                } else if (selectedCard == 1) {
                    if (cfg.trigger_index > 0) { cfg.trigger_index--; changed = true; }
                } else if (selectedCard == 2) {
                    cfg.swap_index ^= 1; changed = true;
                } else if (selectedCard == 3) {
                    cfg.rumble_index ^= 1; changed = true;
                } else if (selectedCard == 4) {
                    cfg.switch_index ^= 1; changed = true;
                } else if (selectedCard == 5) {
                    cfg.notifications_index ^= 1; changed = true;
                } else if (selectedCard == 6) {
                    cfg.back_button_index ^= 1; changed = true;
                } else if (selectedCard == 7) {
                    if (cfg.combo_modifier_index > 0) { cfg.combo_modifier_index--; changed = true; }
                } else if (selectedCard == 8) {
                    cfg.quick_menu_battery_index ^= 1; changed = true;
                } else if (selectedCard == 9) {
                    int n = (int)ConfigManager::OVERFLOW_MODE_OPTIONS.size();
                    cfg.overflow_mode = (cfg.overflow_mode + n - 1) % n;
                    changed = true;
                }
                if (changed) {
                    configMgr.save();
                    notify_daemon_reload();
                }
            }

            // Value changes (RIGHT)
            if (justPressed & ORBIS_PAD_BUTTON_RIGHT) {
                bool changed = false;
                if (selectedCard == 0) {
                    if (cfg.deadzone_index < (int)ConfigManager::DEADZONE_OPTIONS.size() - 1) {
                        cfg.deadzone_index++; changed = true;
                    }
                } else if (selectedCard == 1) {
                    if (cfg.trigger_index < (int)ConfigManager::TRIGGER_OPTIONS.size() - 1) {
                        cfg.trigger_index++; changed = true;
                    }
                } else if (selectedCard == 2) {
                    cfg.swap_index ^= 1; changed = true;
                } else if (selectedCard == 3) {
                    cfg.rumble_index ^= 1; changed = true;
                } else if (selectedCard == 4) {
                    cfg.switch_index ^= 1; changed = true;
                } else if (selectedCard == 5) {
                    cfg.notifications_index ^= 1; changed = true;
                } else if (selectedCard == 6) {
                    cfg.back_button_index ^= 1; changed = true;
                } else if (selectedCard == 7) {
                    if (cfg.combo_modifier_index < (int)ConfigManager::COMBO_MODIFIER_OPTIONS.size() - 1) {
                        cfg.combo_modifier_index++; changed = true;
                    }
                } else if (selectedCard == 8) {
                    cfg.quick_menu_battery_index ^= 1; changed = true;
                } else if (selectedCard == 9) {
                    int n = (int)ConfigManager::OVERFLOW_MODE_OPTIONS.size();
                    cfg.overflow_mode = (cfg.overflow_mode + 1) % n;
                    changed = true;
                }
                if (changed) {
                    configMgr.save();
                    notify_daemon_reload();
                }
            }

            // Save on CROSS (X)
            if (justPressed & ORBIS_PAD_BUTTON_CROSS) {
                if (configMgr.save()) {
                    notify_daemon_reload();
                    toastText = "Settings saved & active!";
                    toastFrames = 180; // ~3 seconds toast feedback
                }
            }
        } else if (effectiveTabId == TAB_TESTER) {
            // --- TESTER & CALIBRATION TAB ---
            // R3 toggles between Normal Mode and isolated Test Mode
            if (justPressed & ORBIS_PAD_BUTTON_R3) {
                tester.testMode = !tester.testMode;
            }

            if (!tester.testMode) {
                // L2 toggles between 4-Unit Buzz! Tester and Standard Pad Tester
                if (justPressed & ORBIS_PAD_BUTTON_L2) {
                    tester.buzzViewMode = !tester.buzzViewMode;
                }
                // D-Pad Left / Right: Switch controller slot under test (do NOT use L2/R2 so triggers can be tested freely)
                if (justPressed & (ORBIS_PAD_BUTTON_LEFT | ORBIS_PAD_BUTTON_RIGHT)) {
                    int prevSlot = tester.selectedSlot;
                    tester.selectedSlot = (justPressed & ORBIS_PAD_BUTTON_LEFT)
                        ? ((tester.selectedSlot + 3) % 4)
                        : ((tester.selectedSlot + 1) % 4);
                    testerSlotHoldFrames = 180;
                    if (prevSlot >= 0 && prevSlot < 4 && padHandles[prevSlot] >= 0) {
                        OrbisPadVibeParam vibe0 = { 0, 0 };
                        scePadSetVibration(padHandles[prevSlot], &vibe0);
                    }
                }

                // Square: Start Vibration Test
                if (justPressed & ORBIS_PAD_BUTTON_SQUARE) {
                    tester.rumbleFrames = 180; // 3 seconds
                }

                // Triangle: Start Drift Auto-Calibration
                if (justPressed & ORBIS_PAD_BUTTON_TRIANGLE) {
                    tester.calib.active = true;
                    tester.calib.completed = false;
                    tester.calib.currentFrame = 0;
                    tester.calib.maxNoise = 0;
                }

                // Cross: Apply suggested deadzone if calibration completed
                if (justPressed & ORBIS_PAD_BUTTON_CROSS) {
                    if (tester.calib.completed) {
                        cfg.deadzone_index = tester.calib.suggestedIndex;
                        if (configMgr.save()) {
                            notify_daemon_reload();
                            toastText = "Deadzone auto-calibrated & saved!";
                            toastFrames = 180;
                        }
                        tester.calib.completed = false;
                    }
                }
            }

            // Real-time processing for Rumble Test
            if (tester.rumbleFrames > 0) {
                tester.rumbleFrames--;
                OrbisPadVibeParam vibe;
                if (tester.rumbleFrames > 120) {
                    // Phase 1: Left heavy motor
                    tester.rumblePhase = 1;
                    vibe.lgMotor = 255;
                    vibe.smMotor = 0;
                } else if (tester.rumbleFrames > 60) {
                    // Phase 2: Right light motor
                    tester.rumblePhase = 2;
                    vibe.lgMotor = 0;
                    vibe.smMotor = 255;
                } else {
                    // Phase 3: Both motors
                    tester.rumblePhase = 3;
                    vibe.lgMotor = 255;
                    vibe.smMotor = 255;
                }
                int activeHandle = padHandles[tester.selectedSlot];
                if (activeHandle >= 0) scePadSetVibration(activeHandle, &vibe);
                send_vibe_to_daemon(vibe.lgMotor, vibe.smMotor);
            } else if (tester.rumblePhase != 0) {
                tester.rumblePhase = 0;
                OrbisPadVibeParam vibe = { 0, 0 };
                for (int i = 0; i < 4; i++) {
                    if (padHandles[i] >= 0) scePadSetVibration(padHandles[i], &vibe);
                }
                send_vibe_to_daemon(0, 0);
            }

            // Real-time processing for Drift Calibration
            if (tester.calib.active) {
                if (!padData.connected) {
                    tester.calib.active = false;
                } else {
                int devLX = abs((int)padData.leftStick.x - 128);
                int devLY = abs((int)padData.leftStick.y - 128);
                int devRX = abs((int)padData.rightStick.x - 128);
                int devRY = abs((int)padData.rightStick.y - 128);

                if (devLX > tester.calib.maxNoise) tester.calib.maxNoise = devLX;
                if (devLY > tester.calib.maxNoise) tester.calib.maxNoise = devLY;
                if (devRX > tester.calib.maxNoise) tester.calib.maxNoise = devRX;
                if (devRY > tester.calib.maxNoise) tester.calib.maxNoise = devRY;

                tester.calib.currentFrame++;
                if (tester.calib.currentFrame >= tester.calib.totalFrames) {
                    tester.calib.active = false;
                    tester.calib.completed = true;

                    // Find smallest deadzone >= (maxNoise + 2) in DEADZONE_VALUES
                    int needed = tester.calib.maxNoise + 2;
                    int bestIdx = 0;
                    for (size_t i = 0; i < ConfigManager::DEADZONE_VALUES.size(); i++) {
                        if (ConfigManager::DEADZONE_VALUES[i] >= needed) {
                            bestIdx = (int)i;
                            break;
                        }
                        bestIdx = (int)i;
                    }
                    tester.calib.suggestedIndex = bestIdx;
                }
                }
            }
        } else if (effectiveTabId == TAB_DUALSENSE) {
            // --- DUALSENSE PRO HARDWARE TAB ---
            const int TOTAL_DS_CARDS = 9;
            if (justPressed & ORBIS_PAD_BUTTON_UP) {
                dsSelectedCard = (dsSelectedCard + TOTAL_DS_CARDS - 1) % TOTAL_DS_CARDS;
            }
            if (justPressed & ORBIS_PAD_BUTTON_DOWN) {
                dsSelectedCard = (dsSelectedCard + 1) % TOTAL_DS_CARDS;
            }

            int dir = 0;
            if (justPressed & ORBIS_PAD_BUTTON_LEFT) dir = -1;
            else if (justPressed & ORBIS_PAD_BUTTON_RIGHT) dir = 1;

            if (dir != 0) {
                bool slotLayoutChanged = false;
                if (adjust_dualsense_card(cfg, dsSelectedCard, dir, 15, slotLayoutChanged)) {
                    configMgr.save();
                    notify_daemon_reload();
                    if (slotLayoutChanged) {
                        toastText = "Restart PS4 or reload payload to apply slot layout";
                        toastFrames = 180;
                    }
                }
            }

            if (justPressed & ORBIS_PAD_BUTTON_SQUARE) {
                if (dsSelectedCard == 4) {
                    cfg.ds_speaker_volume = (cfg.ds_speaker_volume > 0) ? 0 : 80;
                    configMgr.save();
                    notify_daemon_reload();
                }
            }

            if (justPressed & ORBIS_PAD_BUTTON_CROSS) {
                if (configMgr.save()) {
                    notify_daemon_reload();
                    toastText = "DualSense Pro settings saved & active!";
                    toastFrames = 180;
                }
            }
        } else if (effectiveTabId == TAB_REMAP_HID && hasHid) {
            // --- REMAP HID TAB ---
            // R3 toggles between Edit Mode and Test Mode; OPTIONS also safely exits Test Mode if R3 was unmapped
            if (justPressed & ORBIS_PAD_BUTTON_R3) {
                remapTestMode = !remapTestMode;
            } else if (remapTestMode && (justPressed & ORBIS_PAD_BUTTON_OPTIONS)) {
                remapTestMode = false;
            }

            if (!remapTestMode) {
                if (justPressed & ORBIS_PAD_BUTTON_UP) {
                    remapSelectedRow = (remapSelectedRow + ACT_COUNT - 1) % ACT_COUNT;
                }
                if (justPressed & ORBIS_PAD_BUTTON_DOWN) {
                    remapSelectedRow = (remapSelectedRow + 1) % ACT_COUNT;
                }
                if (justPressed & ORBIS_PAD_BUTTON_LEFT) {
                    hidProfile.cycle_button(remapSelectedRow, -1);
                }
                if (justPressed & ORBIS_PAD_BUTTON_RIGHT) {
                    hidProfile.cycle_button(remapSelectedRow, 1);
                }
                if (justPressed & ORBIS_PAD_BUTTON_CROSS) {
                    if (hidProfile.save(hidStatus.vid, hidStatus.pid, hidStatus.name)) {
                        toastText = "Profile saved & active!";
                        toastFrames = 180;
                    }
                }
                if (justPressed & ORBIS_PAD_BUTTON_SQUARE) {
                    hidProfile.reset_defaults(hidStatus.nbuttons);
                    toastText = "Defaults restored (press X to save)";
                    toastFrames = 180;
                }
                if (justPressed & ORBIS_PAD_BUTTON_TRIANGLE) {
                    hidProfile.load(hidStatus.vid, hidStatus.pid, hidStatus.nbuttons);
                    toastText = "Profile reloaded from disk";
                    toastFrames = 180;
                }
            }
        } else if (effectiveTabId == TAB_REMAP_HID && !hasHid) {
            // Standard controller remap shortcut info (no HID INI editing needed)
            if (justPressed & ORBIS_PAD_BUTTON_CROSS) {
                controllerEditorSection = 2; // Jump to Axis & Settings
            }
        } else {
            // In Info tab: SQUARE re-runs installation & ensures files/autoboot are up-to-date
            if (justPressed & ORBIS_PAD_BUTTON_SQUARE) {
                Installer::runInstallation();
                toastText = "MorylePad reinstalled to /data/payloads/morylepad.bin";
                toastFrames = 180;
            }

            // In Info tab: CROSS or LEFT returns to Color Studio
            if ((justPressed & ORBIS_PAD_BUTTON_CROSS) || (justPressed & ORBIS_PAD_BUTTON_LEFT)) {
                activeTabIndex = 0;
                preferredTabId = TAB_CONTROLLERS;
            }
        }

        // Auto-notify user as soon as an online update is detected
        UpdaterState curUpState = updater.get_state();
        if (lastUpdaterState != UPDATER_UPDATE_AVAILABLE && curUpState == UPDATER_UPDATE_AVAILABLE) {
            toastText = "Update " + updater.get_latest_version() + " found - downloading it for you...";
            toastFrames = 240; // ~4s notification toast
        }
        if (lastUpdaterState != UPDATER_DOWNLOAD_SUCCESS && curUpState == UPDATER_DOWNLOAD_SUCCESS) {
            toastText = "Update " + updater.get_latest_version() + " ready! Install MRL_Pads.pkg from GoldHEN Package Installer";
            toastFrames = 600; // ~10s: this one asks you to do something
        }
        lastUpdaterState = curUpState;

        if (toastFrames > 0) {
            toastFrames--;
        }

        // Render UI
        ui->render(scene, cfg, currentTabId, selectedCard, toastFrames, padData, tester, toastText.c_str(),
                   hasHid, &hidStatus, &hidProfile, remapSelectedRow, remapTestMode, &updater,
                   hasDualSense, dsSelectedCard, colorSelectedCard,
                   ctrlSelectedRow, controllerEditorOpen, controllerEditorSection);

        // Flip & VSync
        scene->SubmitFlip(frameID);
        scene->FrameWait(frameID);
        dismiss_ps4_splash_screen();
        scene->FrameBufferSwap();
        frameID++;
    }

    for (int i = 0; i < 4; i++) {
        if (padHandles[i] >= 0) {
            OrbisPadVibeParam vibe = { 0, 0 };
            scePadSetVibration(padHandles[i], &vibe);
            scePadClose(padHandles[i]);
        }
    }
    send_vibe_to_daemon(0, 0);

    // Gracefully exit back to PS4 shell without CE-34878-0
    sceSystemServiceLoadExec("exit", NULL);
    exit(0);

    return 0;
}
