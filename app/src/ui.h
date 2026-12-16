#pragma once

#include "common/graphics.h"
#include "config_manager.h"
#include "installer.h"
#include "hid_profile.h"
#include "pkg_updater.h"
#include <orbis/Pad.h>
#include <string>

struct ImageRGBA {
    int width;
    int height;
    uint32_t* pixels;
    ImageRGBA() : width(0), height(0), pixels(NULL) {}
};

struct CalibrationState {
    bool active;
    bool completed;
    int currentFrame;
    int totalFrames;
    int maxNoise;
    int suggestedIndex;

    CalibrationState() : active(false), completed(false), currentFrame(0),
                         totalFrames(180), maxNoise(0), suggestedIndex(4) {}
};

struct TesterState {
    int rumbleFrames;
    int rumblePhase;
    int selectedSlot;
    bool slotConnected[4];
    bool slotUsb[4];
    uint8_t slotCount[4];   // devices on this player slot, per scePadGetControllerInformation (0 = not reported)
    char slotUserName[4][48];
    bool buzzViewMode;
    bool testMode;
    CalibrationState calib;

    TesterState() : rumbleFrames(0), rumblePhase(0), selectedSlot(0), buzzViewMode(false), testMode(false) {
        for (int i = 0; i < 4; i++) {
            slotConnected[i] = false;
            slotUsb[i] = false;
            slotCount[i] = 0;
            snprintf(slotUserName[i], sizeof(slotUserName[i]), "Player %d", i + 1);
        }
    }
};

/*
 * How many controllers on player slot s (0-based) are the PS4's own pads rather
 * than MRL Pads virtual ones. The console counts every device on the slot; each
 * daemon entry that is not a Co-Pilot owns one of them. Buzz! handsets share the
 * account in front, so they sit on the same slot as the controller you already
 * had -- counting, instead of "slot taken by the daemon, hide it", is what keeps
 * that controller listed and keeps a handset from being drawn as a DualShock 4.
 */
static inline int native_pads_on_slot(const HidStatus& status, const TesterState& tester, int s) {
    if (s < 0 || s >= 4 || !tester.slotConnected[s]) return 0;
    // Slot s here is the s-th signed-in user. The daemon numbers players by the
    // PS4's player colour instead, and the two disagree whenever users signed in
    // out of colour order -- a buzzer on a profile with colour P1 that signed in second was
    // then counted on nobody's slot and drawn as a DualShock 4. So a daemon pad
    // belongs to this slot by the profile it is on; the number is only a
    // fallback for a profile whose name could not be read.
    const std::string& slotName = tester.slotUserName[s];
    bool slotNamed = slotName.rfind("Player ", 0) != 0;
    int daemonPads = 0;
    for (size_t i = 0; i < status.devices.size(); i++) {
        const DualSenseDeviceInfo& d = status.devices[i];
        if (d.is_copilot) continue;
        // A pad still waiting for a profile (and a Buzz! handset nobody has
        // pressed) is on no account yet, so the console counts it nowhere.
        if (!d.user_confirmed) continue;
        bool here = slotNamed ? (d.user_name == slotName) : (d.player_slot == s + 1);
        if (here) daemonPads++;
    }
    if (tester.slotCount[s] == 0) {
        // Count not reported: the old rule, one device unless the daemon has the slot.
        return daemonPads > 0 ? 0 : 1;
    }
    int natives = (int)tester.slotCount[s] - daemonPads;
    return natives > 0 ? natives : 0;
}

// Rows on the Controllers screen (Buzz! hubs fold into one row): the list and
// the D-pad navigation in main.cpp must agree on this number.
int ui_controller_row_count(const HidStatus& status, const TesterState& tester);

enum AppTabId {
    TAB_CONTROLLERS  = 0,
    TAB_COLOR_STUDIO = 1,
    TAB_DUALSENSE    = 2,
    TAB_SETTINGS     = 3,
    TAB_TESTER       = 4,
    TAB_REMAP_HID    = 5,
    TAB_INFO         = 6
};

class UI {
public:
    UI();
    ~UI();

    bool init(Scene2D* scene);
    void render(Scene2D* scene, const AppConfig& cfg, int currentTabId, int selectedCard,
                int toastFrames, const OrbisPadData& padData, const TesterState& tester,
                const char* toastMsg = NULL,
                bool hidConnected = false, const HidStatus* hidStatus = NULL,
                const HidProfile* hidProfile = NULL, int remapSelectedRow = 0,
                bool remapTestMode = false,
                const PkgUpdater* updater = NULL,
                bool dualsenseConnected = false, int dsSelectedCard = 0,
                int colorSelectedCard = 0,
                int ctrlSelectedRow = 0,
                bool controllerEditorOpen = false,
                int controllerEditorSection = 0);
    void render_wizard(Scene2D* scene, const InstallResult& res, int frameID);
    // Startup update screen. phase: 0 = checking, 1 = downloading, 2 = ready to install.
    void render_update_screen(Scene2D* scene, int phase, int percent, uint64_t received, uint64_t total,
                              const std::string& version, int frameID);

private:
    std::vector<uint32_t> bgBuffer;
    ImageRGBA padPs5Cut;
    ImageRGBA padPs4Cut;
    ImageRGBA padXboxCut;
    ImageRGBA padSwitchCut;
    ImageRGBA padBuzzCut;
    FT_Face fontTitle;
    FT_Face fontSubtitle;
    FT_Face fontCardTitle;
    FT_Face fontCardDesc;
    FT_Face fontValue;
    FT_Face fontFooter;

    ImageRGBA xboxLogo;
    ImageRGBA mrlLogo;
    ImageRGBA mrlLogoLarge;   // startup update screen
    ImageRGBA padPs5;
    ImageRGBA padPs4;
    ImageRGBA padXbox;
    ImageRGBA padSwitch;
    ImageRGBA padBuzz;
    ImageRGBA iconGear;
    ImageRGBA iconInfo;
    ImageRGBA iconSave;
    ImageRGBA iconMode;
    ImageRGBA iconGuide;
    ImageRGBA iconDeadzone;
    ImageRGBA iconSwap;
    ImageRGBA iconRumble;
    ImageRGBA iconRemap;
    ImageRGBA btnArrows;
    ImageRGBA btnCross;
    ImageRGBA btnCircle;
    ImageRGBA btnSquare;
    ImageRGBA btnTriangle;
    ImageRGBA btnOptions;
    ImageRGBA btnShare;
    ImageRGBA btnPs;
    ImageRGBA btnTouchpad;
    ImageRGBA btnL1;
    ImageRGBA btnR1;
    ImageRGBA btnL2;
    ImageRGBA btnR2;
    ImageRGBA btnL3;
    ImageRGBA btnR3;

    ImageRGBA load_icon(const char* path);
    void free_icon(ImageRGBA& img);
    ImageRGBA make_pad_cutout(const ImageRGBA& src);
    const ImageRGBA* pick_pad_image(const std::string& kind) const;
    void init_backdrop();
    void draw_backdrop(Scene2D* scene);
    void draw_image(Scene2D* scene, const ImageRGBA& img, int startX, int startY);
    void draw_image_scaled(Scene2D* scene, const ImageRGBA& img, int dstX, int dstY, int dstW, int dstH);
    void draw_image_opaque(Scene2D* scene, const ImageRGBA& img, int startX, int startY);
    void draw_battery_gauge(Scene2D* scene, int x, int y, int pct, bool charging, bool hasPct);
    void draw_glow_box(Scene2D* scene, int x, int y, int w, int h, int r, Color fill, Color border, Color glowColor);

    void draw_rounded_rect(Scene2D* scene, int x, int y, int w, int h, int r, Color color);
    void draw_rounded_outline(Scene2D* scene, int x, int y, int w, int h, int r, Color color, int thickness);
    void draw_circle(Scene2D* scene, int centerX, int centerY, int radius, Color color);
    void draw_circle_outline(Scene2D* scene, int centerX, int centerY, int radius, Color color, int thickness);
    void draw_btn_badge(Scene2D* scene, int x, int y, int w, int h, const char* label, bool pressed);
    void draw_text(Scene2D* scene, const std::string& text, FT_Face face, int startX, int baselineY, Color color);
    void draw_text_centered(Scene2D* scene, const std::string& text, FT_Face face, int centerX, int baselineY, Color color);
    void draw_text_fitted(Scene2D* scene, const std::string& text, FT_Face face, int startX, int baselineY, int maxWidth, Color color);
    void draw_text_right(Scene2D* scene, const std::string& text, FT_Face face, int rightX, int baselineY, Color color);
    std::string fit_text(Scene2D* scene, const std::string& text, FT_Face face, int maxWidth);
    void draw_footer_legend(Scene2D* scene, FT_Face face, const struct FooterActionItem* items, int count, int rightEdgeX, int midY);

    void draw_brand_emblem(Scene2D* scene, int x, int y, Color accent);
    void draw_gradient_slider(Scene2D* scene, int x, int y, int w, int h, int kind,
                              Color hueCol, int valuePct, bool selected);
    void draw_buzz_4unit_tester(Scene2D* scene, int x, int y, int w, int h,
                                const HidStatus& status, const OrbisPadData& padData, bool compact);
    // Four Buzz! handsets drawn like the real thing; pressed parts light up.
    void draw_buzz_handsets(Scene2D* scene, int x, int y, int w, int h, const HidStatus& status);
    void draw_dualsense_preview(Scene2D* scene, int x, int y, int w, int h,
                                const AppConfig& cfg, const HidStatus& status,
                                const OrbisPadData& padData, uint32_t animTick);
    void draw_inventory_bar(Scene2D* scene, const HidStatus& status);
    void draw_player_dashboard(Scene2D* scene, int x, int y, int w, int h,
                               const AppConfig& cfg, const HidStatus& status,
                               bool dualsenseConnected);

    void render_controllers(Scene2D* scene, const AppConfig& cfg, int selectedRow,
                            const HidStatus& status, const TesterState& tester,
                            bool dualsenseConnected, const OrbisPadData& padData, uint32_t animTick);
    void render_controller_editor(Scene2D* scene, const AppConfig& cfg, int selectedCtrlRow, int editorSection,
                                  int colorCard, int dsCard, int settingsCard, int remapRow, bool remapTestMode,
                                  const HidStatus& status, const HidProfile& profile, const OrbisPadData& padData,
                                  const TesterState& tester, bool hidConnected, bool dualsenseConnected, uint32_t animTick);
    void render_color_studio(Scene2D* scene, const AppConfig& cfg, int selectedCard,
                             const HidStatus& status, bool dualsenseConnected,
                             const OrbisPadData& padData, uint32_t animTick);
    void render_dualsense(Scene2D* scene, const AppConfig& cfg, int selectedCard,
                          const HidStatus& status, bool dualsenseConnected);
    void render_settings(Scene2D* scene, const AppConfig& cfg, int selectedCard, const HidStatus& status);
    void render_tester(Scene2D* scene, const AppConfig& cfg, const OrbisPadData& padData,
                       const TesterState& tester, const HidStatus& status);
    void render_remap(Scene2D* scene, const HidStatus& status, const HidProfile& profile,
                      int selectedRow, const OrbisPadData& padData, bool testMode = false);
};
