#include "ui.h"
#include "onefamily_version.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <algorithm>
#include <queue>

#ifndef STBI_INCLUDE_STB_IMAGE_H
#define STBI_NO_STDIO
#include <stb/stb_image.h>
#endif

static const int SCREEN_W        = 1920;
static const int SCREEN_H        = 1080;

// Strictly inside PS4 92% TV Overscan Safe Box (76..1844, 47..1020) with breathing margin
static const int SAFE_X          = 88;
static const int SAFE_R          = 1832;
static const int SAFE_W          = SAFE_R - SAFE_X; // 1744 px
static const int CONTENT_TOP_Y   = 136;
static const int CONTENT_BOT_Y   = 836;
static const int FOOTER_DIV_Y    = 912;

static const Color COLOR_BG_DEEP        = { 5, 11, 22 };
static const Color COLOR_GLASS_PANEL    = { 10, 18, 34 };
static const Color COLOR_GLASS_BORDER   = { 30, 48, 78 };
static const Color COLOR_CARD_BG        = { 13, 23, 42 };
static const Color COLOR_CARD_SEL       = { 18, 39, 74 };
static const Color COLOR_CARD_BORDER    = { 34, 56, 92 };
static const Color COLOR_CARD_WELL      = { 9, 16, 30 };

static const Color COLOR_BLUE_MAIN      = { 14, 132, 255 };
static const Color COLOR_BLUE_BRIGHT    = { 86, 178, 255 };
static const Color COLOR_BLUE_GLOW      = { 32, 148, 255 };
static const Color COLOR_BLUE_DARK      = { 16, 46, 96 };

static const Color COLOR_WHITE          = { 244, 248, 255 };
static const Color COLOR_TEXT_MUTED     = { 150, 170, 200 };
static const Color COLOR_TEXT_DIM       = { 112, 134, 166 };
static const Color COLOR_DIVIDER        = { 28, 46, 76 };
static const Color COLOR_OK_GREEN       = { 38, 214, 118 };
static const Color COLOR_WARN_AMBER     = { 255, 186, 56 };
static const Color COLOR_ERR_RED        = { 242, 76, 92 };

struct FooterActionItem {
    const ImageRGBA* icon;
    const char* label;
    Color textColor;
};

struct UiControllerEntry {
    int slot;
    std::string kind;
    std::string name;
    std::string conn;
    std::string userName;
    std::string mac;
    int batteryPct;      // -1 when wired/no battery sensor
    bool batteryCharging;
    bool confirmed;
    bool isCopilot;
    bool extendedMode;
    bool isVirtual;
    // One row stands for a whole Buzz! hub (up to 4 handsets) instead of four rows.
    bool isBuzzHub;
    int buzzCount;             // handsets on this hub
    int buzzJoined;            // handsets that have been pressed and joined
    bool buzzOn[4];            // handset b joined
    std::string buzzUser[4];   // profile each joined handset is on

    UiControllerEntry() : slot(1), batteryPct(-1), batteryCharging(false), confirmed(false),
                          isCopilot(false), extendedMode(false), isVirtual(false),
                          isBuzzHub(false), buzzCount(0), buzzJoined(0) {
        for (int i = 0; i < 4; i++) buzzOn[i] = false;
    }
};

static Color hsv_to_color(float hueDeg, float sat, float val) {
    float h = fmodf(fmodf(hueDeg, 360.0f) + 360.0f, 360.0f) / 60.0f;
    float s = sat < 0.0f ? 0.0f : (sat > 1.0f ? 1.0f : sat);
    float v = val < 0.0f ? 0.0f : (val > 1.0f ? 1.0f : val);
    int i = (int)floorf(h);
    float f = h - (float)i;
    float p = v * (1.0f - s);
    float q = v * (1.0f - s * f);
    float t = v * (1.0f - s * (1.0f - f));
    float r = 0, g = 0, b = 0;
    switch (i % 6) {
        case 0: r = v; g = t; b = p; break;
        case 1: r = q; g = v; b = p; break;
        case 2: r = p; g = v; b = t; break;
        case 3: r = p; g = q; b = v; break;
        case 4: r = t; g = p; b = v; break;
        default:r = v; g = p; b = q; break;
    }
    return Color{ (uint8_t)roundf(r * 255.0f), (uint8_t)roundf(g * 255.0f), (uint8_t)roundf(b * 255.0f) };
}

static Color blend_color(Color a, Color b, float t) {
    if (t <= 0.0f) return a;
    if (t >= 1.0f) return b;
    return Color{
        (uint8_t)roundf(a.r + (b.r - a.r) * t),
        (uint8_t)roundf(a.g + (b.g - a.g) * t),
        (uint8_t)roundf(a.b + (b.b - a.b) * t)
    };
}

static std::string safe_opt(const std::vector<std::string>& opts, int idx, const char* fallback = "") {
    if (opts.empty()) return fallback;
    if (idx < 0 || idx >= (int)opts.size()) return opts[0];
    return opts[idx];
}

static Color player_slot_color(int playerSlot) {
    switch (playerSlot) {
        case 2:  return Color{ 235, 62, 68 };
        case 3:  return Color{ 44, 212, 118 };
        case 4:  return Color{ 176, 98, 255 };
        default: return Color{ 28, 138, 255 };
    }
}

static void resolve_live_rgb(const AppConfig& cfg, uint32_t animTick, Color& outCol, Color& outAccent) {
    int r = cfg.ds_custom_r < 0 ? 0 : (cfg.ds_custom_r > 255 ? 255 : cfg.ds_custom_r);
    int g = cfg.ds_custom_g < 0 ? 0 : (cfg.ds_custom_g > 255 ? 255 : cfg.ds_custom_g);
    int b = cfg.ds_custom_b < 0 ? 0 : (cfg.ds_custom_b > 255 ? 255 : cfg.ds_custom_b);
    Color primary = { (uint8_t)r, (uint8_t)g, (uint8_t)b };
    int secIdx = cfg.ds_secondary_color;
    if (secIdx < 0 || secIdx > 9) secIdx = 7;
    Color secondary = {
        ConfigManager::DS_PRESET_RGB[secIdx][0],
        ConfigManager::DS_PRESET_RGB[secIdx][1],
        ConfigManager::DS_PRESET_RGB[secIdx][2]
    };
    outAccent = primary;
    int spd = cfg.ds_fx_speed;
    if (spd < 1) spd = 1;
    if (spd > 10) spd = 10;
    float speedMul = 0.35f + (float)spd * 0.18f;

    switch (cfg.ds_lightbar_mode) {
        case 0:
            outCol = cfg.ds_per_controller_color ? COLOR_BLUE_MAIN : primary;
            outAccent = outCol;
            break;
        case 1:
            outCol = primary;
            break;
        case 2:
            outCol = hsv_to_color((float)animTick * 2.2f * speedMul, 1.0f, 1.0f);
            outAccent = outCol;
            break;
        case 3: {
            float p = 0.5f + 0.5f * sinf((float)animTick * 0.055f * speedMul);
            float gain = 0.22f + 0.78f * p;
            outCol = Color{ (uint8_t)(primary.r * gain), (uint8_t)(primary.g * gain), (uint8_t)(primary.b * gain) };
            break;
        }
        case 4: {
            float p = 0.5f + 0.5f * sinf((float)animTick * 0.048f * speedMul);
            outCol = blend_color(primary, secondary, p);
            outAccent = outCol;
            break;
        }
        case 5:
            outCol = COLOR_OK_GREEN;
            outAccent = COLOR_OK_GREEN;
            break;
        case 6:
            outCol = blend_color(primary, secondary, 0.25f);
            outAccent = secondary;
            break;
        case 7:
            outCol = ((animTick / (uint32_t)(10 - (spd > 7 ? 7 : spd))) & 1U) ? Color{ 255, 42, 62 } : Color{ 22, 128, 255 };
            outAccent = outCol;
            break;
        case 8:
        default:
            outCol = Color{ 20, 28, 42 };
            outAccent = COLOR_BLUE_MAIN;
            break;
    }
    int br = cfg.ds_lightbar_brightness;
    if (br < 5) br = 5;
    if (br > 100) br = 100;
    if (cfg.ds_lightbar_mode != 8) {
        float bf = (float)br / 100.0f;
        outCol = Color{ (uint8_t)(outCol.r * bf), (uint8_t)(outCol.g * bf), (uint8_t)(outCol.b * bf) };
    }
}

UI::UI()
    : fontTitle(NULL), fontSubtitle(NULL), fontCardTitle(NULL),
      fontCardDesc(NULL), fontValue(NULL), fontFooter(NULL) {
}

UI::~UI() {
    free_icon(xboxLogo);
    free_icon(mrlLogo);
    free_icon(mrlLogoLarge);
    free_icon(padPs5);
    free_icon(padPs4);
    free_icon(padXbox);
    free_icon(padSwitch);
    free_icon(padBuzz);
    free_icon(padPs5Cut);
    free_icon(padPs4Cut);
    free_icon(padXboxCut);
    free_icon(padSwitchCut);
    free_icon(padBuzzCut);
    free_icon(iconGear);
    free_icon(iconInfo);
    free_icon(iconSave);
    free_icon(iconMode);
    free_icon(iconGuide);
    free_icon(iconDeadzone);
    free_icon(iconSwap);
    free_icon(iconRumble);
    free_icon(iconRemap);
    free_icon(btnArrows);
    free_icon(btnCross);
    free_icon(btnCircle);
    free_icon(btnSquare);
    free_icon(btnTriangle);
    free_icon(btnOptions);
    free_icon(btnShare);
    free_icon(btnPs);
    free_icon(btnTouchpad);
    free_icon(btnL1);
    free_icon(btnR1);
    free_icon(btnL2);
    free_icon(btnR2);
    free_icon(btnL3);
    free_icon(btnR3);
#ifndef MORYLE_HOST_PREVIEW
    FT_Face faces[6] = { fontTitle, fontSubtitle, fontCardTitle, fontCardDesc, fontValue, fontFooter };
    for (int i = 0; i < 6; i++) {
        if (faces[i]) FT_Done_Face(faces[i]);
    }
#endif
}

ImageRGBA UI::load_icon(const char* path) {
    ImageRGBA res;
    std::string resolvedPath(path);
#ifdef MORYLE_HOST_PREVIEW
    const std::string pfx = "/app0/";
    if (resolvedPath.compare(0, pfx.size(), pfx) == 0) {
        std::string rel = resolvedPath.substr(pfx.size());
        const char* bases[] = { "OneFamily/app/", "app/", "../../app/", "../app/" };
        for (int bi = 0; bi < 4; bi++) {
            std::string cand = std::string(bases[bi]) + rel;
            FILE* tf = fopen(cand.c_str(), "rb");
            if (tf) { fclose(tf); resolvedPath = cand; break; }
        }
    }
#endif
    FILE* fp = fopen(resolvedPath.c_str(), "rb");
    if (!fp) return res;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0) { fclose(fp); return res; }
    std::vector<uint8_t> buf((size_t)sz);
    fread(buf.data(), 1, (size_t)sz, fp);
    fclose(fp);
    int w = 0, h = 0, ch = 0;
    res.pixels = (uint32_t*)stbi_load_from_memory(buf.data(), (int)sz, &w, &h, &ch, 4);
    res.width = w;
    res.height = h;
    return res;
}

void UI::free_icon(ImageRGBA& img) {
    if (img.pixels) {
        stbi_image_free(img.pixels);
        img.pixels = NULL;
    }
    img.width = 0;
    img.height = 0;
}

// Removes outer studio backdrop (#141C2B) connected to image borders using 4-way BFS floodfill
// + smooth 1px edge feathering so interior dark plastics on PS4/Xbox/Buzz stay 100% intact.
ImageRGBA UI::make_pad_cutout(const ImageRGBA& src) {
    ImageRGBA out;
    if (!src.pixels || src.width <= 0 || src.height <= 0) return out;
    int w = src.width, h = src.height;
    out.width = w;
    out.height = h;
    out.pixels = (uint32_t*)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (!out.pixels) { out.width = out.height = 0; return out; }
    memcpy(out.pixels, src.pixels, (size_t)w * (size_t)h * sizeof(uint32_t));

    std::vector<uint8_t> visited((size_t)w * (size_t)h, 0);
    std::queue<int> q;

    auto colorDist = [&](int idx) -> int {
        uint32_t p = src.pixels[idx];
        int r = (int)(p & 0xFFU);
        int g = (int)((p >> 8) & 0xFFU);
        int b = (int)((p >> 16) & 0xFFU);
        return abs(r - 20) + abs(g - 28) + abs(b - 43);
    };

    for (int x = 0; x < w; x++) {
        int top = x;
        int bot = (h - 1) * w + x;
        if (colorDist(top) <= 28) { visited[top] = 1; q.push(top); }
        if (colorDist(bot) <= 28 && !visited[bot]) { visited[bot] = 1; q.push(bot); }
    }
    for (int y = 0; y < h; y++) {
        int lft = y * w;
        int rgt = y * w + (w - 1);
        if (colorDist(lft) <= 28 && !visited[lft]) { visited[lft] = 1; q.push(lft); }
        if (colorDist(rgt) <= 28 && !visited[rgt]) { visited[rgt] = 1; q.push(rgt); }
    }

    while (!q.empty()) {
        int idx = q.front();
        q.pop();
        out.pixels[idx] &= 0x00FFFFFFU; // alpha = 0
        int x = idx % w;
        int y = idx / w;
        const int dx[4] = { -1, 1, 0, 0 };
        const int dy[4] = { 0, 0, -1, 1 };
        for (int k = 0; k < 4; k++) {
            int nx = x + dx[k], ny = y + dy[k];
            if (nx >= 0 && nx < w && ny >= 0 && ny < h) {
                int nidx = ny * w + nx;
                if (!visited[nidx] && colorDist(nidx) <= 26) {
                    visited[nidx] = 1;
                    q.push(nidx);
                }
            }
        }
    }

    // 1px soft anti-aliased halo on pixels bordering the transparent cutout
    for (int y = 1; y < h - 1; y++) {
        for (int x = 1; x < w - 1; x++) {
            int idx = y * w + x;
            if (visited[idx]) continue;
            bool touchesBg = visited[idx - 1] || visited[idx + 1] || visited[idx - w] || visited[idx + w];
            if (touchesBg) {
                int d = colorDist(idx);
                if (d < 64) {
                    int a = ((d - 22) * 255) / 42;
                    if (a < 24) a = 24;
                    if (a > 235) a = 235;
                    out.pixels[idx] = (out.pixels[idx] & 0x00FFFFFFU) | ((uint32_t)a << 24);
                }
            }
        }
    }
    return out;
}

const ImageRGBA* UI::pick_pad_image(const std::string& kind) const {
    if (kind == "ps4" || kind == "ds4" || kind == "ds4_usb" || kind == "ds3") return &padPs4Cut;
    if (kind == "xbox" || kind == "xbox360" || kind == "xboxone") return &padXboxCut;
    if (kind == "buzz") return &padBuzzCut;
    if (kind == "switch" || kind == "switch_pro") return &padSwitchCut;
    return &padPs5Cut;
}

void UI::init_backdrop() {
    bgBuffer.resize((size_t)SCREEN_W * (size_t)SCREEN_H);
    for (int y = 0; y < SCREEN_H; y++) {
        float ny = (float)y / (float)SCREEN_H;
        // Subtle horizon curve glow across middle/top
        float wave = expf(-powf((ny - 0.16f) * 3.1f, 2.0f));
        float lowerWave = expf(-powf((ny - 0.85f) * 5.2f, 2.0f));
        for (int x = 0; x < SCREEN_W; x++) {
            float nx = (float)x / (float)SCREEN_W;
            // Right hero showcase ambient spotlight
            float dxH = (nx - 0.80f) * 1.65f;
            float dyH = (ny - 0.45f) * 1.30f;
            float heroSpot = expf(-(dxH * dxH + dyH * dyH) * 2.4f);
            // Left header radial bloom
            float dxL = (nx - 0.14f) * 1.9f;
            float dyL = (ny - 0.08f) * 2.6f;
            float leftBloom = expf(-(dxL * dxL + dyL * dyL) * 2.8f);

            float glow = wave * 0.42f + heroSpot * 0.48f + leftBloom * 0.34f + lowerWave * 0.14f;
            int r = (int)(4.0f + glow * 10.0f);
            int g = (int)(9.0f + glow * 26.0f);
            int b = (int)(20.0f + glow * 64.0f);
            if (r > 255) r = 255;
            if (g > 255) g = 255;
            if (b > 255) b = 255;
            bgBuffer[(size_t)y * SCREEN_W + x] = 0xFF000000U | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
        }
    }
}

void UI::draw_backdrop(Scene2D* scene) {
    if (!scene) return;
    if (!bgBuffer.empty()) {
        scene->CopyToActiveBuffer(bgBuffer.data());
    } else {
        scene->FrameBufferFill(COLOR_BG_DEEP);
    }
}

bool UI::init(Scene2D* scene) {
    if (!scene) return false;
    const char* fPath = "/app0/assets/fonts/font.ttf";
    if (!scene->InitFont(&fontTitle, fPath, 30)) return false;
    if (!scene->InitFont(&fontSubtitle, fPath, 19)) return false;
    if (!scene->InitFont(&fontCardTitle, fPath, 21)) return false;
    if (!scene->InitFont(&fontCardDesc, fPath, 16)) return false;
    if (!scene->InitFont(&fontValue, fPath, 20)) return false;
    if (!scene->InitFont(&fontFooter, fPath, 16)) return false;

    init_backdrop();

    xboxLogo     = load_icon("/app0/assets/icons/xbox_logo.png");
    mrlLogo      = load_icon("/app0/assets/icons/mrl_logo.png");
    mrlLogoLarge = load_icon("/app0/assets/icons/mrl_logo_large.png");
    padPs5       = load_icon("/app0/assets/images/pad_ps5.png");
    padPs4       = load_icon("/app0/assets/images/pad_ps4.png");
    padXbox      = load_icon("/app0/assets/images/pad_xbox.png");
    padSwitch    = load_icon("/app0/assets/images/pad_switch.png");
    padBuzz      = load_icon("/app0/assets/images/pad_buzz.png");

    padPs5Cut    = make_pad_cutout(padPs5);
    padPs4Cut    = make_pad_cutout(padPs4);
    padXboxCut   = make_pad_cutout(padXbox);
    padSwitchCut = make_pad_cutout(padSwitch);
    padBuzzCut   = make_pad_cutout(padBuzz);

    iconGear     = load_icon("/app0/assets/icons/icon_gear.png");
    iconInfo     = load_icon("/app0/assets/icons/icon_info.png");
    iconSave     = load_icon("/app0/assets/icons/icon_save.png");
    iconMode     = load_icon("/app0/assets/icons/card_icon_mode.png");
    iconGuide    = load_icon("/app0/assets/icons/card_icon_guide.png");
    iconDeadzone = load_icon("/app0/assets/icons/card_icon_deadzone.png");
    iconSwap     = load_icon("/app0/assets/icons/card_icon_swap.png");
    iconRumble   = load_icon("/app0/assets/icons/card_icon_rumble.png");
    iconRemap    = load_icon("/app0/assets/icons/card_icon_remap.png");

    btnArrows    = load_icon("/app0/assets/icons/btn_arrows.png");
    btnCross     = load_icon("/app0/assets/icons/btn_cross_blue.png");
    btnCircle    = load_icon("/app0/assets/icons/btn_circle.png");
    btnSquare    = load_icon("/app0/assets/icons/btn_square.png");
    btnTriangle  = load_icon("/app0/assets/icons/btn_triangle.png");
    btnOptions   = load_icon("/app0/assets/icons/btn_options.png");
    btnShare     = load_icon("/app0/assets/icons/btn_share.png");
    btnPs        = load_icon("/app0/assets/icons/btn_ps.png");
    btnTouchpad  = load_icon("/app0/assets/icons/btn_touchpad.png");
    btnL1        = load_icon("/app0/assets/icons/btn_l1.png");
    btnR1        = load_icon("/app0/assets/icons/btn_r1.png");
    btnL2        = load_icon("/app0/assets/icons/btn_l2.png");
    btnR2        = load_icon("/app0/assets/icons/btn_r2.png");
    btnL3        = load_icon("/app0/assets/icons/btn_l3.png");
    btnR3        = load_icon("/app0/assets/icons/btn_r3.png");
    return true;
}

void UI::draw_image(Scene2D* scene, const ImageRGBA& img, int startX, int startY) {
    if (!scene || !img.pixels || img.width <= 0 || img.height <= 0) return;
    for (int y = 0; y < img.height; y++) {
        int dy = startY + y;
        if (dy < 0 || dy >= SCREEN_H) continue;
        for (int x = 0; x < img.width; x++) {
            int dx = startX + x;
            if (dx < 0 || dx >= SCREEN_W) continue;
            uint32_t p = img.pixels[y * img.width + x];
            uint8_t a = (uint8_t)((p >> 24) & 0xFFU);
            if (a == 0) continue;
            Color c = { (uint8_t)(p & 0xFFU), (uint8_t)((p >> 8) & 0xFFU), (uint8_t)((p >> 16) & 0xFFU) };
            if (a == 255) scene->DrawPixel(dx, dy, c);
            else scene->DrawPixelBlend(dx, dy, c, a);
        }
    }
}

void UI::draw_image_scaled(Scene2D* scene, const ImageRGBA& img, int dstX, int dstY, int dstW, int dstH) {
    if (!scene || !img.pixels || img.width <= 0 || img.height <= 0 || dstW <= 0 || dstH <= 0) return;
    for (int y = 0; y < dstH; y++) {
        int py = dstY + y;
        if (py < 0 || py >= SCREEN_H) continue;
        float sy = ((float)y + 0.5f) * (float)img.height / (float)dstH - 0.5f;
        int y0 = (int)floorf(sy);
        int y1 = y0 + 1;
        float fy = sy - (float)y0;
        if (y0 < 0) y0 = 0;
        if (y1 >= img.height) y1 = img.height - 1;
        for (int x = 0; x < dstW; x++) {
            int px = dstX + x;
            if (px < 0 || px >= SCREEN_W) continue;
            float sx = ((float)x + 0.5f) * (float)img.width / (float)dstW - 0.5f;
            int x0 = (int)floorf(sx);
            int x1 = x0 + 1;
            float fx = sx - (float)x0;
            if (x0 < 0) x0 = 0;
            if (x1 >= img.width) x1 = img.width - 1;

            uint32_t p00 = img.pixels[y0 * img.width + x0];
            uint32_t p10 = img.pixels[y0 * img.width + x1];
            uint32_t p01 = img.pixels[y1 * img.width + x0];
            uint32_t p11 = img.pixels[y1 * img.width + x1];

            float w00 = (1.0f - fx) * (1.0f - fy);
            float w10 = fx * (1.0f - fy);
            float w01 = (1.0f - fx) * fy;
            float w11 = fx * fy;

            float a = ((p00 >> 24) & 0xFFU) * w00 + ((p10 >> 24) & 0xFFU) * w10 +
                      ((p01 >> 24) & 0xFFU) * w01 + ((p11 >> 24) & 0xFFU) * w11;
            if (a < 2.0f) continue;

            float r = ((p00 & 0xFFU) * w00 * ((p00 >> 24) & 0xFFU) +
                       (p10 & 0xFFU) * w10 * ((p10 >> 24) & 0xFFU) +
                       (p01 & 0xFFU) * w01 * ((p01 >> 24) & 0xFFU) +
                       (p11 & 0xFFU) * w11 * ((p11 >> 24) & 0xFFU)) / a;
            float g = (((p00 >> 8) & 0xFFU) * w00 * ((p00 >> 24) & 0xFFU) +
                       ((p10 >> 8) & 0xFFU) * w10 * ((p10 >> 24) & 0xFFU) +
                       ((p01 >> 8) & 0xFFU) * w01 * ((p01 >> 24) & 0xFFU) +
                       ((p11 >> 8) & 0xFFU) * w11 * ((p11 >> 24) & 0xFFU)) / a;
            float b = (((p00 >> 16) & 0xFFU) * w00 * ((p00 >> 24) & 0xFFU) +
                       ((p10 >> 16) & 0xFFU) * w10 * ((p10 >> 24) & 0xFFU) +
                       ((p01 >> 16) & 0xFFU) * w01 * ((p01 >> 24) & 0xFFU) +
                       ((p11 >> 16) & 0xFFU) * w11 * ((p11 >> 24) & 0xFFU)) / a;

            Color c = { (uint8_t)roundf(r), (uint8_t)roundf(g), (uint8_t)roundf(b) };
            uint8_t alpha = (uint8_t)(a > 255.0f ? 255 : (int)roundf(a));
            if (alpha == 255) scene->DrawPixel(px, py, c);
            else scene->DrawPixelBlend(px, py, c, alpha);
        }
    }
}

void UI::draw_image_opaque(Scene2D* scene, const ImageRGBA& img, int startX, int startY) {
    if (!scene || !img.pixels || img.width <= 0 || img.height <= 0) return;
    for (int y = 0; y < img.height; y++) {
        int dy = startY + y;
        if (dy < 0 || dy >= SCREEN_H) continue;
        for (int x = 0; x < img.width; x++) {
            int dx = startX + x;
            if (dx < 0 || dx >= SCREEN_W) continue;
            uint32_t p = img.pixels[y * img.width + x];
            scene->DrawPixel(dx, dy, Color{ (uint8_t)(p & 0xFFU), (uint8_t)((p >> 8) & 0xFFU), (uint8_t)((p >> 16) & 0xFFU) });
        }
    }
}

static inline float sdf_rounded_box(float px, float py, float cx, float cy, float hx, float hy, float r) {
    float qx = fabsf(px - cx) - (hx - r);
    float qy = fabsf(py - cy) - (hy - r);
    float outDist = sqrtf((qx > 0.0f ? qx * qx : 0.0f) + (qy > 0.0f ? qy * qy : 0.0f));
    float inDist = fminf(fmaxf(qx, qy), 0.0f);
    return outDist + inDist - r;
}

void UI::draw_rounded_rect(Scene2D* scene, int x, int y, int w, int h, int r, Color color) {
    if (!scene || w <= 0 || h <= 0) return;
    if (r <= 0) { scene->DrawRectangle(x, y, w, h, color); return; }
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (w > 2 * r) scene->DrawRectangle(x + r, y, w - 2 * r, h, color);
    if (h > 2 * r) {
        scene->DrawRectangle(x, y + r, r, h - 2 * r, color);
        scene->DrawRectangle(x + w - r, y + r, r, h - 2 * r, color);
    }
    float cx = (float)x + (float)w * 0.5f, cy = (float)y + (float)h * 0.5f;
    float hx = (float)w * 0.5f, hy = (float)h * 0.5f, fr = (float)r;
    int corners[4][2] = { { x, y }, { x + w - r, y }, { x, y + h - r }, { x + w - r, y + h - r } };
    for (int c = 0; c < 4; c++) {
        for (int py = corners[c][1]; py < corners[c][1] + r; py++) {
            for (int px = corners[c][0]; px < corners[c][0] + r; px++) {
                float d = sdf_rounded_box((float)px + 0.5f, (float)py + 0.5f, cx, cy, hx, hy, fr);
                if (d <= -0.5f) scene->DrawPixel(px, py, color);
                else if (d < 0.7f) scene->DrawPixelBlend(px, py, color, (uint8_t)((0.7f - d) * 255.0f / 1.2f));
            }
        }
    }
}

void UI::draw_rounded_outline(Scene2D* scene, int x, int y, int w, int h, int r, Color color, int thickness) {
    if (!scene || w <= 0 || h <= 0 || thickness <= 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    scene->DrawRectangle(x + r, y, w - 2 * r, thickness, color);
    scene->DrawRectangle(x + r, y + h - thickness, w - 2 * r, thickness, color);
    scene->DrawRectangle(x, y + r, thickness, h - 2 * r, color);
    scene->DrawRectangle(x + w - thickness, y + r, thickness, h - 2 * r, color);
    float cx = (float)x + (float)w * 0.5f, cy = (float)y + (float)h * 0.5f;
    float hx = (float)w * 0.5f, hy = (float)h * 0.5f, fr = (float)r, ft = (float)thickness;
    int pad = r + thickness + 1;
    int corners[4][2] = { { x, y }, { x + w - pad, y }, { x, y + h - pad }, { x + w - pad, y + h - pad } };
    for (int c = 0; c < 4; c++) {
        for (int py = corners[c][1]; py < corners[c][1] + pad; py++) {
            for (int px = corners[c][0]; px < corners[c][0] + pad; px++) {
                bool inCorner = (px < x + r || px >= x + w - r) || (py < y + r || py >= y + h - r);
                if (!inCorner) continue;
                float d = sdf_rounded_box((float)px + 0.5f, (float)py + 0.5f, cx, cy, hx, hy, fr);
                if (d >= -ft && d <= 0.0f) scene->DrawPixel(px, py, color);
                else if (d > 0.0f && d < 0.9f) scene->DrawPixelBlend(px, py, color, (uint8_t)((0.9f - d) * 255.0f / 0.9f));
                else if (d < -ft && d > -ft - 0.9f) scene->DrawPixelBlend(px, py, color, (uint8_t)((d + ft + 0.9f) * 255.0f / 0.9f));
            }
        }
    }
}

void UI::draw_glow_box(Scene2D* scene, int x, int y, int w, int h, int r, Color fill, Color border, Color glowColor) {
    if (!scene) return;
    for (int g = 6; g >= 2; g -= 2) {
        int ox = x - g, oy = y - g, ow = w + 2 * g, oh = h + 2 * g;
        uint8_t alpha = (uint8_t)(42 - g * 5);
        for (int px = ox + r; px < ox + ow - r; px++) {
            scene->DrawPixelBlend(px, oy, glowColor, alpha);
            scene->DrawPixelBlend(px, oy + oh - 1, glowColor, alpha);
        }
        for (int py = oy + r; py < oy + oh - r; py++) {
            scene->DrawPixelBlend(ox, py, glowColor, alpha);
            scene->DrawPixelBlend(ox + ow - 1, py, glowColor, alpha);
        }
    }
    draw_rounded_rect(scene, x, y, w, h, r, fill);
    draw_rounded_outline(scene, x, y, w, h, r, border, 2);
}

void UI::draw_circle(Scene2D* scene, int cx, int cy, int r, Color color) {
    if (!scene || r <= 0) return;
    for (int dy = -r - 1; dy <= r + 1; dy++) {
        for (int dx = -r - 1; dx <= r + 1; dx++) {
            float d = sqrtf((float)(dx * dx + dy * dy)) - (float)r;
            if (d <= -0.5f) scene->DrawPixel(cx + dx, cy + dy, color);
            else if (d < 0.7f) scene->DrawPixelBlend(cx + dx, cy + dy, color, (uint8_t)((0.7f - d) * 255.0f / 1.2f));
        }
    }
}

void UI::draw_circle_outline(Scene2D* scene, int cx, int cy, int r, Color color, int thickness) {
    if (!scene || r <= 0) return;
    for (int dy = -r - 2; dy <= r + 2; dy++) {
        for (int dx = -r - 2; dx <= r + 2; dx++) {
            float d = sqrtf((float)(dx * dx + dy * dy));
            if (d <= (float)r && d >= (float)(r - thickness)) scene->DrawPixel(cx + dx, cy + dy, color);
        }
    }
}

void UI::draw_btn_badge(Scene2D* scene, int x, int y, int w, int h, const char* label, bool pressed) {
    Color bg = pressed ? COLOR_BLUE_MAIN : Color{ 20, 32, 54 };
    Color border = pressed ? COLOR_WHITE : COLOR_CARD_BORDER;
    draw_rounded_rect(scene, x, y, w, h, 8, bg);
    draw_rounded_outline(scene, x, y, w, h, 8, border, pressed ? 2 : 1);
    if (label && fontCardDesc) {
        draw_text_centered(scene, label, fontCardDesc, x + w / 2, y + (h / 2) + 6, pressed ? COLOR_WHITE : COLOR_TEXT_MUTED);
    }
}

void UI::draw_battery_gauge(Scene2D* scene, int x, int y, int pct, bool charging, bool hasPct) {
    if (!scene) return;
    Color fill = !hasPct ? COLOR_BLUE_BRIGHT : (charging ? COLOR_BLUE_BRIGHT : (pct > 50 ? COLOR_OK_GREEN : (pct >= 20 ? COLOR_WARN_AMBER : COLOR_ERR_RED)));
    Color frame = Color{ 190, 212, 240 };
    // Crisp battery shell 32x16 + nub
    draw_rounded_outline(scene, x, y, 30, 16, 3, frame, 2);
    scene->DrawRectangle(x + 30, y + 4, 3, 8, frame);
    int innerMax = 24;
    int clamped = hasPct ? (pct < 0 ? 0 : (pct > 100 ? 100 : pct)) : 100;
    int fillW = (clamped * innerMax) / 100;
    if (fillW < 3 && clamped > 0) fillW = 3;
    if (fillW > 0) scene->DrawRectangle(x + 3, y + 3, fillW, 10, fill);
}

void UI::draw_text(Scene2D* scene, const std::string& text, FT_Face face, int startX, int baselineY, Color color) {
    if (!scene || !face || text.empty()) return;
    scene->DrawText((char*)text.c_str(), face, startX, baselineY, Color{ 0, 0, 0 }, color);
}

void UI::draw_text_centered(Scene2D* scene, const std::string& text, FT_Face face, int centerX, int baselineY, Color color) {
    if (!scene || !face || text.empty()) return;
    int w = scene->GetTextWidth(text.c_str(), face);
    draw_text(scene, text, face, centerX - (w / 2), baselineY, color);
}

std::string UI::fit_text(Scene2D* scene, const std::string& text, FT_Face face, int maxWidth) {
    if (!scene || !face || text.empty() || maxWidth <= 0) return "";
    if (scene->GetTextWidth(text.c_str(), face) <= maxWidth) return text;
    std::string out = text;
    while (out.size() > 3) {
        out.pop_back();
        while (!out.empty() && ((uint8_t)out.back() & 0xC0) == 0x80) out.pop_back();
        std::string cand = out + "...";
        if (scene->GetTextWidth(cand.c_str(), face) <= maxWidth) return cand;
    }
    return "...";
}

void UI::draw_text_fitted(Scene2D* scene, const std::string& text, FT_Face face, int startX, int baselineY, int maxWidth, Color color) {
    std::string fitted = fit_text(scene, text, face, maxWidth);
    if (!fitted.empty()) draw_text(scene, fitted, face, startX, baselineY, color);
}

void UI::draw_text_right(Scene2D* scene, const std::string& text, FT_Face face, int rightX, int baselineY, Color color) {
    if (!scene || !face || text.empty()) return;
    int w = scene->GetTextWidth(text.c_str(), face);
    draw_text(scene, text, face, rightX - w, baselineY, color);
}

// Measures every badge + label accurately and right-aligns strictly inside rightEdgeX (zero TV overflow)
void UI::draw_footer_legend(Scene2D* scene, FT_Face face, const FooterActionItem* items, int count, int rightEdgeX, int midY) {
    if (!scene || !face || !items || count <= 0) return;
    const int labelGap = 8;
    const int itemGap = 24;
    int widths[12];
    int iconWidths[12];
    int totalW = 0;
    for (int i = 0; i < count && i < 12; i++) {
        int iw = (items[i].icon && items[i].icon->pixels && items[i].icon->width > 0) ? items[i].icon->width : 0;
        iconWidths[i] = iw;
        int lw = scene->GetTextWidth(items[i].label, face);
        widths[i] = iw + (iw > 0 ? labelGap : 0) + lw;
        totalW += widths[i];
        if (i + 1 < count) totalW += itemGap;
    }
    int curX = rightEdgeX - totalW - 4;
    int baselineY = midY + 6;
    for (int i = 0; i < count && i < 12; i++) {
        if (iconWidths[i] > 0) {
            draw_image(scene, *items[i].icon, curX, midY - items[i].icon->height / 2);
            draw_text(scene, items[i].label, face, curX + iconWidths[i] + labelGap, baselineY, items[i].textColor);
        } else {
            draw_text(scene, items[i].label, face, curX, baselineY, items[i].textColor);
        }
        curX += widths[i] + itemGap;
    }
}

void UI::draw_brand_emblem(Scene2D* scene, int x, int y, Color accent) {
    if (!scene) return;
    // Sleek geometric folded M-ribbon logo matching MorylePad Studio badge
    draw_rounded_rect(scene, x, y, 52, 52, 13, Color{ 11, 24, 52 });
    draw_rounded_outline(scene, x, y, 52, 52, 13, accent, 2);
    Color hi = COLOR_BLUE_BRIGHT;
    scene->DrawRectangle(x + 11, y + 14, 7, 25, COLOR_BLUE_MAIN);
    scene->DrawRectangle(x + 34, y + 14, 7, 25, COLOR_BLUE_MAIN);
    for (int s = 0; s < 10; s++) {
        scene->DrawRectangle(x + 16 + s, y + 15 + s, 5, 6, hi);
        scene->DrawRectangle(x + 31 - s, y + 15 + s, 5, 6, hi);
    }
}

void UI::draw_gradient_slider(Scene2D* scene, int x, int y, int w, int h, int kind,
                              Color hueCol, int valuePct, bool selected) {
    if (!scene || w < 24 || h < 8) return;
    int trackH = (h > 14) ? 14 : h;
    int trackY = y + (h - trackH) / 2;
    int rad = trackH / 2;

    // Outer recessed dark channel with crisp border
    draw_rounded_rect(scene, x - 3, trackY - 3, w + 6, trackH + 6, rad + 3, Color{ 9, 16, 30 });
    draw_rounded_outline(scene, x - 3, trackY - 3, w + 6, trackH + 6, rad + 3,
                         selected ? COLOR_BLUE_BRIGHT : COLOR_CARD_BORDER, 1);

    // Rounded gradient pill interior (clips columns cleanly inside rounded capsule end-caps)
    for (int col = 0; col < w; col++) {
        float t = (float)col / (float)(w > 1 ? w - 1 : 1);
        Color c;
        if (kind == 0) c = hsv_to_color(t * 360.0f, 1.0f, 1.0f);
        else if (kind == 1) c = blend_color(COLOR_WHITE, hueCol, t);
        else {
            float g = 0.14f + 0.86f * t;
            c = Color{ (uint8_t)(hueCol.r * g), (uint8_t)(hueCol.g * g), (uint8_t)(hueCol.b * g) };
        }
        int dy = 0;
        if (col < rad) {
            int dx = rad - col;
            int sq = rad * rad - dx * dx;
            int r2 = 0;
            while ((r2 + 1) * (r2 + 1) <= sq) r2++;
            dy = rad - r2;
        } else if (col >= w - rad) {
            int dx = col - (w - 1 - rad);
            int sq = rad * rad - dx * dx;
            int r2 = 0;
            while ((r2 + 1) * (r2 + 1) <= sq) r2++;
            dy = rad - r2;
        }
        int colH = trackH - dy * 2;
        if (colH > 0) {
            scene->DrawRectangle(x + col, trackY + dy, 1, colH, c);
            if (colH > 4) {
                Color hi = Color{
                    (uint8_t)(c.r + (255 - c.r) / 4),
                    (uint8_t)(c.g + (255 - c.g) / 4),
                    (uint8_t)(c.b + (255 - c.b) / 4)
                };
                scene->DrawRectangle(x + col, trackY + dy, 1, 2, hi);
            }
        }
    }

    int clampPct = valuePct < 0 ? 0 : (valuePct > 100 ? 100 : valuePct);
    float norm = (float)clampPct / 100.0f;
    Color thumbCol;
    if (kind == 0) thumbCol = hsv_to_color(norm * 360.0f, 1.0f, 1.0f);
    else if (kind == 1) thumbCol = blend_color(COLOR_WHITE, hueCol, norm);
    else {
        float g = 0.14f + 0.86f * norm;
        thumbCol = Color{ (uint8_t)(hueCol.r * g), (uint8_t)(hueCol.g * g), (uint8_t)(hueCol.b * g) };
    }

    int knobR = rad + 5;
    int cx = x + rad + ((clampPct * (w - rad * 2)) / 100);
    int cy = trackY + rad;
    if (selected) {
        draw_circle(scene, cx, cy, knobR + 3, Color{ 42, 118, 224 });
    }
    draw_circle(scene, cx, cy, knobR + 1, Color{ 10, 16, 30 });
    draw_circle(scene, cx, cy, knobR - 1, COLOR_WHITE);
    draw_circle(scene, cx, cy, knobR - 4, thumbCol);
}

// ---------------------------------------------------------------- Buzz! handsets
//
// The tester draws the handsets themselves -- black body, red dome, four colour
// keys, the blue light and PS mark -- shaded per pixel so they read as objects,
// not boxes. A pressed key or dome switches to its lit colour and throws a glow;
// a handset in use glows red all round and its Player pill lights up.

static void bz_shade_box(Scene2D* s, int x, int y, int w, int h, int r, Color top, Color bot, float sheen) {
    float cx = x + w * 0.5f, cy = y + h * 0.5f, hx = w * 0.5f, hy = h * 0.5f;
    for (int py = y - 1; py <= y + h; py++) {
        float t = (float)(py - y) / (float)(h > 1 ? h : 1);
        if (t < 0) t = 0;
        if (t > 1) t = 1;
        Color base = blend_color(top, bot, t);
        bool midRow = (py >= y + r && py < y + h - r);
        if (midRow && sheen <= 0.0f) {
            s->DrawRectangle(x, py, w, 1, base);
            continue;
        }
        for (int px = x - 1; px <= x + w; px++) {
            float d = midRow ? ((px >= x && px < x + w) ? -1.0f : 1.0f)
                             : sdf_rounded_box(px + 0.5f, py + 0.5f, cx, cy, hx, hy, (float)r);
            if (d > 0.7f) continue;
            Color c = base;
            if (sheen > 0.0f) {
                float u = (float)(px - x) / (float)(w > 1 ? w : 1);
                float l = 1.0f - fabsf(u - 0.28f) / 0.22f;
                if (l > 0) c = blend_color(c, Color{ 255, 255, 255 }, l * sheen);
            }
            if (d <= -0.5f) s->DrawPixel(px, py, c);
            else s->DrawPixelBlend(px, py, c, (uint8_t)((0.7f - d) * 255.0f / 1.2f));
        }
    }
}

static void bz_glow_box(Scene2D* s, int x, int y, int w, int h, int r, Color c, int spread, int maxA) {
    float cx = x + w * 0.5f, cy = y + h * 0.5f, hx = w * 0.5f, hy = h * 0.5f;
    for (int py = y - spread; py <= y + h + spread; py++) {
        bool midRow = (py >= y + r && py < y + h - r);
        for (int px = x - spread; px <= x + w + spread; px++) {
            if (midRow && px == x) { px = x + w - 1; continue; }   // inside: nothing to glow
            float d = sdf_rounded_box(px + 0.5f, py + 0.5f, cx, cy, hx, hy, (float)r);
            if (d <= 0.0f || d >= (float)spread) continue;
            float k = 1.0f - d / (float)spread;
            s->DrawPixelBlend(px, py, c, (uint8_t)(maxA * k * k));
        }
    }
}

static void bz_dome(Scene2D* s, int cx, int cy, int rx, int ry, Color edge, Color mid, Color hi) {
    // Oval, lit from the top: highlight sits high and centred, edges fall to dark red.
    float hlx = (float)cx, hly = cy - ry * 0.45f;
    for (int dy = -ry - 1; dy <= ry + 1; dy++) {
        for (int dx = -rx - 1; dx <= rx + 1; dx++) {
            float nx = dx / (float)rx, ny = dy / (float)ry;
            float t = sqrtf(nx * nx + ny * ny);
            float e = (t - 1.0f) * (float)(rx < ry ? rx : ry);
            if (e > 0.7f) continue;
            Color c = blend_color(mid, edge, t * t);
            float hx2 = (cx + dx - hlx) / (float)rx, hy2 = (cy + dy - hly) / (float)ry;
            float hk = 1.0f - sqrtf(hx2 * hx2 * 1.6f + hy2 * hy2 * 3.0f) * 1.25f;
            if (hk > 0) c = blend_color(c, hi, hk * 0.9f);
            if (e <= -0.5f) s->DrawPixel(cx + dx, cy + dy, c);
            else s->DrawPixelBlend(cx + dx, cy + dy, c, (uint8_t)((0.7f - e) * 255.0f / 1.2f));
        }
    }
}

static void bz_glow_circle(Scene2D* s, int cx, int cy, int r, Color c, int spread, int maxA) {
    int R = r + spread;
    for (int dy = -R; dy <= R; dy++) {
        for (int dx = -R; dx <= R; dx++) {
            float e = sqrtf((float)(dx * dx + dy * dy)) - (float)r;
            if (e <= 0.0f || e >= (float)spread) continue;
            float k = 1.0f - e / (float)spread;
            s->DrawPixelBlend(cx + dx, cy + dy, c, (uint8_t)(maxA * k * k));
        }
    }
}

static Color bz_dim(Color c, float k) {
    return Color{ (uint8_t)(c.r * k), (uint8_t)(c.g * k), (uint8_t)(c.b * k) };
}

void UI::draw_buzz_handsets(Scene2D* scene, int x, int y, int w, int h, const HidStatus& status) {
    // Keys top to bottom as on the handset. Bits are the disc's / daemon's
    // order (daemon/include/buzz.h): red 0x01, yellow 0x02, green 0x04,
    // orange 0x08, blue 0x10.
    struct Key { uint8_t bit; Color base; Color lit; };
    const Key keys[4] = {
        { 0x10, Color{ 58, 140, 222 },  Color{ 70, 232, 255 } },   // blue
        { 0x08, Color{ 206, 112, 48 },  Color{ 255, 172, 24 } },   // orange
        { 0x04, Color{ 62, 168, 92 },   Color{ 86, 255, 64 } },    // green
        { 0x02, Color{ 232, 204, 74 },  Color{ 255, 246, 64 } },   // yellow
    };
    const Color redLit = Color{ 255, 40, 46 };

    // Proportions read off the reference art: body ~2.85x as tall as wide,
    // handsets ~73% of their column, pill about as wide as the body.
    const int colW = w / 4;
    const int pillH = 40, pillGap = 30;
    int bw = (int)(colW * 0.73f);
    int maxBodyH = h - pillH - pillGap - 24;
    if ((int)(bw * 2.85f) > maxBodyH) bw = (int)(maxBodyH / 2.85f);
    if (bw < 40) bw = 40;
    const int bodyH = (int)(bw * 2.85f);
    const int top = y + (h - (bodyH + pillGap + pillH)) / 2;

    for (int b = 0; b < 4; b++) {
        uint8_t mask = 0;
        if ((size_t)b < status.buzz_devices.size()) mask = status.buzz_devices[b].mask;
        bool active = (mask != 0);

        int cx = x + b * colW + colW / 2;
        int bx = cx - bw / 2, by = top;
        int br = bw / 2;

        // Red halo round the whole handset while it is in use
        if (active) {
            bz_glow_box(scene, bx, by, bw, bodyH, br, redLit, bw / 4 + 6, 175);
        }

        // Glossy black body with a soft side sheen and a thin light rim
        bz_shade_box(scene, bx, by, bw, bodyH, br, Color{ 34, 34, 38 }, Color{ 10, 10, 12 }, 0.07f);
        draw_rounded_outline(scene, bx, by, bw, bodyH, br,
                             active ? Color{ 255, 70, 76 } : Color{ 62, 64, 72 }, active ? 2 : 1);

        // Dome: a flat red oval seated in a black ring at the top
        int drx = (int)(bw * 0.37f), dry = (int)(bw * 0.29f);
        int dcy = by + (int)(bw * 0.36f);
        bz_dome(scene, cx, dcy + 2, drx + 5, dry + 5, Color{ 4, 4, 6 }, Color{ 16, 16, 20 }, Color{ 40, 40, 46 });
        bool redOn = (mask & 0x01) != 0;
        if (redOn) {
            bz_glow_circle(scene, cx, dcy, drx, redLit, drx, 200);
            bz_dome(scene, cx, dcy, drx, dry, Color{ 210, 20, 26 }, Color{ 255, 64, 60 }, Color{ 255, 214, 206 });
        } else {
            bz_dome(scene, cx, dcy, drx, dry, Color{ 128, 8, 14 }, Color{ 222, 28, 34 }, Color{ 255, 132, 128 });
        }

        // Four colour keys
        int kw = (int)(bw * 0.70f), kh = (int)(bw * 0.24f), kg = (int)(bw * 0.14f);
        int ky = by + (int)(bw * 0.86f);
        for (int k = 0; k < 4; k++) {
            int kx = cx - kw / 2, kyk = ky + k * (kh + kg);
            int kr = kh / 3 > 4 ? kh / 3 : 4;
            if (mask & keys[k].bit) {
                bz_glow_box(scene, kx, kyk, kw, kh, kr, keys[k].lit, kh, 210);
                bz_shade_box(scene, kx, kyk, kw, kh, kr, blend_color(keys[k].lit, Color{ 255, 255, 255 }, 0.30f),
                             keys[k].lit, 0.0f);
            } else {
                bz_shade_box(scene, kx, kyk, kw, kh, kr, blend_color(keys[k].base, Color{ 255, 255, 255 }, 0.10f),
                             bz_dim(keys[k].base, 0.86f), 0.0f);
            }
        }

        // Blue light, then the PS mark, at the foot
        int ly = ky + 4 * kh + 3 * kg + (int)(bw * 0.20f);
        int lr = bw / 18 + 3;
        if (active) bz_glow_circle(scene, cx, ly, lr, Color{ 60, 150, 255 }, 8, 170);
        draw_circle(scene, cx, ly, lr, active ? Color{ 110, 190, 255 } : Color{ 44, 96, 214 });
        draw_text_centered(scene, "PS", fontFooter, cx, ly + (int)(bw * 0.27f), Color{ 60, 104, 210 });

        // Player pill
        int pw = bw + 4;
        int px = cx - pw / 2, py = by + bodyH + pillGap;
        char lbl[24];
        snprintf(lbl, sizeof(lbl), "Player %d", b + 1);
        if (active) {
            bz_glow_box(scene, px, py, pw, pillH, pillH / 2, redLit, 12, 170);
            draw_rounded_rect(scene, px, py, pw, pillH, pillH / 2, Color{ 136, 12, 20 });
            draw_rounded_outline(scene, px, py, pw, pillH, pillH / 2, Color{ 255, 84, 90 }, 2);
        } else {
            draw_rounded_rect(scene, px, py, pw, pillH, pillH / 2, Color{ 8, 20, 42 });
            draw_rounded_outline(scene, px, py, pw, pillH, pillH / 2, Color{ 52, 120, 232 }, 2);
        }
        draw_text_centered(scene, lbl, fontCardDesc, cx, py + pillH / 2 + 8, COLOR_WHITE);
    }
}

void UI::draw_buzz_4unit_tester(Scene2D* scene, int x, int y, int w, int h,
                                const HidStatus& status, const OrbisPadData& padData, bool compact) {
    (void)padData;
    (void)compact;
    draw_buzz_handsets(scene, x, y, w, h, status);
}

static std::vector<UiControllerEntry> build_unified_controllers(const HidStatus& status, const TesterState& tester) {
    std::vector<UiControllerEntry> list;

    // Buzz! handsets arrive four per hub, in hub order. Fold each group of four
    // into one row: a hub is one thing you plugged in, and a handset nobody has
    // pressed yet (flat battery, or just idle) is not a player waiting on you.
    UiControllerEntry* hub = NULL;
    for (size_t i = 0; i < status.devices.size(); i++) {
        const DualSenseDeviceInfo& d = status.devices[i];
        if (d.kind != "buzz") continue;
        if (!hub || hub->buzzCount >= 4) {
            UiControllerEntry h;
            h.kind = "buzz";
            h.isBuzzHub = true;
            h.isVirtual = true;
            h.name = "Buzz! Buzzers";
            h.conn = d.conn.empty() ? "USB Hub" : d.conn;
            h.slot = 0;
            list.push_back(h);
            hub = &list.back();
        }
        int b = hub->buzzCount++;
        // Handsets after the first ride the hub's one pad (Co-Pilots); they have joined all the same.
        if (d.user_confirmed) {
            hub->buzzOn[b] = true;
            hub->buzzUser[b] = d.user_name;
            hub->buzzJoined++;
            hub->confirmed = true;
            if (hub->slot == 0 || (d.player_slot > 0 && d.player_slot < hub->slot)) hub->slot = d.player_slot;
            if (hub->userName.empty()) hub->userName = d.user_name;
        }
    }

    for (size_t i = 0; i < status.devices.size(); i++) {
        const DualSenseDeviceInfo& d = status.devices[i];
        if (d.kind == "buzz") continue;
        UiControllerEntry e;
        e.slot = d.player_slot;
        e.kind = d.kind.empty() ? "dualsense_bt" : d.kind;
        e.name = d.name.empty() ? "DualSense Wireless" : d.name;
        e.conn = d.conn.empty() ? "Bluetooth" : d.conn;
        e.userName = d.user_name;
        e.mac = d.mac;
        e.batteryPct = d.battery_pct;
        e.batteryCharging = d.battery_charging;
        e.confirmed = d.user_confirmed;
        e.isCopilot = d.is_copilot;
        e.extendedMode = d.extended_mode;
        e.isVirtual = true;
        list.push_back(e);
    }

    // Also include native PS4 DualShock 4 controllers detected via scePad that are not daemon virtual slots
    for (int s = 0; s < 4; s++) {
        int natives = native_pads_on_slot(status, tester, s);
        for (int n = 0; n < natives; n++) {
            UiControllerEntry nat;
            nat.slot = s + 1;
            nat.kind = "ps4";
            nat.name = "DualShock 4 Wireless";
            nat.conn = tester.slotUsb[s] ? "USB Cable" : "Bluetooth (PS4 OS)";
            if (tester.slotUserName[s][0] != '\0') {
                nat.userName = tester.slotUserName[s];
            } else if (s == 0 && !status.user_name.empty() && status.user_name != "None") {
                nat.userName = status.user_name;
            } else {
                nat.userName = "Player " + std::to_string(s + 1);
            }
            nat.batteryPct = -1;
            nat.batteryCharging = false;
            nat.confirmed = true;
            nat.isCopilot = false;
            nat.extendedMode = true;
            nat.isVirtual = false;
            list.push_back(nat);
        }
    }

    // Player order: P1 first, Co-Pilots after their player, hubs with nobody
    // joined yet at the end. Stable, so equal entries keep daemon order.
    std::stable_sort(list.begin(), list.end(), [](const UiControllerEntry& a, const UiControllerEntry& b) {
        int sa = (a.slot >= 1 && a.slot <= 4) ? a.slot : 9;
        int sb = (b.slot >= 1 && b.slot <= 4) ? b.slot : 9;
        if (sa != sb) return sa < sb;
        return (a.isCopilot ? 1 : 0) < (b.isCopilot ? 1 : 0);
    });
    return list;
}

int ui_controller_row_count(const HidStatus& status, const TesterState& tester) {
    return (int)build_unified_controllers(status, tester).size();
}

void UI::draw_dualsense_preview(Scene2D* scene, int x, int y, int w, int h,
                                const AppConfig& cfg, const HidStatus& status,
                                const OrbisPadData&, uint32_t animTick) {
    Color liveCol, accentCol;
    resolve_live_rgb(cfg, animTick, liveCol, accentCol);

    draw_rounded_rect(scene, x, y, w, h, 14, COLOR_CARD_BG);
    draw_rounded_outline(scene, x, y, w, h, 14, COLOR_CARD_BORDER, 1);

    // Soft ambient studio radial glow behind controller cutout matching live RGB color (drawn BEFORE header text!)
    int padW = 360, padH = 172;
    int padX = x + (w - padW) / 2;
    int padY = y + 72;
    int glowCx = x + w / 2, glowCy = padY + padH / 2 + 4;
    for (int r = 104; r >= 34; r -= 18) {
        draw_circle(scene, glowCx, glowCy, r, Color{
            (uint8_t)((liveCol.r * 24) / 255 + 10),
            (uint8_t)((liveCol.g * 24) / 255 + 18),
            (uint8_t)((liveCol.b * 24) / 255 + 34)
        });
    }
    draw_image_scaled(scene, padPs5Cut, padX, padY, padW, padH);

    // Header inside showcase card (after halo so text never gets covered!)
    scene->DrawRectangle(x + 20, y + 20, 4, 24, COLOR_BLUE_MAIN);
    draw_text(scene, "DualSense Live Preview", fontCardTitle, x + 34, y + 40, COLOR_WHITE);

    char ledBuf[32];
    snprintf(ledBuf, sizeof(ledBuf), "LED %d%%", cfg.ds_lightbar_brightness);
    draw_text_right(scene, ledBuf, fontCardDesc, x + w - 22, y + 40, COLOR_BLUE_BRIGHT);

    // Live color indicator strip
    int infoY = padY + padH + 14;
    draw_circle(scene, x + 28, infoY - 5, 7, cfg.ds_lightbar_mode == 8 ? COLOR_TEXT_DIM : liveCol);
    char rgbStr[96];
    snprintf(rgbStr, sizeof(rgbStr), "#%02X%02X%02X  •  RGB(%d, %d, %d)",
             liveCol.r, liveCol.g, liveCol.b, liveCol.r, liveCol.g, liveCol.b);
    draw_text_fitted(scene, rgbStr, fontCardDesc, x + 44, infoY, w - 68, COLOR_WHITE);

    // Player P1-P4 slot chips
    int badgeY = y + h - 46;
    int gap = 10, bw = (w - 40 - 3 * gap) / 4;
    bool slotOn[5] = { false, false, false, false, false };
    for (size_t i = 0; i < status.devices.size(); i++) {
        int s = status.devices[i].player_slot;
        if (s >= 1 && s <= 4) slotOn[s] = true;
    }
    for (int p = 1; p <= 4; p++) {
        int bx = x + 20 + (p - 1) * (bw + gap);
        Color sc = player_slot_color(p);
        Color pCol = cfg.ds_per_controller_color ? sc : (cfg.ds_lightbar_mode == 8 ? COLOR_TEXT_DIM : liveCol);
        draw_rounded_rect(scene, bx, badgeY, bw, 32, 8, slotOn[p] ? Color{ 18, 36, 66 } : COLOR_CARD_WELL);
        draw_rounded_outline(scene, bx, badgeY, bw, 32, 8, slotOn[p] ? pCol : COLOR_CARD_BORDER, 1);
        draw_circle(scene, bx + 15, badgeY + 16, 5, pCol);
        char pLbl[16];
        snprintf(pLbl, sizeof(pLbl), "P%d", p);
        draw_text(scene, pLbl, fontCardDesc, bx + 26, badgeY + 21, slotOn[p] ? COLOR_WHITE : COLOR_TEXT_DIM);
    }
}

void UI::draw_inventory_bar(Scene2D* scene, const HidStatus& status) {
    const int x = SAFE_X, y = 132, w = SAFE_W, h = 34;
    draw_rounded_rect(scene, x, y, w, h, 8, COLOR_GLASS_PANEL);
    draw_rounded_outline(scene, x, y, w, h, 8, COLOR_GLASS_BORDER, 1);

    draw_text(scene, "DETECTED", fontCardDesc, x + 14, y + 23, COLOR_BLUE_BRIGHT);
    struct FamItem { const char* name; int count; Color accent; };
    FamItem fams[7] = {
        { "PS4",    status.ps4_count + status.ps4_usb_count, Color{ 70, 165, 255 } },
        { "PS5",    status.ps5_count,                        Color{ 140, 200, 255 } },
        { "Xbox",   status.xbox_count,                       COLOR_OK_GREEN },
        { "Buzz!",  status.buzz_count,                       Color{ 255, 130, 82 } },
        { "Switch", status.switch_count,                     Color{ 232, 86, 108 } },
        { "PS3",    status.ps3_count,                        Color{ 170, 145, 255 } },
        { "HID",    status.hid_count,                        COLOR_WARN_AMBER }
    };
    int curX = x + 112;
    for (int i = 0; i < 7; i++) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%s: %d", fams[i].name, fams[i].count);
        int pw = 104;
        bool active = (fams[i].count > 0);
        draw_rounded_rect(scene, curX, y + 4, pw, 26, 6, active ? Color{ 18, 36, 64 } : Color{ 10, 16, 28 });
        draw_rounded_outline(scene, curX, y + 4, pw, 26, 6, active ? fams[i].accent : Color{ 26, 40, 64 }, 1);
        draw_circle(scene, curX + 12, y + 17, 4, active ? fams[i].accent : COLOR_TEXT_DIM);
        draw_text(scene, buf, fontCardDesc, curX + 22, y + 22, active ? COLOR_WHITE : COLOR_TEXT_DIM);
        curX += pw + 10;
    }
    int tot = 0;
    for (int i = 0; i < 7; i++) tot += fams[i].count;
    char totBuf[48];
    snprintf(totBuf, sizeof(totBuf), "Total Active: %d", tot);
    draw_text_right(scene, totBuf, fontCardDesc, x + w - 14, y + 23, COLOR_BLUE_BRIGHT);
}

void UI::draw_player_dashboard(Scene2D* scene, int x, int y, int w, int h,
                               const AppConfig&, const HidStatus& status, bool) {
    draw_rounded_rect(scene, x, y, w, h, 14, COLOR_CARD_BG);
    draw_rounded_outline(scene, x, y, w, h, 14, COLOR_CARD_BORDER, 1);

    scene->DrawRectangle(x + 20, y + 18, 4, 22, COLOR_BLUE_MAIN);
    draw_text(scene, "Active Controllers & Battery", fontCardTitle, x + 34, y + 36, COLOR_WHITE);
    char fwBuf[48];
    snprintf(fwBuf, sizeof(fwBuf), "FW %s", status.fw_bcd.empty() ? "Auto" : status.fw_bcd.c_str());
    draw_text_right(scene, fwBuf, fontCardDesc, x + w - 20, y + 36, COLOR_TEXT_DIM);

    int ry = y + 54;
    if (status.devices.empty()) {
        draw_text_centered(scene, "No daemon controllers connected", fontCardDesc, x + w / 2, y + h / 2, COLOR_TEXT_DIM);
        return;
    }
    int maxShow = (h - 68) / 56;
    if (maxShow < 1) maxShow = 1;
    for (int i = 0; i < (int)status.devices.size() && i < maxShow; i++) {
        const DualSenseDeviceInfo& d = status.devices[i];
        int rowH = 48;
        draw_rounded_rect(scene, x + 16, ry, w - 32, rowH, 10, COLOR_CARD_WELL);
        draw_rounded_outline(scene, x + 16, ry, w - 32, rowH, 10, COLOR_CARD_BORDER, 1);

        Color sc = player_slot_color(d.player_slot);
        draw_circle(scene, x + 34, ry + 24, 12, sc);
        char pTag[8];
        snprintf(pTag, sizeof(pTag), "P%d", d.player_slot);
        draw_text_centered(scene, pTag, fontCardDesc, x + 34, ry + 29, COLOR_WHITE);

        std::string title = d.is_copilot ? ("Co-Pilot -> " + d.user_name) : (d.user_confirmed ? d.user_name : "Selecting Profile...");
        draw_text_fitted(scene, title, fontCardDesc, x + 56, ry + 22, w - 180, d.user_confirmed ? COLOR_WHITE : COLOR_WARN_AMBER);
        draw_text_fitted(scene, d.name, fontCardDesc, x + 56, ry + 41, w - 180, COLOR_TEXT_DIM);

        if (d.battery_pct >= 0 && d.extended_mode) {
            draw_battery_gauge(scene, x + w - 108, ry + 16, d.battery_pct, d.battery_charging, true);
            char bStr[16];
            snprintf(bStr, sizeof(bStr), "%d%%", d.battery_pct);
            draw_text_right(scene, bStr, fontCardDesc, x + w - 24, ry + 30, COLOR_WHITE);
        } else {
            draw_text_right(scene, d.conn.c_str(), fontCardDesc, x + w - 24, ry + 30, COLOR_BLUE_BRIGHT);
        }
        ry += 54;
    }
}

// =========================================================================
// MAIN HUB SCREEN: "Connected Controllers" (Matches User Mockup 1:1)
// =========================================================================
void UI::render_controllers(Scene2D* scene, const AppConfig& cfg, int selectedRow,
                            const HidStatus& status, const TesterState& tester,
                            bool, const OrbisPadData& padData, uint32_t animTick) {
    std::vector<UiControllerEntry> entries = build_unified_controllers(status, tester);
    int total = (int)entries.size();
    if (selectedRow < 0) selectedRow = 0;
    if (total > 0 && selectedRow >= total) selectedRow = total - 1;

    // Left List Container (x = 88, w = 1136, y = 136..836 -> height = 700)
    const int lx = SAFE_X, ly = CONTENT_TOP_Y, lw = 1136, lh = CONTENT_BOT_Y - CONTENT_TOP_Y;
    draw_rounded_rect(scene, lx, ly, lw, lh, 16, COLOR_GLASS_PANEL);
    draw_rounded_outline(scene, lx, ly, lw, lh, 16, COLOR_GLASS_BORDER, 1);

    const int maxRows = 6;
    int startIdx = 0;
    if (selectedRow >= maxRows) startIdx = selectedRow - maxRows + 1;
    int listY = ly + 64;
    const int rowH = 96;
    const int rowGap = 10;

    // Header inside Left Card: title, and where you are in a list that scrolls
    draw_image_scaled(scene, padPs4Cut, lx + 20, ly + 15, 48, 24);
    draw_text(scene, "Your Controllers", fontCardTitle, lx + 80, ly + 35, COLOR_WHITE);

    char totStr[64];
    if (total > maxRows) {
        snprintf(totStr, sizeof(totStr), "%d-%d of %d   %s%s", startIdx + 1,
                 (startIdx + maxRows < total ? startIdx + maxRows : total), total,
                 startIdx > 0 ? "^ " : "", (startIdx + maxRows < total) ? "v more" : "");
    } else {
        snprintf(totStr, sizeof(totStr), "%d connected", total);
    }
    draw_text_right(scene, totStr, fontCardDesc, lx + lw - 24, ly + 35, COLOR_BLUE_BRIGHT);
    scene->DrawRectangle(lx + 18, ly + 52, lw - 36, 1, COLOR_DIVIDER);

    if (total == 0) {
        draw_text_centered(scene, "Waiting for Controllers...", fontTitle, lx + lw / 2, ly + lh / 2 - 12, COLOR_WHITE);
        draw_text_centered(scene, "Connect PS5 / PS4 / Xbox / Buzz! / Switch Pro via Bluetooth or USB", fontCardDesc, lx + lw / 2, ly + lh / 2 + 24, COLOR_TEXT_DIM);
    } else {
        for (int r = 0; r < maxRows && (startIdx + r) < total; r++) {
            int idx = startIdx + r;
            const UiControllerEntry& e = entries[idx];
            bool sel = (idx == selectedRow);
            int rx = lx + 18, ry = listY + r * (rowH + rowGap), rw = lw - 36;

            if (sel) {
                draw_glow_box(scene, rx, ry, rw, rowH, 12, COLOR_CARD_SEL, COLOR_BLUE_MAIN, COLOR_BLUE_GLOW);
            } else {
                draw_rounded_rect(scene, rx, ry, rw, rowH, 12, COLOR_CARD_BG);
                draw_rounded_outline(scene, rx, ry, rw, rowH, 12, COLOR_CARD_BORDER, 1);
            }

            // REAL Controller Image Thumbnail matching controller family (PS5 / PS4 / Xbox / Buzz / Switch)
            const ImageRGBA* padThumb = pick_pad_image(e.kind);
            draw_image_scaled(scene, *padThumb, rx + 20, ry + (rowH - 54) / 2, 112, 54);

            if (e.isBuzzHub) {
                // Title: who is playing; subtitle: how many buzzers joined
                char hubTitle[128], hubSub[96];
                if (e.buzzJoined > 0) snprintf(hubTitle, sizeof(hubTitle), "P%d - %s", e.slot, e.userName.c_str());
                else snprintf(hubTitle, sizeof(hubTitle), "Buzz! Buzzers");
                if (e.buzzJoined > 0) snprintf(hubSub, sizeof(hubSub), "Buzz! Buzzers - %d of %d joined", e.buzzJoined, e.buzzCount);
                else snprintf(hubSub, sizeof(hubSub), "Press any buzzer to join");
                draw_text_fitted(scene, hubTitle, fontCardTitle, rx + 154, ry + 41, 310, sel ? COLOR_WHITE : Color{ 230, 240, 255 });
                draw_text_fitted(scene, hubSub, fontCardDesc, rx + 154, ry + 68, 310, COLOR_TEXT_MUTED);

                // One chip per handset: lit = joined, dim = not pressed yet
                int chX = rx + 510;
                for (int b = 0; b < e.buzzCount && b < 4; b++) {
                    int cx = chX + b * 62 + 24, cy = ry + rowH / 2;
                    bool on = e.buzzOn[b];
                    draw_circle(scene, cx, cy, 22, on ? Color{ 36, 18, 22 } : Color{ 14, 22, 38 });
                    draw_circle(scene, cx, cy, 17, on ? Color{ 236, 52, 60 } : Color{ 58, 30, 38 });
                    draw_circle_outline(scene, cx, cy, 22, on ? COLOR_OK_GREEN : COLOR_CARD_BORDER, 2);
                    char n[4];
                    snprintf(n, sizeof(n), "%d", b + 1);
                    draw_text_centered(scene, n, fontCardDesc, cx, cy + 6, on ? COLOR_WHITE : COLOR_TEXT_DIM);
                }

                int batX = rx + 790;
                draw_text(scene, "Wired - USB hub", fontCardDesc, batX, ry + rowH / 2 + 6, COLOR_TEXT_MUTED);
                draw_text(scene, ">", fontTitle, rx + rw - 36, ry + rowH / 2 + 10, sel ? COLOR_WHITE : COLOR_TEXT_MUTED);
                continue;
            }

            // Player + User Name + Model Subtitle
            char playerTitle[128];
            if (e.isCopilot) {
                if (e.userName.find("Co-Pilot") != std::string::npos) {
                    snprintf(playerTitle, sizeof(playerTitle), "P%d - %s", e.slot, e.userName.c_str());
                } else {
                    snprintf(playerTitle, sizeof(playerTitle), "P%d - %s (Co-Pilot)", e.slot, e.userName.c_str());
                }
            } else if (!e.confirmed) {
                snprintf(playerTitle, sizeof(playerTitle), "New controller - pick a profile");
            } else {
                snprintf(playerTitle, sizeof(playerTitle), "P%d - %s", e.slot, e.userName.c_str());
            }
            draw_text_fitted(scene, playerTitle, fontCardTitle, rx + 154, ry + 41, 310, sel ? COLOR_WHITE : Color{ 230, 240, 255 });
            draw_text_fitted(scene, e.name, fontCardDesc, rx + 154, ry + 68, 310, COLOR_TEXT_MUTED);

            // Connection Status Dot ("Connected" / "Selecting...")
            int stX = rx + 510;
            Color dotCol = !e.confirmed ? COLOR_WARN_AMBER : (e.isCopilot ? COLOR_BLUE_BRIGHT : COLOR_OK_GREEN);
            draw_circle(scene, stX, ry + rowH / 2, 7, dotCol);
            const char* stLbl = !e.confirmed ? "Pick a profile" : (e.isCopilot ? "Co-Pilot" : "Connected");
            draw_text(scene, stLbl, fontValue, stX + 18, ry + rowH / 2 + 7, COLOR_WHITE);

            // Battery when the controller reports one; otherwise say how it is powered
            // (no battery icon on something that has no battery).
            int batX = rx + 790;
            if (e.batteryPct >= 0 && e.extendedMode) {
                draw_battery_gauge(scene, batX, ry + rowH / 2 - 8, e.batteryPct, e.batteryCharging, true);
                char bTxt[24];
                snprintf(bTxt, sizeof(bTxt), "%d%%%s", e.batteryPct, e.batteryCharging ? " charging" : "");
                draw_text(scene, bTxt, fontValue, batX + 46, ry + rowH / 2 + 7, COLOR_WHITE);
            } else {
                const char* powerLbl = (e.kind == "ps4")
                    ? (e.conn == "USB Cable" ? "Wired - USB" : "Battery in PS4 menu")
                    : "Wired - USB";
                draw_text(scene, powerLbl, fontCardDesc, batX, ry + rowH / 2 + 6, COLOR_TEXT_MUTED);
            }

            // Right Chevron ">"
            draw_text(scene, ">", fontTitle, rx + rw - 36, ry + rowH / 2 + 10, sel ? COLOR_WHITE : COLOR_TEXT_MUTED);
        }
    }

    // Right Hero Showcase Panel (x = 1244, w = 588, y = 136..836 -> height = 700)
    const int hx = lx + lw + 20, hy = CONTENT_TOP_Y, hw = SAFE_R - hx, hh = lh;
    draw_rounded_rect(scene, hx, hy, hw, hh, 16, COLOR_GLASS_PANEL);
    draw_rounded_outline(scene, hx, hy, hw, hh, 16, COLOR_GLASS_BORDER, 1);

    if (total > 0 && entries[selectedRow].isBuzzHub) {
        // Header like the reference: buzzer icon tile, "Buzzers", one-line hint.
        draw_rounded_rect(scene, hx + 24, hy + 22, 76, 76, 16, Color{ 22, 34, 56 });
        draw_rounded_outline(scene, hx + 24, hy + 22, 76, 76, 16, COLOR_GLASS_BORDER, 1);
        {
            // Monochrome buzzer glyph, as in the reference header
            int tcx = hx + 62, tby = hy + 30;
            bz_shade_box(scene, tcx - 15, tby, 30, 60, 15, Color{ 226, 230, 238 }, Color{ 170, 176, 188 }, 0.0f);
            bz_dome(scene, tcx, tby + 12, 10, 8, Color{ 150, 156, 168 }, Color{ 236, 240, 246 }, Color{ 255, 255, 255 });
            for (int k = 0; k < 4; k++) draw_rounded_rect(scene, tcx - 10, tby + 26 + k * 7, 20, 5, 2, Color{ 70, 78, 96 });
        }
        draw_text(scene, "Buzzers", fontTitle, hx + 120, hy + 58, COLOR_WHITE);
        draw_text(scene, "Press a buzzer to test it", fontSubtitle, hx + 120, hy + 88, COLOR_TEXT_MUTED);
        (void)padData;
        draw_buzz_handsets(scene, hx + 12, hy + 112, hw - 24, hh - 112 - 96, status);

        int actY = hy + hh - 80;
        draw_rounded_rect(scene, hx + 26, actY, hw - 52, 56, 12, Color{ 16, 40, 82 });
        draw_rounded_outline(scene, hx + 26, actY, hw - 52, 56, 12, COLOR_BLUE_MAIN, 1);
        draw_image(scene, btnCross, hx + 44, actY + 11);
        draw_text_fitted(scene, "Press [X] for the Buzz! button map", fontCardDesc, hx + 86, actY + 35, hw - 128, COLOR_WHITE);
    } else if (total > 0) {
        const UiControllerEntry& cur = entries[selectedRow];
        bool isDs = (cur.kind.rfind("dualsense", 0) == 0);

        scene->DrawRectangle(hx + 24, hy + 26, 5, 30, COLOR_BLUE_MAIN);
        char hTitle[128];
        if (!cur.confirmed) snprintf(hTitle, sizeof(hTitle), "New controller");
        else snprintf(hTitle, sizeof(hTitle), "P%d - %s", cur.slot, cur.userName.c_str());
        draw_text_fitted(scene, hTitle, fontTitle, hx + 40, hy + 52, hw - 64, COLOR_WHITE);
        draw_text_fitted(scene, cur.name, fontSubtitle, hx + 40, hy + 80, hw - 64, COLOR_TEXT_MUTED);

        // Ambient backlit glow behind the centered real controller image
        Color liveCol, accentCol;
        resolve_live_rgb(cfg, animTick, liveCol, accentCol);
        Color glow = isDs ? (cfg.ds_lightbar_mode == 8 ? COLOR_BLUE_DARK : liveCol) : COLOR_BLUE_MAIN;

        int imgW = 430, imgH = 205;
        int imgX = hx + (hw - imgW) / 2, imgY = hy + 130;
        for (int r = 110; r >= 30; r -= 28) {
            draw_circle(scene, hx + hw / 2, imgY + imgH / 2 + 6, r + 40, Color{
                (uint8_t)((glow.r * 24) / 255 + 8),
                (uint8_t)((glow.g * 24) / 255 + 16),
                (uint8_t)((glow.b * 24) / 255 + 32)
            });
        }
        draw_image_scaled(scene, *pick_pad_image(cur.kind), imgX, imgY, imgW, imgH);

        // Telemetry Rows under Hero Image
        scene->DrawRectangle(hx + 26, hy + 382, hw - 52, 1, COLOR_DIVIDER);
        int ty = hy + 422;

        // 1. Status
        Color stCol = cur.confirmed ? COLOR_OK_GREEN : COLOR_WARN_AMBER;
        draw_circle(scene, hx + 38, ty - 7, 8, stCol);
        std::string stText = cur.confirmed
            ? (cur.isCopilot ? "Status: Co-Pilot (shares a player)" : "Status: Connected")
            : "Status: Press PS and pick a profile";
        draw_text_fitted(scene, stText, fontValue, hx + 62, ty, hw - 88, COLOR_WHITE);

        // 2. Battery
        ty += 48;
        if (cur.batteryPct >= 0 && cur.extendedMode) {
            draw_battery_gauge(scene, hx + 26, ty - 16, cur.batteryPct, cur.batteryCharging, true);
            char bLine[64];
            snprintf(bLine, sizeof(bLine), "Battery: %d%%%s", cur.batteryPct, cur.batteryCharging ? " (Charging)" : "");
            draw_text_fitted(scene, bLine, fontValue, hx + 68, ty, hw - 94, COLOR_WHITE);
        } else {
            draw_circle(scene, hx + 38, ty - 7, 6, COLOR_TEXT_MUTED);
            const char* pw = (cur.kind == "ps4" && cur.conn != "USB Cable") ? "Battery: shown in the PS4 quick menu"
                                                                             : "Power: wired over USB";
            draw_text_fitted(scene, pw, fontValue, hx + 62, ty, hw - 88, COLOR_WHITE);
        }

        // 3. Connection
        ty += 48;
        draw_circle(scene, hx + 38, ty - 7, 6, COLOR_BLUE_BRIGHT);
        std::string connStr = "Connection: " + cur.conn;
        if (!cur.mac.empty() && cur.kind == "dualsense_bt") {
            connStr += " (" + cur.mac + ")";
        }
        draw_text_fitted(scene, connStr, fontValue, hx + 62, ty, hw - 88, COLOR_WHITE);

        // Action Prompt inside Hero Card
        int actY = hy + hh - 88;
        draw_rounded_rect(scene, hx + 26, actY, hw - 52, 60, 12, Color{ 16, 40, 82 });
        draw_rounded_outline(scene, hx + 26, actY, hw - 52, 60, 12, COLOR_BLUE_MAIN, 1);
        draw_image(scene, btnCross, hx + 44, actY + 13);
        draw_text_fitted(scene, isDs ? "Press [X] to customize Lightbar, Dim & Triggers" : "Press [X] to configure Controller Settings",
                         fontCardDesc, hx + 86, actY + 37, hw - 128, COLOR_WHITE);
    }

    // Footer Legend
    scene->DrawRectangle(SAFE_X, FOOTER_DIV_Y, SAFE_W, 2, COLOR_DIVIDER);
    draw_image(scene, btnPs, SAFE_X, FOOTER_DIV_Y + 20);
    draw_text(scene, "MRL Pad's Studio", fontCardTitle, SAFE_X + 54, FOOTER_DIV_Y + 40, COLOR_WHITE);
    draw_text(scene, "Press Cross on any controller to customize lightbar, brightness & triggers", fontFooter, SAFE_X + 54, FOOTER_DIV_Y + 66, COLOR_TEXT_MUTED);

    FooterActionItem actions[4] = {
        { &btnCross,   "Customize",   COLOR_BLUE_BRIGHT },
        { &btnSquare,  "Test Rumble", COLOR_TEXT_MUTED },
        { &btnArrows,  "Select",      COLOR_TEXT_MUTED },
        { &btnOptions, "Exit",        COLOR_TEXT_MUTED }
    };
    draw_footer_legend(scene, fontFooter, actions, 4, SAFE_R, FOOTER_DIV_Y + 46);
}

// =========================================================================
// DRILL-DOWN SCREEN: "Controller Editor" (Matches DS4Windows NEXUS Mockup)
// =========================================================================
void UI::render_controller_editor(Scene2D* scene, const AppConfig& cfg, int selectedCtrlRow, int editorSection,
                                  int colorCard, int dsCard, int settingsCard, int remapRow, bool remapTestMode,
                                  const HidStatus& status, const HidProfile& profile, const OrbisPadData& padData,
                                  const TesterState& tester, bool hidConnected, bool dualsenseConnected, uint32_t animTick) {
    std::vector<UiControllerEntry> entries = build_unified_controllers(status, tester);
    UiControllerEntry active;
    active.slot = 1; active.kind = "dualsense_bt"; active.name = "DualSense Wireless";
    active.conn = "Bluetooth"; active.userName = "Player 1"; active.batteryPct = 85; active.confirmed = true; active.extendedMode = true;
    if (!entries.empty()) {
        int idx = selectedCtrlRow;
        if (idx < 0) idx = 0;
        if (idx >= (int)entries.size()) idx = (int)entries.size() - 1;
        active = entries[idx];
    }

    // Left Profile Workspace Sidebar (x = 88, w = 316, y = 136..836)
    const int sx = SAFE_X, sy = CONTENT_TOP_Y, sw = 316, sh = CONTENT_BOT_Y - CONTENT_TOP_Y;
    draw_rounded_rect(scene, sx, sy, sw, sh, 16, COLOR_GLASS_PANEL);
    draw_rounded_outline(scene, sx, sy, sw, sh, 16, COLOR_GLASS_BORDER, 1);

    // "Back to Controllers" Banner
    draw_rounded_rect(scene, sx + 16, sy + 16, sw - 32, 54, 10, COLOR_CARD_BG);
    draw_rounded_outline(scene, sx + 16, sy + 16, sw - 32, 54, 10, COLOR_CARD_BORDER, 1);
    draw_image(scene, btnCircle, sx + 28, sy + 27);
    draw_text(scene, "Back to Controllers", fontCardDesc, sx + 68, sy + 49, COLOR_WHITE);

    // "EDITING DEVICE" Card with real thumbnail
    draw_rounded_rect(scene, sx + 16, sy + 84, sw - 32, 114, 12, Color{ 14, 30, 58 });
    draw_rounded_outline(scene, sx + 16, sy + 84, sw - 32, 114, 12, COLOR_BLUE_MAIN, 1);
    draw_text(scene, "EDITING PROFILE", fontCardDesc, sx + 28, sy + 106, COLOR_BLUE_BRIGHT);
    draw_image_scaled(scene, *pick_pad_image(active.kind), sx + 24, sy + 118, 92, 46);
    char edName[64];
    snprintf(edName, sizeof(edName), "P%d - %s", active.slot, active.confirmed ? active.userName.c_str() : "Pending");
    draw_text_fitted(scene, edName, fontCardTitle, sx + 124, sy + 142, sw - 146, COLOR_WHITE);
    draw_text_fitted(scene, active.name, fontCardDesc, sx + 124, sy + 166, sw - 146, COLOR_TEXT_MUTED);
    draw_text_fitted(scene, active.conn, fontCardDesc, sx + 124, sy + 186, sw - 146, COLOR_BLUE_BRIGHT);

    // Section Selector Menu ("PROFILE WORKSPACE")
    draw_text(scene, "PROFILE WORKSPACE  [L1/R1]", fontCardDesc, sx + 20, sy + 228, COLOR_TEXT_DIM);

    struct EditorSec { int id; const char* title; const char* desc; const ImageRGBA* icon; };
    EditorSec secs[5] = {
        { 0, "Lightbar & LEDs",  "Colors, brightness, FX & dim",   &btnPs },
        { 1, "DualSense Pro",    "BT 0x31, USB, triggers & mic",   &iconGear },
        { 2, "Axis & Settings",  "Deadzone, triggers & rumble",    &btnArrows },
        { 3, "Button Mapping",   hidConnected ? "Custom HID button map" : "Swap triggers & layout", &iconRemap },
        { 4, "Live Readings",    "Sticks, L2/R2 & rumble test",    &btnSquare }
    };

    int menuY = sy + 244;
    for (int i = 0; i < 5; i++) {
        bool cur = (editorSection == i);
        int my = menuY + i * 86;
        if (cur) {
            draw_glow_box(scene, sx + 16, my, sw - 32, 76, 10, COLOR_CARD_SEL, COLOR_BLUE_MAIN, COLOR_BLUE_GLOW);
        } else {
            draw_rounded_rect(scene, sx + 16, my, sw - 32, 76, 10, COLOR_CARD_BG);
            draw_rounded_outline(scene, sx + 16, my, sw - 32, 76, 10, COLOR_CARD_BORDER, 1);
        }
        draw_rounded_rect(scene, sx + 26, my + 18, 38, 38, 9, cur ? COLOR_BLUE_DARK : COLOR_CARD_WELL);
        if (secs[i].icon && secs[i].icon->pixels) {
            draw_image_scaled(scene, *secs[i].icon, sx + 30, my + 22, 30, 30);
        }
        draw_text_fitted(scene, secs[i].title, fontCardTitle, sx + 74, my + 36, sw - 98, cur ? COLOR_WHITE : Color{ 215, 228, 248 });
        draw_text_fitted(scene, secs[i].desc, fontCardDesc, sx + 74, my + 60, sw - 98, cur ? COLOR_BLUE_BRIGHT : COLOR_TEXT_DIM);
    }

    // Right Workspace Content Panel (x = 424 .. 1832, w = 1408, y = 136 .. 836)
    const int wx = sx + sw + 20, wy = CONTENT_TOP_Y, ww = SAFE_R - wx, wh = sh;
    draw_rounded_rect(scene, wx, wy, ww, wh, 16, COLOR_GLASS_PANEL);
    draw_rounded_outline(scene, wx, wy, ww, wh, 16, COLOR_GLASS_BORDER, 1);

    // Top Workspace Action Bar
    scene->DrawRectangle(wx + 24, wy + 22, 5, 28, COLOR_BLUE_MAIN);
    draw_text(scene, secs[editorSection < 0 || editorSection > 4 ? 0 : editorSection].title, fontTitle, wx + 40, wy + 44, COLOR_WHITE);
    draw_text_right(scene, "[X] Save & Apply Live    |    [D-Pad] Adjust    |    [Circle] Back", fontCardDesc, wx + ww - 24, wy + 42, COLOR_BLUE_BRIGHT);
    scene->DrawRectangle(wx + 22, wy + 64, ww - 44, 1, COLOR_DIVIDER);

    // Render Active Section Content strictly inside (wx + 22 .. wx + ww - 22, wy + 78 .. wy + wh - 16)
    const int innerX = wx + 22, innerY = wy + 78, innerW = ww - 44, innerH = wh - 94;

    if (editorSection == 0) {
        // Lightbar & LEDs (Left settings list + Right live DualSense showcase)
        const int listW = 790;
        const int prevW = innerW - listW - 20;
        Color liveCol, accentCol;
        resolve_live_rgb(cfg, animTick, liveCol, accentCol);

        int hVal = 0, sVal = 0, vVal = 0;
        ConfigManager::rgbToHsv(cfg.ds_custom_r, cfg.ds_custom_g, cfg.ds_custom_b, hVal, sVal, vVal);

        char buf0[64], buf1[64], buf2[64], buf3[64], buf4[64], buf5[64], buf6[64], buf7[64], buf8[64], buf9[64], buf10[64];
        snprintf(buf0, sizeof(buf0), "%s", safe_opt(ConfigManager::DS_LIGHTBAR_OPTIONS, cfg.ds_lightbar_mode).c_str());
        snprintf(buf1, sizeof(buf1), "%s", cfg.ds_per_controller_color ? "Distinct P1-P12" : "Match All Pads");
        snprintf(buf2, sizeof(buf2), "%d%%", cfg.ds_lightbar_brightness);
        snprintf(buf3, sizeof(buf3), "%d deg", hVal);
        snprintf(buf4, sizeof(buf4), "%d%%", sVal);
        snprintf(buf5, sizeof(buf5), "%s", safe_opt(ConfigManager::DS_COLOR_OPTIONS, cfg.ds_lightbar_color).c_str());
        snprintf(buf6, sizeof(buf6), "Level %d / 10", cfg.ds_fx_speed);
        snprintf(buf7, sizeof(buf7), "%s", safe_opt(ConfigManager::DS_COLOR_OPTIONS, cfg.ds_secondary_color).c_str());
        snprintf(buf8, sizeof(buf8), "%d / 255", cfg.ds_custom_r);
        snprintf(buf9, sizeof(buf9), "%d / 255", cfg.ds_custom_g);
        snprintf(buf10, sizeof(buf10), "%d / 255", cfg.ds_custom_b);

        const char* names[11] = {
            "Lighting Effect Mode", "Multi-Controller Colors", "Lightbar & Dim Brightness",
            "Color Hue Spectrum", "Color Saturation", "Quick Color Preset",
            "FX Animation Speed", "Secondary Accent Color", "Manual Red (R)", "Manual Green (G)", "Manual Blue (B)"
        };
        const char* vals[11] = { buf0, buf1, buf2, buf3, buf4, buf5, buf6, buf7, buf8, buf9, buf10 };

        const int vis = 5;
        int start = (colorCard >= vis) ? (colorCard - vis + 1) : 0;
        const int ch = 108, gap = 12;
        for (int i = 0; i < vis && (start + i) < 11; i++) {
            int idx = start + i;
            int cy = innerY + i * (ch + gap);
            bool sel = (idx == colorCard);
            if (sel) draw_glow_box(scene, innerX, cy, listW, ch, 12, COLOR_CARD_SEL, COLOR_BLUE_MAIN, COLOR_BLUE_GLOW);
            else {
                draw_rounded_rect(scene, innerX, cy, listW, ch, 12, COLOR_CARD_BG);
                draw_rounded_outline(scene, innerX, cy, listW, ch, 12, COLOR_CARD_BORDER, 1);
            }
            draw_text(scene, names[idx], fontCardTitle, innerX + 22, cy + 36, COLOR_WHITE);
            draw_text_right(scene, vals[idx], fontValue, innerX + listW - 24, cy + 36, sel ? COLOR_BLUE_BRIGHT : COLOR_WHITE);

            if (idx == 2) {
                draw_gradient_slider(scene, innerX + 22, cy + 62, listW - 46, 18, 2, liveCol, cfg.ds_lightbar_brightness, sel);
            } else if (idx == 3) {
                draw_gradient_slider(scene, innerX + 22, cy + 62, listW - 46, 18, 0, liveCol, (hVal * 100) / 360, sel);
            } else if (idx == 4) {
                draw_gradient_slider(scene, innerX + 22, cy + 62, listW - 46, 18, 1, hsv_to_color((float)hVal, 1.0f, 1.0f), sVal, sel);
            } else if (idx == 5) {
                int sx0 = innerX + 24;
                for (int p = 0; p < 10; p++) {
                    Color sc = { ConfigManager::DS_PRESET_RGB[p][0], ConfigManager::DS_PRESET_RGB[p][1], ConfigManager::DS_PRESET_RGB[p][2] };
                    draw_circle(scene, sx0 + p * 44, cy + 72, 12, sc);
                    if (cfg.ds_lightbar_color == p) draw_circle_outline(scene, sx0 + p * 44, cy + 72, 16, COLOR_WHITE, 2);
                }
            } else {
                draw_text_fitted(scene, "Use Left/Right (or L2/R2 fine) to adjust live", fontCardDesc, innerX + 22, cy + 78, listW - 44, COLOR_TEXT_DIM);
            }
        }
        draw_dualsense_preview(scene, innerX + listW + 20, innerY, prevW, innerH, cfg, status, padData, animTick);
    } else if (editorSection == 1) {
        // DualSense Pro settings grid
        const char* names[9] = {
            "DualSense Bluetooth Mode", "USB Wired DualSense Mode", "Adaptive Trigger Profile",
            "Adaptive Trigger Target", "Touchpad Player LEDs", "DualSense Speaker Volume",
            "DS4 Dot Dim Level", "DualSense Edge Slot Reserve", "DualSense Mute Button"
        };
        char spkBuf[24];
        snprintf(spkBuf, sizeof(spkBuf), "%d%%", cfg.ds_speaker_volume);
        std::string vals[9] = {
            safe_opt(ConfigManager::DS_BT_MODE_OPTIONS, cfg.ds_bt_mode),
            safe_opt(ConfigManager::DS_USB_MODE_OPTIONS, cfg.ds_usb_mode),
            safe_opt(ConfigManager::DS_TRIGGER_OPTIONS, cfg.ds_trigger_mode),
            safe_opt(ConfigManager::DS_TRIGGER_TARGET_OPTIONS, cfg.ds_trigger_target),
            safe_opt(ConfigManager::DS_PLAYER_LEDS_OPTIONS, cfg.ds_player_leds),
            spkBuf,
            safe_opt(ConfigManager::DS_BRIGHTNESS_OPTIONS, cfg.ds_brightness),
            safe_opt(ConfigManager::DS_EDGE_SLOT_OPTIONS, cfg.ds_edge_slot),
            safe_opt(ConfigManager::DS_MUTE_OPTIONS, cfg.ds_mute_action)
        };
        const int listW = 790;
        const int vis = 5;
        int start = (dsCard >= vis) ? (dsCard - vis + 1) : 0;
        for (int i = 0; i < vis && (start + i) < 9; i++) {
            int idx = start + i;
            int cy = innerY + i * 118;
            bool sel = (idx == dsCard);
            if (sel) draw_glow_box(scene, innerX, cy, listW, 106, 12, COLOR_CARD_SEL, COLOR_BLUE_MAIN, COLOR_BLUE_GLOW);
            else {
                draw_rounded_rect(scene, innerX, cy, listW, 106, 12, COLOR_CARD_BG);
                draw_rounded_outline(scene, innerX, cy, listW, 106, 12, COLOR_CARD_BORDER, 1);
            }
            draw_text(scene, names[idx], fontCardTitle, innerX + 22, cy + 42, COLOR_WHITE);
            draw_text(scene, "Press Left / Right to adjust", fontCardDesc, innerX + 22, cy + 76, COLOR_TEXT_DIM);
            draw_text_right(scene, vals[idx], fontValue, innerX + listW - 24, cy + 56, sel ? COLOR_BLUE_BRIGHT : COLOR_WHITE);
        }
        draw_player_dashboard(scene, innerX + listW + 20, innerY, innerW - listW - 20, innerH, cfg, status, dualsenseConnected);
    } else if (editorSection == 2) {
        // Axis & General Controller Settings
        const char* names[10] = {
            "Analog Stick Deadzone", "Trigger Threshold", "Swap Triggers & Bumpers",
            "Controller Vibration", "Switch ABXY Layout", "PS4 Pop-up Notifications",
            "Back / Touchpad Action", "Combo Modifier Key", "Quick Menu Battery Toast", "5+ Controller Overflow Mode"
        };
        std::string vals[10] = {
            safe_opt(ConfigManager::DEADZONE_OPTIONS, cfg.deadzone_index),
            safe_opt(ConfigManager::TRIGGER_OPTIONS, cfg.trigger_index),
            safe_opt(ConfigManager::SWAP_OPTIONS, cfg.swap_index),
            safe_opt(ConfigManager::RUMBLE_OPTIONS, cfg.rumble_index),
            safe_opt(ConfigManager::SWITCH_OPTIONS, cfg.switch_index),
            safe_opt(ConfigManager::NOTIFICATIONS_OPTIONS, cfg.notifications_index),
            safe_opt(ConfigManager::BACK_BUTTON_OPTIONS, cfg.back_button_index),
            safe_opt(ConfigManager::COMBO_MODIFIER_OPTIONS, cfg.combo_modifier_index),
            (cfg.quick_menu_battery_index == 0) ? "Enabled" : "Disabled",
            safe_opt(ConfigManager::OVERFLOW_MODE_OPTIONS, cfg.overflow_mode)
        };
        const int vis = 5;
        int start = (settingsCard >= vis) ? (settingsCard - vis + 1) : 0;
        for (int i = 0; i < vis && (start + i) < 10; i++) {
            int idx = start + i;
            int cy = innerY + i * 118;
            bool sel = (idx == settingsCard);
            if (sel) draw_glow_box(scene, innerX, cy, innerW, 106, 12, COLOR_CARD_SEL, COLOR_BLUE_MAIN, COLOR_BLUE_GLOW);
            else {
                draw_rounded_rect(scene, innerX, cy, innerW, 106, 12, COLOR_CARD_BG);
                draw_rounded_outline(scene, innerX, cy, innerW, 106, 12, COLOR_CARD_BORDER, 1);
            }
            draw_text(scene, names[idx], fontCardTitle, innerX + 24, cy + 44, COLOR_WHITE);
            draw_text(scene, "Applies immediately across connected controllers", fontCardDesc, innerX + 24, cy + 78, COLOR_TEXT_DIM);
            draw_text_right(scene, "<  " + vals[idx] + "  >", fontValue, innerX + innerW - 28, cy + 58, sel ? COLOR_BLUE_BRIGHT : COLOR_WHITE);
        }
    } else if (editorSection == 3) {
        if (hidConnected) {
            const int cGap = 24;
            const int cW = (innerW - cGap) / 2;
            const int rH = 74;
            const int rGap = 12;
            const ImageRGBA* icons[ACT_COUNT] = {
                &btnCross, &btnCircle, &btnSquare, &btnTriangle,
                &btnL1, &btnR1, &btnL2, &btnR2,
                &btnShare, &btnOptions, &btnPs, &btnTouchpad, &btnL3, &btnR3
            };
            for (int i = 0; i < ACT_COUNT; i++) {
                int col = (i < 7) ? 0 : 1;
                int row = (i < 7) ? i : (i - 7);
                int ix = innerX + col * (cW + cGap);
                int iy = innerY + row * (rH + rGap);
                bool sel = (!remapTestMode && remapRow == i);
                bool prs = (padData.buttons & HidProfile::ACTIONS[i].ds4_bit) != 0;
                if (sel && !prs) draw_glow_box(scene, ix, iy, cW, rH, 10, COLOR_CARD_SEL, COLOR_BLUE_MAIN, COLOR_BLUE_GLOW);
                else {
                    draw_rounded_rect(scene, ix, iy, cW, rH, 10, prs ? Color{ 15, 90, 55 } : COLOR_CARD_BG);
                    draw_rounded_outline(scene, ix, iy, cW, rH, 10, prs ? COLOR_OK_GREEN : COLOR_CARD_BORDER, prs ? 2 : 1);
                }
                const ImageRGBA* ic = icons[i];
                if (ic && ic->pixels) draw_image(scene, *ic, ix + 14, iy + (rH - ic->height) / 2);
                int pw = 160, px = ix + cW - pw - 14;
                draw_text_fitted(scene, HidProfile::ACTIONS[i].display_name, fontCardTitle, ix + 58, iy + 44, px - (ix + 70), COLOR_WHITE);
                int asg = profile.get_assigned_button(i);
                char bLbl[24];
                if (asg == 0) snprintf(bLbl, sizeof(bLbl), "None");
                else snprintf(bLbl, sizeof(bLbl), "Button %d", asg);
                draw_rounded_rect(scene, px, iy + 15, pw, rH - 30, 8, sel ? COLOR_BLUE_DARK : COLOR_CARD_WELL);
                draw_rounded_outline(scene, px, iy + 15, pw, rH - 30, 8, sel ? COLOR_BLUE_BRIGHT : COLOR_CARD_BORDER, 1);
                draw_text_centered(scene, bLbl, fontCardDesc, px + pw / 2, iy + 42, sel ? COLOR_WHITE : COLOR_TEXT_MUTED);
            }
            // Also jump straight down to footer below (handled outside this branch cleanly)
        } else if (active.kind == "buzz") {
            draw_rounded_rect(scene, innerX, innerY, innerW, innerH, 14, COLOR_CARD_BG);
            draw_rounded_outline(scene, innerX, innerY, innerW, innerH, 14, COLOR_CARD_BORDER, 1);
            draw_image_scaled(scene, padBuzzCut, innerX + (innerW - 380) / 2, innerY + 28, 380, 175);
            // Must match daemon/include/buzz.h (buzz_to_ds4).
            draw_text_centered(scene, "Buzz! Button Map", fontTitle, innerX + innerW / 2, innerY + 236, COLOR_WHITE);
            draw_text_centered(scene, "Red = Cross   |   Blue = Left   |   Orange = Right   |   Green = Up   |   Yellow = Down",
                               fontValue, innerX + innerW / 2, innerY + 282, COLOR_BLUE_BRIGHT);
            draw_text_centered(scene, "Red + Blue + Yellow = PS button   |   Blue + Yellow = Circle (back)   |   Blue + Green = Options",
                               fontCardDesc, innerX + innerW / 2, innerY + 322, COLOR_OK_GREEN);
            draw_text_centered(scene, "Buzzers join your signed-in profile by themselves - no profile picker, nothing taken from your controller.",
                               fontCardDesc, innerX + innerW / 2, innerY + 362, COLOR_TEXT_MUTED);
        } else {
            draw_rounded_rect(scene, innerX, innerY, innerW, innerH, 14, COLOR_CARD_BG);
            draw_rounded_outline(scene, innerX, innerY, innerW, innerH, 14, COLOR_CARD_BORDER, 1);
            draw_image_scaled(scene, *pick_pad_image(active.kind), innerX + (innerW - 380) / 2, innerY + 40, 380, 180);
            draw_text_centered(scene, "Standard PlayStation / Xbox / Switch Layout Active", fontTitle, innerX + innerW / 2, innerY + 270, COLOR_WHITE);
            draw_text_centered(scene, "Use Axis & Settings (L2/R2 Swap, Switch ABXY, Back Button) or connect a Generic HID pad for custom mapping.",
                               fontCardDesc, innerX + innerW / 2, innerY + 312, COLOR_TEXT_MUTED);
        }
    } else if (active.kind == "buzz") {
        draw_buzz_4unit_tester(scene, innerX, innerY, innerW, innerH, status, padData, true);
    } else {
        // Live Stick & Trigger Readings compact inside workspace
        int stickBoxW = (innerW - 20) / 2;
        draw_rounded_rect(scene, innerX, innerY, stickBoxW, 250, 12, COLOR_CARD_BG);
        draw_rounded_outline(scene, innerX, innerY, stickBoxW, 250, 12, COLOR_CARD_BORDER, 1);
        draw_text(scene, "Left Analog Stick (LS / L3)", fontCardTitle, innerX + 20, innerY + 36, COLOR_WHITE);
        int lcx = innerX + 120, lcy = innerY + 145, sr = 76;
        draw_circle(scene, lcx, lcy, sr, COLOR_CARD_WELL);
        draw_circle_outline(scene, lcx, lcy, sr, COLOR_CARD_BORDER, 2);
        int ldx = lcx + (((int)padData.leftStick.x - 128) * sr) / 128;
        int ldy = lcy + (((int)padData.leftStick.y - 128) * sr) / 128;
        draw_circle(scene, ldx, ldy, 8, COLOR_BLUE_MAIN);
        char sBuf[64];
        snprintf(sBuf, sizeof(sBuf), "X: %d   Y: %d", padData.leftStick.x, padData.leftStick.y);
        draw_text(scene, sBuf, fontValue, innerX + 230, innerY + 135, COLOR_WHITE);

        int rX = innerX + stickBoxW + 20;
        draw_rounded_rect(scene, rX, innerY, stickBoxW, 250, 12, COLOR_CARD_BG);
        draw_rounded_outline(scene, rX, innerY, stickBoxW, 250, 12, COLOR_CARD_BORDER, 1);
        draw_text(scene, "Right Analog Stick (RS / R3)", fontCardTitle, rX + 20, innerY + 36, COLOR_WHITE);
        int rcx = rX + 120, rcy = innerY + 145;
        draw_circle(scene, rcx, rcy, sr, COLOR_CARD_WELL);
        draw_circle_outline(scene, rcx, rcy, sr, COLOR_CARD_BORDER, 2);
        int rdx = rcx + (((int)padData.rightStick.x - 128) * sr) / 128;
        int rdy = rcy + (((int)padData.rightStick.y - 128) * sr) / 128;
        draw_circle(scene, rdx, rdy, 8, COLOR_BLUE_MAIN);
        snprintf(sBuf, sizeof(sBuf), "X: %d   Y: %d", padData.rightStick.x, padData.rightStick.y);
        draw_text(scene, sBuf, fontValue, rX + 230, innerY + 135, COLOR_WHITE);

        // Triggers + Rumble
        draw_rounded_rect(scene, innerX, innerY + 270, innerW, 130, 12, COLOR_CARD_BG);
        draw_rounded_outline(scene, innerX, innerY + 270, innerW, 130, 12, COLOR_CARD_BORDER, 1);
        draw_text(scene, "Analog Triggers (L2 / R2)", fontCardTitle, innerX + 20, innerY + 304, COLOR_WHITE);
        int barW = (innerW - 80) / 2;
        snprintf(sBuf, sizeof(sBuf), "L2: %d / 255", padData.analogButtons.l2);
        draw_text(scene, sBuf, fontCardDesc, innerX + 20, innerY + 338, COLOR_WHITE);
        draw_rounded_rect(scene, innerX + 20, innerY + 350, barW, 18, 5, COLOR_CARD_WELL);
        if (padData.analogButtons.l2 > 0) draw_rounded_rect(scene, innerX + 20, innerY + 350, (padData.analogButtons.l2 * barW) / 255, 18, 5, COLOR_BLUE_MAIN);
        snprintf(sBuf, sizeof(sBuf), "R2: %d / 255", padData.analogButtons.r2);
        draw_text(scene, sBuf, fontCardDesc, innerX + 40 + barW, innerY + 338, COLOR_WHITE);
        draw_rounded_rect(scene, innerX + 40 + barW, innerY + 350, barW, 18, 5, COLOR_CARD_WELL);
        if (padData.analogButtons.r2 > 0) draw_rounded_rect(scene, innerX + 40 + barW, innerY + 350, (padData.analogButtons.r2 * barW) / 255, 18, 5, COLOR_BLUE_MAIN);

        int halfW = (innerW - 20) / 2;
        int botY = innerY + 416;
        // Left: Live Touchpad Finger Tracking + Gyroscope Telemetry
        draw_rounded_rect(scene, innerX, botY, halfW, 114, 12, COLOR_CARD_BG);
        draw_rounded_outline(scene, innerX, botY, halfW, 114, 12, COLOR_CARD_BORDER, 1);
        draw_text(scene, "Touchpad Swipe & Gyro", fontCardTitle, innerX + 20, botY + 34, COLOR_WHITE);
        int tpW = 168, tpH = 68, tpX = innerX + 20, tpY = botY + 40;
        draw_rounded_rect(scene, tpX, tpY, tpW, tpH, 7, COLOR_CARD_WELL);
        draw_rounded_outline(scene, tpX, tpY, tpW, tpH, 7, padData.touch.fingers > 0 ? COLOR_BLUE_BRIGHT : COLOR_CARD_BORDER, 1);
        for (int f = 0; f < padData.touch.fingers && f < 2; f++) {
            int fx = tpX + 6 + (padData.touch.touch[f].x * (tpW - 12)) / 1920;
            int fy = tpY + 6 + (padData.touch.touch[f].y * (tpH - 12)) / 942;
            draw_circle(scene, fx, fy, 6, f == 0 ? COLOR_BLUE_BRIGHT : COLOR_OK_GREEN);
        }
        if (padData.touch.fingers > 0) {
            snprintf(sBuf, sizeof(sBuf), "Touch %dpt: (%d, %d)", (int)padData.touch.fingers, (int)padData.touch.touch[0].x, (int)padData.touch.touch[0].y);
        } else {
            snprintf(sBuf, sizeof(sBuf), "Swipe touchpad to test XY");
        }
        draw_text_fitted(scene, sBuf, fontCardDesc, tpX + tpW + 16, botY + 64, halfW - tpW - 46, padData.touch.fingers > 0 ? COLOR_OK_GREEN : COLOR_TEXT_MUTED);
        snprintf(sBuf, sizeof(sBuf), "Gyro: %.2f, %.2f, %.2f", padData.acell.x, padData.acell.y, padData.acell.z);
        draw_text_fitted(scene, sBuf, fontCardDesc, tpX + tpW + 16, botY + 94, halfW - tpW - 46, COLOR_BLUE_BRIGHT);

        // Right: Dual Motor Rumble Test
        int vibX = innerX + halfW + 20;
        draw_rounded_rect(scene, vibX, botY, halfW, 114, 12, COLOR_CARD_BG);
        draw_rounded_outline(scene, vibX, botY, halfW, 114, 12, COLOR_CARD_BORDER, 1);
        draw_image(scene, btnSquare, vibX + 20, botY + 38);
        draw_text_fitted(scene, "Press [Square] Test Rumble", fontCardTitle, vibX + 66, botY + 54, halfW - 90, COLOR_WHITE);
        const char* vibStateTxt = tester.rumblePhase ? "MOTOR ACTIVE" : (cfg.rumble_index == 0 ? "Vibration: ON - Ready" : "Vibration: OFF (Settings)");
        Color vibStateCol = tester.rumblePhase ? COLOR_OK_GREEN : (cfg.rumble_index == 0 ? COLOR_BLUE_BRIGHT : COLOR_WARN_AMBER);
        draw_text_fitted(scene, vibStateTxt, fontCardDesc, vibX + 66, botY + 86, halfW - 90, vibStateCol);
    }

    // Footer
    scene->DrawRectangle(SAFE_X, FOOTER_DIV_Y, SAFE_W, 2, COLOR_DIVIDER);
    draw_image(scene, btnPs, SAFE_X, FOOTER_DIV_Y + 20);
    draw_text(scene, "Controller Workspace", fontCardTitle, SAFE_X + 54, FOOTER_DIV_Y + 40, COLOR_WHITE);
    draw_text(scene, active.name + "  •  Changes save directly to /data/morylepad/", fontFooter, SAFE_X + 54, FOOTER_DIV_Y + 66, COLOR_BLUE_BRIGHT);

    FooterActionItem actions[5] = {
        { &btnCircle,  "Back",   COLOR_WHITE },
        { &btnCross,   "Save",   COLOR_BLUE_BRIGHT },
        { &btnL1,      "Section",COLOR_TEXT_MUTED },
        { &btnArrows,  "Adjust", COLOR_TEXT_MUTED },
        { &btnOptions, "Exit",   COLOR_TEXT_MUTED }
    };
    draw_footer_legend(scene, fontFooter, actions, 5, SAFE_R, FOOTER_DIV_Y + 46);
}

// =========================================================================
// COLOR STUDIO TAB (y <= 836 strict safe-area compliance)
// =========================================================================
void UI::render_color_studio(Scene2D* scene, const AppConfig& cfg, int selectedCard,
                             const HidStatus& status, bool, const OrbisPadData& padData, uint32_t animTick) {
    draw_inventory_bar(scene, status);
    Color liveCol, accentCol;
    resolve_live_rgb(cfg, animTick, liveCol, accentCol);

    int hVal = 0, sVal = 0, vVal = 0;
    ConfigManager::rgbToHsv(cfg.ds_custom_r, cfg.ds_custom_g, cfg.ds_custom_b, hVal, sVal, vVal);

    const int leftX = SAFE_X, leftW = 980, topY = 180;
    const int visCards = 5, cardH = 114, cardGap = 12;
    int startIdx = (selectedCard >= visCards) ? (selectedCard - visCards + 1) : 0;

    const char* titles[11] = {
        "Lighting Effect Mode", "Multi-Controller Colors", "Lightbar & Dim Brightness",
        "Color Hue Spectrum", "Color Saturation", "Quick Color Preset",
        "FX Animation Speed", "Secondary Accent Color", "Manual Red (R)", "Manual Green (G)", "Manual Blue (B)"
    };
    char vStr[11][64];
    snprintf(vStr[0], 64, "%s", safe_opt(ConfigManager::DS_LIGHTBAR_OPTIONS, cfg.ds_lightbar_mode).c_str());
    snprintf(vStr[1], 64, "%s", cfg.ds_per_controller_color ? "Distinct P1-P12" : "Match All Pads");
    snprintf(vStr[2], 64, "%d%%", cfg.ds_lightbar_brightness);
    snprintf(vStr[3], 64, "%d deg", hVal);
    snprintf(vStr[4], 64, "%d%%", sVal);
    snprintf(vStr[5], 64, "%s", safe_opt(ConfigManager::DS_COLOR_OPTIONS, cfg.ds_lightbar_color).c_str());
    snprintf(vStr[6], 64, "Speed %d / 10", cfg.ds_fx_speed);
    snprintf(vStr[7], 64, "%s", safe_opt(ConfigManager::DS_COLOR_OPTIONS, cfg.ds_secondary_color).c_str());
    snprintf(vStr[8], 64, "%d", cfg.ds_custom_r);
    snprintf(vStr[9], 64, "%d", cfg.ds_custom_g);
    snprintf(vStr[10], 64, "%d", cfg.ds_custom_b);

    for (int i = 0; i < visCards && (startIdx + i) < 11; i++) {
        int idx = startIdx + i;
        int cy = topY + i * (cardH + cardGap);
        bool sel = (idx == selectedCard);
        if (sel) draw_glow_box(scene, leftX, cy, leftW, cardH, 12, COLOR_CARD_SEL, COLOR_BLUE_MAIN, COLOR_BLUE_GLOW);
        else {
            draw_rounded_rect(scene, leftX, cy, leftW, cardH, 12, COLOR_CARD_BG);
            draw_rounded_outline(scene, leftX, cy, leftW, cardH, 12, COLOR_CARD_BORDER, 1);
        }
        draw_text(scene, titles[idx], fontCardTitle, leftX + 24, cy + 38, COLOR_WHITE);
        draw_text_right(scene, vStr[idx], fontValue, leftX + leftW - 26, cy + 38, sel ? COLOR_BLUE_BRIGHT : COLOR_WHITE);
        if (idx == 2) draw_gradient_slider(scene, leftX + 24, cy + 64, leftW - 50, 20, 2, liveCol, cfg.ds_lightbar_brightness, sel);
        else if (idx == 3) draw_gradient_slider(scene, leftX + 24, cy + 64, leftW - 50, 20, 0, liveCol, (hVal * 100) / 360, sel);
        else if (idx == 4) draw_gradient_slider(scene, leftX + 24, cy + 64, leftW - 50, 20, 1, hsv_to_color((float)hVal, 1.0f, 1.0f), sVal, sel);
        else if (idx == 5) {
            for (int p = 0; p < 10; p++) {
                Color sc = { ConfigManager::DS_PRESET_RGB[p][0], ConfigManager::DS_PRESET_RGB[p][1], ConfigManager::DS_PRESET_RGB[p][2] };
                draw_circle(scene, leftX + 36 + p * 48, cy + 74, 13, sc);
                if (cfg.ds_lightbar_color == p) draw_circle_outline(scene, leftX + 36 + p * 48, cy + 74, 17, COLOR_WHITE, 2);
            }
        } else {
            draw_text(scene, "Left/Right adjust   •   L2/R2 fine control", fontCardDesc, leftX + 24, cy + 82, COLOR_TEXT_DIM);
        }
    }

    int rx = leftX + leftW + 24, rw = SAFE_R - rx;
    draw_dualsense_preview(scene, rx, topY, rw, 356, cfg, status, padData, animTick);
    draw_player_dashboard(scene, rx, topY + 372, rw, 276, cfg, status, true);

    scene->DrawRectangle(SAFE_X, FOOTER_DIV_Y, SAFE_W, 2, COLOR_DIVIDER);
    draw_image(scene, btnPs, SAFE_X, FOOTER_DIV_Y + 20);
    draw_text(scene, "MRL Pad's Color Studio", fontCardTitle, SAFE_X + 54, FOOTER_DIV_Y + 40, COLOR_WHITE);
    draw_text(scene, "Every change updates your DualSense LEDs live over Bluetooth & USB", fontFooter, SAFE_X + 54, FOOTER_DIV_Y + 66, COLOR_BLUE_BRIGHT);

    FooterActionItem actions[5] = {
        { &btnArrows,   "Adjust",    COLOR_TEXT_MUTED },
        { &btnL2,       "Fine",      COLOR_TEXT_MUTED },
        { &btnSquare,   "Preset",    COLOR_BLUE_BRIGHT },
        { &btnTriangle, "Reset P1-P4", COLOR_TEXT_MUTED },
        { &btnOptions,  "Exit",      COLOR_TEXT_MUTED }
    };
    draw_footer_legend(scene, fontFooter, actions, 5, SAFE_R, FOOTER_DIV_Y + 46);
}

// =========================================================================
// DUALSENSE PRO TAB
// =========================================================================
void UI::render_dualsense(Scene2D* scene, const AppConfig& cfg, int selectedCard,
                          const HidStatus& status, bool dualsenseConnected) {
    draw_inventory_bar(scene, status);
    const int leftX = SAFE_X, leftW = 980, topY = 180;
    const char* titles[9] = {
        "DualSense Bluetooth Mode", "USB Wired DualSense Mode", "Adaptive Trigger Profile",
        "Adaptive Trigger Target", "Touchpad Player LEDs", "DualSense Speaker Volume",
        "DS4 / Dot Dim Level", "DualSense Edge Slot Reserve", "DualSense Mute Button"
    };
    char spkBuf[24];
    snprintf(spkBuf, sizeof(spkBuf), "%d%%", cfg.ds_speaker_volume);
    std::string vals[9] = {
        safe_opt(ConfigManager::DS_BT_MODE_OPTIONS, cfg.ds_bt_mode),
        safe_opt(ConfigManager::DS_USB_MODE_OPTIONS, cfg.ds_usb_mode),
        safe_opt(ConfigManager::DS_TRIGGER_OPTIONS, cfg.ds_trigger_mode),
        safe_opt(ConfigManager::DS_TRIGGER_TARGET_OPTIONS, cfg.ds_trigger_target),
        safe_opt(ConfigManager::DS_PLAYER_LEDS_OPTIONS, cfg.ds_player_leds),
        spkBuf,
        safe_opt(ConfigManager::DS_BRIGHTNESS_OPTIONS, cfg.ds_brightness),
        safe_opt(ConfigManager::DS_EDGE_SLOT_OPTIONS, cfg.ds_edge_slot),
        safe_opt(ConfigManager::DS_MUTE_OPTIONS, cfg.ds_mute_action)
    };
    const int vis = 5, cardH = 114, gap = 12;
    int start = (selectedCard >= vis) ? (selectedCard - vis + 1) : 0;
    for (int i = 0; i < vis && (start + i) < 9; i++) {
        int idx = start + i;
        int cy = topY + i * (cardH + gap);
        bool sel = (idx == selectedCard);
        if (sel) draw_glow_box(scene, leftX, cy, leftW, cardH, 12, COLOR_CARD_SEL, COLOR_BLUE_MAIN, COLOR_BLUE_GLOW);
        else {
            draw_rounded_rect(scene, leftX, cy, leftW, cardH, 12, COLOR_CARD_BG);
            draw_rounded_outline(scene, leftX, cy, leftW, cardH, 12, COLOR_CARD_BORDER, 1);
        }
        draw_text(scene, titles[idx], fontCardTitle, leftX + 24, cy + 44, COLOR_WHITE);
        draw_text(scene, "Left / Right to cycle option", fontCardDesc, leftX + 24, cy + 78, COLOR_TEXT_DIM);
        draw_text_right(scene, vals[idx], fontValue, leftX + leftW - 26, cy + 56, sel ? COLOR_BLUE_BRIGHT : COLOR_WHITE);
    }

    int rx = leftX + leftW + 24, rw = SAFE_R - rx;
    draw_player_dashboard(scene, rx, topY, rw, 648, cfg, status, dualsenseConnected);

    scene->DrawRectangle(SAFE_X, FOOTER_DIV_Y, SAFE_W, 2, COLOR_DIVIDER);
    draw_image(scene, iconGear, SAFE_X, FOOTER_DIV_Y + 20);
    draw_text(scene, "DualSense Pro Tuning", fontCardTitle, SAFE_X + 54, FOOTER_DIV_Y + 40, COLOR_WHITE);
    draw_text(scene, "Extended 0x31 telemetry, Adaptive Triggers & Multi-Pad Slots", fontFooter, SAFE_X + 54, FOOTER_DIV_Y + 66, COLOR_BLUE_BRIGHT);

    FooterActionItem actions[3] = {
        { &btnArrows,  "Change", COLOR_TEXT_MUTED },
        { &btnCross,   "Save",   COLOR_BLUE_BRIGHT },
        { &btnOptions, "Exit",   COLOR_TEXT_MUTED }
    };
    draw_footer_legend(scene, fontFooter, actions, 3, SAFE_R, FOOTER_DIV_Y + 46);
}

// =========================================================================
// GLOBAL SETTINGS TAB
// =========================================================================
void UI::render_settings(Scene2D* scene, const AppConfig& cfg, int selectedCard, const HidStatus& status) {
    draw_inventory_bar(scene, status);
    const char* titles[10] = {
        "Analog Stick Deadzone", "Trigger Activation Threshold", "Swap Triggers & Bumpers",
        "Controller Vibration", "Nintendo Switch Layout", "PS4 Pop-up Notifications",
        "Back / Select Button Action", "Touchpad Combo Modifier", "Quick Menu Battery Toast", "5+ Controller Overflow Mode"
    };
    std::string vals[10] = {
        safe_opt(ConfigManager::DEADZONE_OPTIONS, cfg.deadzone_index),
        safe_opt(ConfigManager::TRIGGER_OPTIONS, cfg.trigger_index),
        safe_opt(ConfigManager::SWAP_OPTIONS, cfg.swap_index),
        safe_opt(ConfigManager::RUMBLE_OPTIONS, cfg.rumble_index),
        safe_opt(ConfigManager::SWITCH_OPTIONS, cfg.switch_index),
        safe_opt(ConfigManager::NOTIFICATIONS_OPTIONS, cfg.notifications_index),
        safe_opt(ConfigManager::BACK_BUTTON_OPTIONS, cfg.back_button_index),
        safe_opt(ConfigManager::COMBO_MODIFIER_OPTIONS, cfg.combo_modifier_index),
        (cfg.quick_menu_battery_index == 0) ? "Enabled" : "Disabled",
        safe_opt(ConfigManager::OVERFLOW_MODE_OPTIONS, cfg.overflow_mode)
    };
    const int topY = 180, vis = 5, cardH = 114, gap = 12;
    int start = (selectedCard >= vis) ? (selectedCard - vis + 1) : 0;
    for (int i = 0; i < vis && (start + i) < 10; i++) {
        int idx = start + i;
        int cy = topY + i * (cardH + gap);
        bool sel = (idx == selectedCard);
        if (sel) draw_glow_box(scene, SAFE_X, cy, SAFE_W, cardH, 12, COLOR_CARD_SEL, COLOR_BLUE_MAIN, COLOR_BLUE_GLOW);
        else {
            draw_rounded_rect(scene, SAFE_X, cy, SAFE_W, cardH, 12, COLOR_CARD_BG);
            draw_rounded_outline(scene, SAFE_X, cy, SAFE_W, cardH, 12, COLOR_CARD_BORDER, 1);
        }
        draw_text(scene, titles[idx], fontCardTitle, SAFE_X + 28, cy + 44, COLOR_WHITE);
        draw_text(scene, "Press Left / Right to change, Cross to apply & save", fontCardDesc, SAFE_X + 28, cy + 78, COLOR_TEXT_DIM);
        draw_text_right(scene, "<  " + vals[idx] + "  >", fontValue, SAFE_R - 30, cy + 56, sel ? COLOR_BLUE_BRIGHT : COLOR_WHITE);
    }

    scene->DrawRectangle(SAFE_X, FOOTER_DIV_Y, SAFE_W, 2, COLOR_DIVIDER);
    draw_image(scene, iconGear, SAFE_X, FOOTER_DIV_Y + 20);
    draw_text(scene, "Global MRL Pad's Settings", fontCardTitle, SAFE_X + 54, FOOTER_DIV_Y + 40, COLOR_WHITE);
    draw_text(scene, "Applies to DualSense, Xbox, Switch Pro, PS3 & Buzzers", fontFooter, SAFE_X + 54, FOOTER_DIV_Y + 66, COLOR_TEXT_MUTED);

    FooterActionItem actions[3] = {
        { &btnArrows,  "Change Value", COLOR_TEXT_MUTED },
        { &btnCross,   "Save",         COLOR_BLUE_BRIGHT },
        { &btnOptions, "Exit",         COLOR_TEXT_MUTED }
    };
    draw_footer_legend(scene, fontFooter, actions, 3, SAFE_R, FOOTER_DIV_Y + 46);
}

// =========================================================================
// HARDWARE INPUT TESTER & CALIBRATION (All cards end strictly y <= 836)
// =========================================================================
void UI::render_tester(Scene2D* scene, const AppConfig& cfg, const OrbisPadData& padData,
                       const TesterState& tester, const HidStatus& status) {
    draw_inventory_bar(scene, status);
    char buf[128];

    // Slot Selector Row + Buzz Mode Switch (y = 180 .. 224)
    for (int s = 0; s < 4; s++) {
        int sx = SAFE_X + s * 282, sw = 268;
        bool active = (tester.selectedSlot == s);
        bool conn = tester.slotConnected[s];
        draw_rounded_rect(scene, sx, 180, sw, 42, 9, active ? COLOR_CARD_SEL : COLOR_CARD_BG);
        draw_rounded_outline(scene, sx, 180, sw, 42, 9, active ? COLOR_BLUE_MAIN : COLOR_CARD_BORDER, active ? 2 : 1);
        draw_circle(scene, sx + 18, 201, 5, conn ? COLOR_OK_GREEN : COLOR_TEXT_DIM);
        snprintf(buf, sizeof(buf), "Player %d %s", s + 1, conn ? "(Active)" : "(Empty)");
        draw_text_fitted(scene, buf, fontCardDesc, sx + 32, 206, sw - 42, active ? COLOR_WHITE : COLOR_TEXT_DIM);
    }
    int buzzPillW = 288, buzzPillX = SAFE_R - 310 - buzzPillW - 14;
    draw_rounded_rect(scene, buzzPillX, 180, buzzPillW, 42, 9, tester.buzzViewMode ? Color{ 16, 44, 88 } : COLOR_CARD_BG);
    draw_rounded_outline(scene, buzzPillX, 180, buzzPillW, 42, 9, tester.buzzViewMode ? COLOR_BLUE_BRIGHT : COLOR_CARD_BORDER, 1);
    draw_text_centered(scene, tester.buzzViewMode ? "[L2] Buzz! 4-Tester: ON" : "[L2] Buzz! 4-Tester", fontCardDesc,
                       buzzPillX + buzzPillW / 2, 206, tester.buzzViewMode ? COLOR_BLUE_BRIGHT : COLOR_WHITE);

    draw_rounded_rect(scene, SAFE_R - 310, 180, 310, 42, 9, tester.testMode ? Color{ 14, 62, 42 } : COLOR_CARD_BG);
    draw_rounded_outline(scene, SAFE_R - 310, 180, 310, 42, 9, tester.testMode ? COLOR_OK_GREEN : COLOR_CARD_BORDER, 1);
    draw_text_centered(scene, tester.testMode ? "TEST MODE: ON (R3)" : "TEST MODE: OFF (R3)", fontCardDesc, SAFE_R - 155, 206, tester.testMode ? COLOR_OK_GREEN : COLOR_WHITE);

    if (tester.buzzViewMode) {
        draw_buzz_4unit_tester(scene, SAFE_X, 236, SAFE_W, 596, status, padData, false);

        scene->DrawRectangle(SAFE_X, FOOTER_DIV_Y, SAFE_W, 2, COLOR_DIVIDER);
        draw_image(scene, btnPs, SAFE_X, FOOTER_DIV_Y + 20);
        draw_text(scene, "Sony Buzz! 4-Buzzer Hardware Tester (1 | 2 | 3 | 4)", fontCardTitle, SAFE_X + 54, FOOTER_DIV_Y + 40, COLOR_WHITE);
        draw_text(scene, "Press Red / Blue / Orange / Green / Yellow on any Buzzer to verify live response", fontFooter, SAFE_X + 54, FOOTER_DIV_Y + 66, COLOR_BLUE_BRIGHT);

        FooterActionItem actions[4] = {
            { &btnL2,      "Standard View", COLOR_BLUE_BRIGHT },
            { &btnSquare,  "Test LEDs",     COLOR_TEXT_MUTED },
            { &btnArrows,  "Slot",          COLOR_TEXT_MUTED },
            { &btnOptions, "Exit",          COLOR_TEXT_MUTED }
        };
        draw_footer_legend(scene, fontFooter, actions, 4, SAFE_R, FOOTER_DIV_Y + 46);
        return;
    }

    // Dual Sticks Row (y = 236 .. 500)
    int colW = (SAFE_W - 24) / 2;
    int lsX = SAFE_X, rsX = SAFE_X + colW + 24, sY = 236, sH = 264;
    int dzIdx = (cfg.deadzone_index >= 0 && cfg.deadzone_index < (int)ConfigManager::DEADZONE_VALUES.size()) ? cfg.deadzone_index : 4;
    int dzVal = ConfigManager::DEADZONE_VALUES[dzIdx];

    // Left Stick Card
    draw_rounded_rect(scene, lsX, sY, colW, sH, 12, COLOR_CARD_BG);
    draw_rounded_outline(scene, lsX, sY, colW, sH, 12, COLOR_CARD_BORDER, 1);
    draw_text(scene, "Left Analog Stick (LS / L3)", fontCardTitle, lsX + 24, sY + 34, COLOR_WHITE);
    int lcx = lsX + 125, lcy = sY + 150, sr = 84;
    draw_circle(scene, lcx, lcy, sr, COLOR_CARD_WELL);
    draw_circle_outline(scene, lcx, lcy, sr, COLOR_CARD_BORDER, 2);
    scene->DrawRectangle(lcx - sr, lcy, 2 * sr, 1, COLOR_DIVIDER);
    scene->DrawRectangle(lcx, lcy - sr, 1, 2 * sr, COLOR_DIVIDER);
    int ldx = lcx + (((int)padData.leftStick.x - 128) * sr) / 128;
    int ldy = lcy + (((int)padData.leftStick.y - 128) * sr) / 128;
    draw_circle(scene, ldx, ldy, 8, COLOR_BLUE_MAIN);
    snprintf(buf, sizeof(buf), "X: %d  |  Y: %d", padData.leftStick.x, padData.leftStick.y);
    draw_text(scene, buf, fontValue, lsX + 248, sY + 115, COLOR_WHITE);
    snprintf(buf, sizeof(buf), "Deadzone: %s (val %d)", safe_opt(ConfigManager::DEADZONE_OPTIONS, dzIdx).c_str(), dzVal);
    draw_text(scene, buf, fontCardDesc, lsX + 248, sY + 150, COLOR_TEXT_MUTED);
    draw_text(scene, (padData.buttons & ORBIS_PAD_BUTTON_L3) ? "L3 Click: PRESSED" : "L3 Click: Released", fontCardDesc, lsX + 248, sY + 185, (padData.buttons & ORBIS_PAD_BUTTON_L3) ? COLOR_BLUE_BRIGHT : COLOR_TEXT_DIM);

    // Right Stick Card
    draw_rounded_rect(scene, rsX, sY, colW, sH, 12, COLOR_CARD_BG);
    draw_rounded_outline(scene, rsX, sY, colW, sH, 12, COLOR_CARD_BORDER, 1);
    draw_text(scene, "Right Analog Stick (RS / R3)", fontCardTitle, rsX + 24, sY + 34, COLOR_WHITE);
    int rcx = rsX + 125, rcy = sY + 150;
    draw_circle(scene, rcx, rcy, sr, COLOR_CARD_WELL);
    draw_circle_outline(scene, rcx, rcy, sr, COLOR_CARD_BORDER, 2);
    scene->DrawRectangle(rcx - sr, rcy, 2 * sr, 1, COLOR_DIVIDER);
    scene->DrawRectangle(rcx, rcy - sr, 1, 2 * sr, COLOR_DIVIDER);
    int rdx = rcx + (((int)padData.rightStick.x - 128) * sr) / 128;
    int rdy = rcy + (((int)padData.rightStick.y - 128) * sr) / 128;
    draw_circle(scene, rdx, rdy, 8, COLOR_BLUE_MAIN);
    snprintf(buf, sizeof(buf), "X: %d  |  Y: %d", padData.rightStick.x, padData.rightStick.y);
    draw_text(scene, buf, fontValue, rsX + 248, sY + 115, COLOR_WHITE);
    snprintf(buf, sizeof(buf), "Deadzone: %s (val %d)", safe_opt(ConfigManager::DEADZONE_OPTIONS, dzIdx).c_str(), dzVal);
    draw_text(scene, buf, fontCardDesc, rsX + 248, sY + 150, COLOR_TEXT_MUTED);
    draw_text(scene, (padData.buttons & ORBIS_PAD_BUTTON_R3) ? "R3 Click: PRESSED" : "R3 Click: Released", fontCardDesc, rsX + 248, sY + 185, (padData.buttons & ORBIS_PAD_BUTTON_R3) ? COLOR_BLUE_BRIGHT : COLOR_TEXT_DIM);

    // Triggers Row (y = 514 .. 654)
    draw_rounded_rect(scene, SAFE_X, 514, SAFE_W, 140, 12, COLOR_CARD_BG);
    draw_rounded_outline(scene, SAFE_X, 514, SAFE_W, 140, 12, COLOR_CARD_BORDER, 1);
    draw_text(scene, "Triggers & Bumpers (L2 / R2 / L1 / R1)", fontCardTitle, SAFE_X + 24, 548, COLOR_WHITE);
    int bw = colW - 180;
    snprintf(buf, sizeof(buf), "L2: %d / 255", padData.analogButtons.l2);
    draw_text(scene, buf, fontCardDesc, lsX + 24, 588, COLOR_WHITE);
    draw_rounded_rect(scene, lsX + 24, 602, bw, 20, 6, COLOR_CARD_WELL);
    if (padData.analogButtons.l2 > 0) draw_rounded_rect(scene, lsX + 24, 602, (padData.analogButtons.l2 * bw) / 255, 20, 6, COLOR_BLUE_MAIN);
    draw_btn_badge(scene, lsX + colW - 130, 594, 106, 36, "L1", (padData.buttons & ORBIS_PAD_BUTTON_L1) != 0);

    snprintf(buf, sizeof(buf), "R2: %d / 255", padData.analogButtons.r2);
    draw_text(scene, buf, fontCardDesc, rsX + 24, 588, COLOR_WHITE);
    draw_rounded_rect(scene, rsX + 24, 602, bw, 20, 6, COLOR_CARD_WELL);
    if (padData.analogButtons.r2 > 0) draw_rounded_rect(scene, rsX + 24, 602, (padData.analogButtons.r2 * bw) / 255, 20, 6, COLOR_BLUE_MAIN);
    draw_btn_badge(scene, rsX + colW - 130, 594, 106, 36, "R1", (padData.buttons & ORBIS_PAD_BUTTON_R1) != 0);

    // Rumble & Drift Calibration Row (y = 668 .. 832 -> strictly above toast y = 850!)
    int vibY = 668, vibH = 164;
    draw_rounded_rect(scene, lsX, vibY, colW, vibH, 12, COLOR_CARD_BG);
    draw_rounded_outline(scene, lsX, vibY, colW, vibH, 12, COLOR_CARD_BORDER, 1);
    draw_text(scene, "Vibration Feedback Test", fontCardTitle, lsX + 24, vibY + 36, COLOR_WHITE);
    draw_image(scene, btnSquare, lsX + 24, vibY + 62);
    draw_text(scene, "Test Left (Heavy) + Right (Light) Motors", fontCardDesc, lsX + 70, vibY + 84, COLOR_WHITE);
    draw_text(scene, cfg.rumble_index == 0 ? (tester.rumblePhase ? "RUMBLE MOTORS ACTIVE..." : "Enabled - Ready (Press Square)") : "Disabled in Settings (Turn ON in Settings tab)",
              fontCardDesc, lsX + 24, vibY + 132,
              tester.rumblePhase ? COLOR_OK_GREEN : (cfg.rumble_index == 0 ? COLOR_BLUE_BRIGHT : COLOR_WARN_AMBER));

    draw_rounded_rect(scene, rsX, vibY, colW, vibH, 12, COLOR_CARD_BG);
    draw_rounded_outline(scene, rsX, vibY, colW, vibH, 12, COLOR_CARD_BORDER, 1);
    draw_text(scene, "Stick Drift Auto-Calibration", fontCardTitle, rsX + 24, vibY + 36, COLOR_WHITE);
    if (tester.calib.active) {
        snprintf(buf, sizeof(buf), "Sampling noise: max deviation %d...", tester.calib.maxNoise);
        draw_text(scene, buf, fontCardDesc, rsX + 24, vibY + 86, COLOR_BLUE_BRIGHT);
    } else if (tester.calib.completed) {
        snprintf(buf, sizeof(buf), "Noise: %d  •  Suggested: %s", tester.calib.maxNoise,
                 safe_opt(ConfigManager::DEADZONE_OPTIONS, tester.calib.suggestedIndex).c_str());
        draw_text(scene, buf, fontCardDesc, rsX + 24, vibY + 84, COLOR_WHITE);
        draw_image(scene, btnCross, rsX + 24, vibY + 106);
        draw_text(scene, "Apply suggested deadzone", fontCardDesc, rsX + 70, vibY + 128, COLOR_BLUE_BRIGHT);
    } else {
        draw_image(scene, btnTriangle, rsX + 24, vibY + 62);
        draw_text(scene, "Analyze Stick Drift (3s)", fontCardDesc, rsX + 70, vibY + 84, COLOR_WHITE);
    }

    scene->DrawRectangle(SAFE_X, FOOTER_DIV_Y, SAFE_W, 2, COLOR_DIVIDER);
    draw_image(scene, btnPs, SAFE_X, FOOTER_DIV_Y + 20);
    snprintf(buf, sizeof(buf), "Input Tester - Slot %d", tester.selectedSlot + 1);
    draw_text(scene, buf, fontCardTitle, SAFE_X + 54, FOOTER_DIV_Y + 40, COLOR_WHITE);
    draw_text(scene, "Real-time hardware telemetry per virtual slot", fontFooter, SAFE_X + 54, FOOTER_DIV_Y + 66, COLOR_BLUE_BRIGHT);

    FooterActionItem actions[5] = {
        { &btnR3,       "Test Mode", COLOR_BLUE_BRIGHT },
        { &btnArrows,   "Slot",      COLOR_TEXT_MUTED },
        { &btnSquare,   "Rumble",    COLOR_TEXT_MUTED },
        { &btnTriangle, "Calib",     COLOR_TEXT_MUTED },
        { &btnOptions,  "Exit",      COLOR_TEXT_MUTED }
    };
    draw_footer_legend(scene, fontFooter, actions, 5, SAFE_R, FOOTER_DIV_Y + 46);
}

// =========================================================================
// GENERIC HID REMAP TAB (y <= 832 strict no-toast-overlap compliance!)
// =========================================================================
void UI::render_remap(Scene2D* scene, const HidStatus& status, const HidProfile& profile,
                      int selectedRow, const OrbisPadData& padData, bool testMode) {
    if (!scene) return;
    int leftW = SAFE_W - 404;
    int testCardX = SAFE_X + leftW + 20;

    draw_rounded_rect(scene, SAFE_X, 146, leftW, 76, 12, COLOR_CARD_BG);
    draw_rounded_outline(scene, SAFE_X, 146, leftW, 76, 12, COLOR_CARD_BORDER, 1);
    draw_image(scene, iconRemap, SAFE_X + 18, 146 + (76 - iconRemap.height) / 2);
    char devTitle[128];
    snprintf(devTitle, sizeof(devTitle), "Generic HID: %s", status.name.c_str());
    draw_text_fitted(scene, devTitle, fontCardTitle, SAFE_X + 70, 178, leftW - 92, COLOR_WHITE);
    char devSub[256];
    snprintf(devSub, sizeof(devSub), "Player %d (%s)  •  VID 0x%04X | PID 0x%04X  •  %04X_%04X.ini",
             status.player_slot, status.user_name.c_str(), status.vid, status.pid, status.vid, status.pid);
    draw_text_fitted(scene, devSub, fontCardDesc, SAFE_X + 70, 206, leftW - 92, COLOR_TEXT_MUTED);

    draw_rounded_rect(scene, testCardX, 146, 384, 76, 12, testMode ? Color{ 15, 60, 40 } : COLOR_CARD_BG);
    draw_rounded_outline(scene, testCardX, 146, 384, 76, 12, testMode ? COLOR_OK_GREEN : COLOR_CARD_BORDER, testMode ? 2 : 1);
    draw_image(scene, btnR3, testCardX + 18, 146 + (76 - btnR3.height) / 2);
    draw_text(scene, testMode ? "TEST MODE: ACTIVE" : "TEST MODE: OFF", fontCardTitle, testCardX + 64, 178, testMode ? COLOR_OK_GREEN : COLOR_WHITE);
    draw_text(scene, testMode ? "Press R3 to return" : "Press R3 to test buttons", fontCardDesc, testCardX + 64, 206, COLOR_BLUE_BRIGHT);

    const int COL_GAP = 40;
    const int COL_W = (SAFE_W - COL_GAP) / 2;
    const int ROW_H = 74;
    const int ROW_GAP = 12;
    const int GRID_Y = 236; // 7 rows * 86 - 12 = 590 -> ends cleanly at y = 826 (above toast!)

    const ImageRGBA* icons[ACT_COUNT] = {
        &btnCross, &btnCircle, &btnSquare, &btnTriangle,
        &btnL1, &btnR1, &btnL2, &btnR2,
        &btnShare, &btnOptions, &btnPs, &btnTouchpad, &btnL3, &btnR3
    };

    for (int i = 0; i < ACT_COUNT; i++) {
        int col = (i < 7) ? 0 : 1;
        int row = (i < 7) ? i : (i - 7);
        int itemX = SAFE_X + col * (COL_W + COL_GAP);
        int itemY = GRID_Y + row * (ROW_H + ROW_GAP);
        bool isSelected = (!testMode && selectedRow == i);
        bool isPressed = (padData.buttons & HidProfile::ACTIONS[i].ds4_bit) != 0;

        Color bg = isPressed ? Color{ 15, 90, 55 } : (isSelected ? COLOR_CARD_SEL : COLOR_CARD_BG);
        Color border = isPressed ? COLOR_OK_GREEN : (isSelected ? COLOR_BLUE_MAIN : COLOR_CARD_BORDER);
        if (isSelected && !isPressed) draw_glow_box(scene, itemX, itemY, COL_W, ROW_H, 10, bg, border, COLOR_BLUE_GLOW);
        else {
            draw_rounded_rect(scene, itemX, itemY, COL_W, ROW_H, 10, bg);
            draw_rounded_outline(scene, itemX, itemY, COL_W, ROW_H, 10, border, isPressed ? 2 : 1);
        }

        const ImageRGBA* iconToDraw = icons[i];
        int iconW = (iconToDraw && iconToDraw->width > 0) ? iconToDraw->width : 36;
        if (iconToDraw && iconToDraw->pixels) draw_image(scene, *iconToDraw, itemX + 18, itemY + (ROW_H - iconToDraw->height) / 2);

        int pillW = 196, pillX = itemX + COL_W - pillW - 16;
        draw_text_fitted(scene, HidProfile::ACTIONS[i].display_name, fontCardTitle, itemX + iconW + 34, itemY + 44, pillX - (itemX + iconW + 46),
                         isSelected ? COLOR_WHITE : Color{ 220, 232, 248 });

        int assigned = profile.get_assigned_button(i);
        char btnLabel[32];
        if (assigned == 0) snprintf(btnLabel, sizeof(btnLabel), "None");
        else snprintf(btnLabel, sizeof(btnLabel), "Button %d", assigned);

        draw_rounded_rect(scene, pillX, itemY + 15, pillW, ROW_H - 30, 8, isSelected ? COLOR_BLUE_DARK : COLOR_CARD_WELL);
        draw_rounded_outline(scene, pillX, itemY + 15, pillW, ROW_H - 30, 8, isSelected ? COLOR_BLUE_BRIGHT : COLOR_CARD_BORDER, 1);
        draw_text_centered(scene, btnLabel, fontCardDesc, pillX + pillW / 2, itemY + 42,
                           isSelected ? COLOR_WHITE : (isPressed ? COLOR_OK_GREEN : COLOR_TEXT_MUTED));
    }

    scene->DrawRectangle(SAFE_X, FOOTER_DIV_Y, SAFE_W, 2, COLOR_DIVIDER);
    draw_image(scene, iconRemap, SAFE_X, FOOTER_DIV_Y + 20);
    draw_text(scene, "HID Button Remapping", fontCardTitle, SAFE_X + 54, FOOTER_DIV_Y + 40, COLOR_WHITE);
    draw_text(scene, "Changes saved per VID/PID profile in /data/morylepad/controllers/", fontFooter, SAFE_X + 54, FOOTER_DIV_Y + 66, COLOR_BLUE_BRIGHT);
    FooterActionItem actions[5] = {
        { &btnR3,       "Test Mode", COLOR_BLUE_BRIGHT },
        { &btnCross,    "Save",      COLOR_BLUE_BRIGHT },
        { &btnSquare,   "Defaults",  COLOR_TEXT_MUTED },
        { &btnArrows,   "Assign",    COLOR_TEXT_MUTED },
        { &btnOptions,  "Exit",      COLOR_TEXT_MUTED }
    };
    draw_footer_legend(scene, fontFooter, actions, 5, SAFE_R, FOOTER_DIV_Y + 46);
}

// =========================================================================
// MAIN ROUTER & TOP HEADER BAR (Single clean tab strip, NO duplicate sidebar)
// =========================================================================
void UI::render(Scene2D* scene, const AppConfig& cfg, int currentTabId, int selectedCard,
                int toastFrames, const OrbisPadData& padData, const TesterState& tester,
                const char* toastMsg, bool hidConnected, const HidStatus* hidStatus,
                const HidProfile* hidProfile, int remapSelectedRow, bool remapTestMode,
                const PkgUpdater* updater, bool dualsenseConnected, int dsSelectedCard,
                int colorSelectedCard, int ctrlSelectedRow,
                bool controllerEditorOpen, int controllerEditorSection) {
    if (!scene) return;
    static uint32_t s_animTick = 0;
    s_animTick++;

    HidStatus fallbackStatus;
    const HidStatus& st = hidStatus ? *hidStatus : fallbackStatus;

    draw_backdrop(scene);

    // 1. Single Clean Header (y = 48 .. 116, strictly inside x = 88 .. 1832)
    Color liveCol, accentNow;
    resolve_live_rgb(cfg, s_animTick, liveCol, accentNow);

    // Top-Left Title: MRL Pad's
    scene->DrawRectangle(SAFE_X, 58, 5, 48, accentNow);
    draw_text(scene, "MRL Pad's", fontTitle, SAFE_X + 18, 82, COLOR_WHITE);
    draw_text(scene, "STUDIO " MORYLEFAMILY_VERSION_STRING, fontCardDesc, SAFE_X + 20, 105, COLOR_BLUE_BRIGHT);

    struct TabDef { int id; const char* title; };
    std::vector<TabDef> tabs;
    tabs.push_back({ TAB_CONTROLLERS,  "Controllers" });
    tabs.push_back({ TAB_COLOR_STUDIO, "Color Studio" });
    tabs.push_back({ TAB_DUALSENSE,    "DualSense Pro" });
    tabs.push_back({ TAB_SETTINGS,     "Settings" });
    tabs.push_back({ TAB_TESTER,       "Tester" });
    if (hidConnected) tabs.push_back({ TAB_REMAP_HID, "HID Remap" });
    tabs.push_back({ TAB_INFO,         "System" });

    int tabPillW = hidConnected ? 112 : 124;
    int tabGap = 8;
    int navX = SAFE_X + 216;

    draw_image(scene, btnL1, navX, 66);
    int tx = navX + 52;
    for (size_t t = 0; t < tabs.size(); t++) {
        bool act = (tabs[t].id == currentTabId);
        if (act) {
            draw_glow_box(scene, tx, 60, tabPillW, 44, 10, COLOR_CARD_SEL, COLOR_BLUE_MAIN, COLOR_BLUE_GLOW);
        } else {
            draw_rounded_rect(scene, tx, 60, tabPillW, 44, 10, Color{ 12, 22, 40 });
            draw_rounded_outline(scene, tx, 60, tabPillW, 44, 10, COLOR_GLASS_BORDER, 1);
        }
        draw_text_centered(scene, tabs[t].title, fontCardDesc, tx + tabPillW / 2, 88, act ? COLOR_WHITE : COLOR_TEXT_MUTED);
        tx += tabPillW + tabGap;
    }
    draw_image(scene, btnR1, tx + 2, 66);

    // Top-Right: Compact Telemetry Pill + Actual MRL Pad's Emblem Logo
    int logoW = (mrlLogo.pixels && mrlLogo.width > 0) ? mrlLogo.width : 134;
    int logoH = (mrlLogo.pixels && mrlLogo.height > 0) ? mrlLogo.height : 68;
    int logoX = SAFE_R - logoW;
    int logoY = 49 + (68 - logoH) / 2;

    int stW = 248;
    int stX = logoX - stW - 14;
    std::vector<UiControllerEntry> allCtrls = build_unified_controllers(st, tester);
    bool hasAny = !allCtrls.empty() || st.connected;
    draw_rounded_rect(scene, stX, 56, stW, 52, 12, Color{ 12, 24, 46 });
    draw_rounded_outline(scene, stX, 56, stW, 52, 12, COLOR_GLASS_BORDER, 1);
    draw_circle(scene, stX + 18, 82, 6, hasAny ? COLOR_OK_GREEN : COLOR_WARN_AMBER);
    char pillLine1[64], pillLine2[64];
    // Line 1: how many things are plugged in. Line 2: the lowest battery that
    // needs charging soon, if any -- the one number worth glancing at.
    int nCtrl = (int)allCtrls.size();
    if (nCtrl == 1) snprintf(pillLine1, sizeof(pillLine1), "1 controller connected");
    else if (nCtrl > 1) snprintf(pillLine1, sizeof(pillLine1), "%d controllers connected", nCtrl);
    else snprintf(pillLine1, sizeof(pillLine1), "No controllers yet");

    int lowPct = 101, lowSlot = 0;
    for (size_t i = 0; i < allCtrls.size(); i++) {
        const UiControllerEntry& c = allCtrls[i];
        if (c.batteryPct >= 0 && c.extendedMode && !c.batteryCharging && c.batteryPct < lowPct) {
            lowPct = c.batteryPct;
            lowSlot = c.slot;
        }
    }
    if (nCtrl == 0) snprintf(pillLine2, sizeof(pillLine2), "Plug in or pair one");
    else if (lowPct <= 20) snprintf(pillLine2, sizeof(pillLine2), "P%d battery low: %d%%", lowSlot, lowPct);
    else snprintf(pillLine2, sizeof(pillLine2), "MRL Pad's is running");
    draw_text_fitted(scene, pillLine1, fontCardDesc, stX + 32, 78, stW - 42, COLOR_WHITE);
    draw_text_fitted(scene, pillLine2, fontCardDesc, stX + 32, 98, stW - 42,
                     lowPct <= 20 ? COLOR_WARN_AMBER : (hasAny ? COLOR_BLUE_BRIGHT : COLOR_TEXT_MUTED));

    if (mrlLogo.pixels) {
        draw_image(scene, mrlLogo, logoX, logoY);
    } else {
        draw_brand_emblem(scene, logoX + (logoW - 52) / 2, 56, accentNow);
    }

    // 2. Render Active View
    if (currentTabId == TAB_CONTROLLERS) {
        if (controllerEditorOpen) {
            render_controller_editor(scene, cfg, ctrlSelectedRow, controllerEditorSection,
                                     colorSelectedCard, dsSelectedCard, selectedCard, remapSelectedRow,
                                     remapTestMode, st, hidProfile ? *hidProfile : HidProfile(),
                                     padData, tester, hidConnected, dualsenseConnected, s_animTick);
        } else {
            render_controllers(scene, cfg, ctrlSelectedRow, st, tester, dualsenseConnected, padData, s_animTick);
        }
    } else if (currentTabId == TAB_COLOR_STUDIO) {
        render_color_studio(scene, cfg, colorSelectedCard, st, dualsenseConnected, padData, s_animTick);
    } else if (currentTabId == TAB_DUALSENSE) {
        render_dualsense(scene, cfg, dsSelectedCard, st, dualsenseConnected);
    } else if (currentTabId == TAB_SETTINGS) {
        render_settings(scene, cfg, selectedCard, st);
    } else if (currentTabId == TAB_TESTER) {
        render_tester(scene, cfg, padData, tester, st);
    } else if (currentTabId == TAB_REMAP_HID && hidConnected && hidStatus && hidProfile) {
        render_remap(scene, *hidStatus, *hidProfile, remapSelectedRow, padData, remapTestMode);
    } else {
        // TAB_INFO (System Info — all cards end strictly y <= 832!)
        draw_inventory_bar(scene, st);
        draw_rounded_rect(scene, SAFE_X, 180, SAFE_W, 400, 14, COLOR_CARD_BG);
        draw_rounded_outline(scene, SAFE_X, 180, SAFE_W, 400, 14, COLOR_CARD_BORDER, 1);
        scene->DrawRectangle(SAFE_X + 24, 202, 5, 26, COLOR_BLUE_MAIN);
        draw_text(scene, "MRL Pad's Studio " MORYLEFAMILY_VERSION_STRING " - System & GoldHEN Engine", fontCardTitle, SAFE_X + 42, 222, COLOR_WHITE);

        const char* lines[8] = {
            "Daemon Binary:     /data/payloads/morylepad.bin (GoldHEN AutoRun Active)",
            "Configuration:     /data/morylepad/morylepad.ini",
            "Profiles Folder:   /data/morylepad/controllers/",
            "Bluetooth Engine:  PS5 DualSense & Edge 0x31 Extended + 3D Quaternion Gyro",
            "Supported USB:     Xbox 360/One, Switch Pro, PS3, DS4, Sony Buzz! 4-Hub, HID",
            "Multi-Pad Slots:   4x Native Virtual DS4 + Up to 8x Overflow Co-Pilot Slots",
            "Quick Menu Battery: Hold [PS] button for instant battery overlay toast",
            (updater && updater->get_state() == UPDATER_UPDATE_AVAILABLE) ? "Update Status: New PKG release ready!" : "System Status: Ready & Running Smoothly"
        };
        for (int i = 0; i < 8; i++) {
            draw_text_fitted(scene, lines[i], fontCardDesc, SAFE_X + 36, 266 + i * 38, SAFE_W - 72, (i == 7) ? COLOR_OK_GREEN : COLOR_TEXT_MUTED);
        }

        // Kernel Bridge Telemetry Card (ends at y = 810, safely clear of toast!)
        draw_rounded_rect(scene, SAFE_X, 600, SAFE_W, 210, 14, COLOR_CARD_BG);
        draw_rounded_outline(scene, SAFE_X, 600, SAFE_W, 210, 14, COLOR_CARD_BORDER, 1);
        scene->DrawRectangle(SAFE_X + 24, 622, 5, 24, COLOR_BLUE_MAIN);
        draw_text(scene, "Live Kernel Bridge Telemetry", fontCardTitle, SAFE_X + 42, 642, COLOR_WHITE);
        char tel1[128], tel2[128];
        snprintf(tel1, sizeof(tel1), "Firmware: %s   |   ctx: %s   |   cap_rc: %d   |   Stage: %d   |   MAC Hits: %d",
                 st.fw_bcd.empty() ? "Auto" : st.fw_bcd.c_str(), st.ctx_off.c_str(), st.cap_rc, st.cap_stage, st.cap_mac_hits);
        snprintf(tel2, sizeof(tel2), "Connected Counts -> PS4: %d  •  PS5: %d  •  Xbox: %d  •  Buzz!: %d  •  Switch: %d  •  HID: %d",
                 st.ps4_count + st.ps4_usb_count, st.ps5_count, st.xbox_count, st.buzz_count, st.switch_count, st.hid_count);
        draw_text_fitted(scene, tel1, fontValue, SAFE_X + 36, 700, SAFE_W - 72, COLOR_WHITE);
        draw_text_fitted(scene, tel2, fontCardDesc, SAFE_X + 36, 750, SAFE_W - 72, COLOR_BLUE_BRIGHT);

        scene->DrawRectangle(SAFE_X, FOOTER_DIV_Y, SAFE_W, 2, COLOR_DIVIDER);
        draw_image(scene, iconInfo, SAFE_X, FOOTER_DIV_Y + 20);
        draw_text(scene, "MRL Pad's System Info", fontCardTitle, SAFE_X + 54, FOOTER_DIV_Y + 40, COLOR_WHITE);
        draw_text(scene, "Press [L1] / [R1] to switch tabs", fontFooter, SAFE_X + 54, FOOTER_DIV_Y + 66, COLOR_TEXT_MUTED);
        FooterActionItem actions[3] = {
            { &btnSquare,  "Reinstall",   COLOR_BLUE_BRIGHT },
            { &btnCross,   "Controllers", COLOR_TEXT_MUTED },
            { &btnOptions, "Exit",        COLOR_TEXT_MUTED }
        };
        draw_footer_legend(scene, fontFooter, actions, 3, SAFE_R, FOOTER_DIV_Y + 46);
    }

    // 3. Dedicated Non-Overlapping Toast Zone (y = 852 .. 896, strictly between CONTENT_BOT_Y=836 and FOOTER_DIV_Y=912)
    if (toastFrames > 0 && toastMsg && toastMsg[0] != '\0') {
        int tw = scene->GetTextWidth(toastMsg, fontCardTitle);
        int boxW = tw + 80;
        if (boxW < 420) boxW = 420;
        if (boxW > 1100) boxW = 1100;
        int boxX = 960 - boxW / 2, boxY = 852, boxH = 44;
        draw_glow_box(scene, boxX, boxY, boxW, boxH, 10, Color{ 16, 40, 82 }, COLOR_BLUE_MAIN, COLOR_BLUE_GLOW);
        draw_text_centered(scene, fit_text(scene, toastMsg, fontCardTitle, boxW - 40), fontCardTitle, 960, boxY + 29, COLOR_WHITE);
    }
}

void UI::render_update_screen(Scene2D* scene, int phase, int percent, uint64_t received, uint64_t total,
                              const std::string& version, int frameID) {
    if (!scene) return;
    draw_backdrop(scene);
    const int cx = 960;

    // Logo, large and centred (keeps the file's aspect ratio)
    const ImageRGBA& big = (mrlLogoLarge.pixels && mrlLogoLarge.width > 0) ? mrlLogoLarge : mrlLogo;
    if (big.pixels && big.width > 0) {
        int lw = 560, lh = (big.height * lw) / big.width;
        draw_image_scaled(scene, big, cx - lw / 2, 250 - lh / 2, lw, lh);
    } else {
        draw_text_centered(scene, "MRL Pad's", fontTitle, cx, 260, COLOR_WHITE);
    }

    const int py = 470, pw = 820, ph = 300, px = cx - pw / 2;
    draw_rounded_rect(scene, px, py, pw, ph, 18, COLOR_GLASS_PANEL);
    draw_rounded_outline(scene, px, py, pw, ph, 18, COLOR_GLASS_BORDER, 1);

    if (phase == 0) {
        // Spinner: 12 dots, a bright head chasing round
        const int sx = cx, sy = py + 110, R = 38;
        int head = (frameID / 4) % 12;
        for (int i = 0; i < 12; i++) {
            float a = (float)i * 6.2831853f / 12.0f - 1.5707963f;
            int dx = (int)(cosf(a) * R), dy = (int)(sinf(a) * R);
            int age = (head - i + 12) % 12;
            float k = 1.0f - age / 12.0f;
            Color c = blend_color(Color{ 20, 40, 80 }, COLOR_BLUE_BRIGHT, k);
            draw_circle(scene, sx + dx, sy + dy, age == 0 ? 8 : 6, c);
        }
        draw_text_centered(scene, "Checking for updates...", fontTitle, cx, py + 210, COLOR_WHITE);
        draw_text_centered(scene, "This only takes a moment", fontCardDesc, cx, py + 252, COLOR_TEXT_MUTED);
    } else if (phase == 1) {
        char title[96];
        snprintf(title, sizeof(title), "Downloading update %s", version.c_str());
        draw_text_centered(scene, title, fontTitle, cx, py + 78, COLOR_WHITE);

        int bx = px + 60, bw = pw - 120, by = py + 128, bh = 26;
        if (percent < 0) percent = 0;
        if (percent > 100) percent = 100;
        draw_rounded_rect(scene, bx, by, bw, bh, bh / 2, Color{ 10, 20, 38 });
        int fw = (bw * percent) / 100;
        if (fw > bh) {
            draw_rounded_rect(scene, bx, by, fw, bh, bh / 2, COLOR_BLUE_MAIN);
            // moving sheen on the filled part
            int sh = bx + ((frameID * 9) % (fw + 120)) - 60;
            for (int i = 0; i < 60; i++) {
                int xx = sh + i;
                if (xx > bx + 4 && xx < bx + fw - 4) {
                    uint8_t a = (uint8_t)(70 - abs(i - 30) * 2);
                    for (int yy = by + 4; yy < by + bh - 4; yy++) scene->DrawPixelBlend(xx, yy, COLOR_WHITE, a);
                }
            }
        }
        draw_rounded_outline(scene, bx, by, bw, bh, bh / 2, COLOR_BLUE_BRIGHT, 1);

        char pct[16];
        snprintf(pct, sizeof(pct), "%d%%", percent);
        draw_text_centered(scene, pct, fontTitle, cx, py + 214, COLOR_BLUE_BRIGHT);
        char mb[64];
        snprintf(mb, sizeof(mb), "%.1f MB of %.1f MB", received / 1048576.0, total / 1048576.0);
        draw_text_centered(scene, mb, fontCardDesc, cx, py + 252, COLOR_TEXT_MUTED);
    } else {
        draw_circle(scene, cx, py + 72, 30, COLOR_OK_GREEN);
        draw_text_centered(scene, "OK", fontCardTitle, cx, py + 81, COLOR_WHITE);
        char title[96];
        snprintf(title, sizeof(title), "Update %s downloaded", version.c_str());
        draw_text_centered(scene, title, fontTitle, cx, py + 150, COLOR_WHITE);
        draw_text_centered(scene, "1. GoldHEN Package Installer  ->  install MRL_Pads.pkg", fontValue, cx, py + 200, COLOR_BLUE_BRIGHT);
        draw_text_centered(scene, "2. Open MRL Pad's once, then restart the PS4", fontValue, cx, py + 240, COLOR_BLUE_BRIGHT);
    }

    // Footer
    scene->DrawRectangle(SAFE_X, FOOTER_DIV_Y, SAFE_W, 2, COLOR_DIVIDER);
    char ver[64];
    snprintf(ver, sizeof(ver), "MRL Pad's %s", MORYLEFAMILY_VERSION_STRING);
    draw_text(scene, ver, fontCardTitle, SAFE_X, FOOTER_DIV_Y + 40, COLOR_WHITE);
    draw_text(scene, "Updates come from github.com/Moryle/MRL-Pads", fontFooter, SAFE_X, FOOTER_DIV_Y + 66, COLOR_TEXT_MUTED);
    if (phase == 1) {
        FooterActionItem a[1] = { { &btnCircle, "Skip (keeps downloading)", COLOR_TEXT_MUTED } };
        draw_footer_legend(scene, fontFooter, a, 1, SAFE_R, FOOTER_DIV_Y + 46);
    } else if (phase == 2) {
        FooterActionItem a[1] = { { &btnCross, "Continue", COLOR_BLUE_BRIGHT } };
        draw_footer_legend(scene, fontFooter, a, 1, SAFE_R, FOOTER_DIV_Y + 46);
    }
}

void UI::render_wizard(Scene2D* scene, const InstallResult& res, int) {
    if (!scene) return;
    draw_backdrop(scene);

    scene->DrawRectangle(SAFE_X, 58, 5, 48, COLOR_BLUE_MAIN);
    draw_text(scene, "MRL Pad's", fontTitle, SAFE_X + 18, 82, COLOR_WHITE);
    draw_text(scene, res.isUpdate ? "Update & Migration Complete" : "First-Launch Setup Complete", fontSubtitle, SAFE_X + 20, 106, COLOR_BLUE_BRIGHT);
    if (mrlLogo.pixels) {
        draw_image(scene, mrlLogo, SAFE_R - mrlLogo.width, 49);
    }

    draw_rounded_rect(scene, SAFE_X, 160, SAFE_W, 640, 16, COLOR_GLASS_PANEL);
    draw_rounded_outline(scene, SAFE_X, 160, SAFE_W, 640, 16, COLOR_GLASS_BORDER, 1);

    draw_text(scene, res.isUpdate ? "MRL Pad's Updated Successfully" : "MRL Pad's Installed & Ready", fontTitle, SAFE_X + 42, 224, COLOR_OK_GREEN);

    struct Step { const char* title; bool ok; const char* sub; };
    Step steps[3] = {
        { "Background Daemon Deployed", res.payloadCopied, "/data/payloads/morylepad.bin installed & verified" },
        { "Configuration Migrated",     res.configCreated, "/data/morylepad/morylepad.ini + HID profiles synced" },
        { "GoldHEN Autoboot Ready",     res.autobootConfigured, "/data/GoldHEN/payloads.ini configured for auto-launch" }
    };
    for (int i = 0; i < 3; i++) {
        int cy = 264 + i * 162;
        draw_rounded_rect(scene, SAFE_X + 40, cy, SAFE_W - 80, 138, 12, COLOR_CARD_BG);
        draw_rounded_outline(scene, SAFE_X + 40, cy, SAFE_W - 80, 138, 12, steps[i].ok ? COLOR_BLUE_MAIN : COLOR_ERR_RED, 1);
        draw_circle(scene, SAFE_X + 86, cy + 69, 14, steps[i].ok ? COLOR_OK_GREEN : COLOR_ERR_RED);
        draw_text(scene, steps[i].title, fontCardTitle, SAFE_X + 124, cy + 56, COLOR_WHITE);
        draw_text(scene, steps[i].sub, fontCardDesc, SAFE_X + 124, cy + 92, COLOR_TEXT_MUTED);
    }

    scene->DrawRectangle(SAFE_X, FOOTER_DIV_Y, SAFE_W, 2, COLOR_DIVIDER);
    draw_image(scene, iconInfo, SAFE_X, FOOTER_DIV_Y + 20);
    draw_text(scene, "MRL Pad's Setup Complete", fontCardTitle, SAFE_X + 54, FOOTER_DIV_Y + 40, COLOR_WHITE);
    draw_text(scene, "GoldHEN will auto-launch MRL Pad's daemon on every startup", fontFooter, SAFE_X + 54, FOOTER_DIV_Y + 66, COLOR_TEXT_MUTED);
    FooterActionItem actions[1] = { { &btnCross, "Continue to Studio", COLOR_BLUE_BRIGHT } };
    draw_footer_legend(scene, fontFooter, actions, 1, SAFE_R, FOOTER_DIV_Y + 46);
}
