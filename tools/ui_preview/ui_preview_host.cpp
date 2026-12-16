#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <string>
#include <vector>
#include <map>

#define STB_TRUETYPE_IMPLEMENTATION
#include <stb/stb_truetype.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb/stb_image_write.h>

#include "common/graphics.h"
#include "ui.h"
#include "config_manager.h"
#include "hid_profile.h"
#include "installer.h"
#include "pkg_updater.h"

struct HostFontFace {
    std::vector<uint8_t> ttfData;
    stbtt_fontinfo info;
    int pixelSize;
    float scale;
    int ascentPx;
    int lineHeightPx;
};

static bool host_file_readable(const std::string& p) {
    FILE* fp = fopen(p.c_str(), "rb");
    if (fp) { fclose(fp); return true; }
    return false;
}

static std::string translate_app0_path(const char* p) {
    if (!p) return "";
    std::string s(p);
    const std::string prefix = "/app0/";
    if (s.compare(0, prefix.size(), prefix) == 0) {
        std::string rel = s.substr(prefix.size());
        const char* bases[] = {
            "OneFamily/app/",
            "app/",
            "../../app/",
            "../app/"
        };
        for (int i = 0; i < 4; i++) {
            std::string cand = std::string(bases[i]) + rel;
            if (host_file_readable(cand)) return cand;
        }
        return std::string("OneFamily/app/") + rel;
    }
    return s;
}

Scene2D::Scene2D(int w, int h, int pixelDepth)
    : ftLib(NULL), width(w), height(h), depth(pixelDepth), video(1),
      directMemOff(0), directMemAllocationSize(0), videoMemSP(0), videoMem(NULL),
      frameBuffers(NULL), flipQueue(NULL), frameBufferSize(w * h * pixelDepth),
      frameBufferCount(0), activeFrameBufferIdx(0) {
    memset(&attr, 0, sizeof(attr));
    ramBackBuffer = (uint32_t*)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (ramBackBuffer) memset(ramBackBuffer, 0, (size_t)w * (size_t)h * sizeof(uint32_t));
}

Scene2D::~Scene2D() {
    if (ramBackBuffer) { free(ramBackBuffer); ramBackBuffer = NULL; }
}

bool Scene2D::Init(size_t, int) { return ramBackBuffer != NULL; }
void Scene2D::SetActiveFrameBuffer(int index) { activeFrameBufferIdx = index; }
void Scene2D::SubmitFlip(int) {}
void Scene2D::FrameWait(int) {}
void Scene2D::FrameBufferSwap() {}
void Scene2D::FrameBufferClear() { FrameBufferFill(Color{ 255, 255, 255 }); }

void Scene2D::FrameBufferFill(Color color) {
    DrawRectangle(0, 0, width, height, color);
}

void Scene2D::DrawPixel(int x, int y, Color color) {
    if (!ramBackBuffer || x < 0 || x >= width || y < 0 || y >= height) return;
    ramBackBuffer[y * width + x] = 0xFF000000U | ((uint32_t)color.r << 16) | ((uint32_t)color.g << 8) | (uint32_t)color.b;
}

void Scene2D::DrawPixelBlend(int x, int y, Color color, uint8_t alpha) {
    if (!ramBackBuffer || x < 0 || x >= width || y < 0 || y >= height || alpha == 0) return;
    if (alpha == 255) { DrawPixel(x, y, color); return; }
    int idx = y * width + x;
    uint32_t bg = ramBackBuffer[idx];
    uint32_t bgR = (bg >> 16) & 0xFFU;
    uint32_t bgG = (bg >> 8) & 0xFFU;
    uint32_t bgB = bg & 0xFFU;
    uint32_t a = alpha;
    uint32_t inv = 256U - a;
    uint32_t outR = (color.r * a + bgR * inv) >> 8;
    uint32_t outG = (color.g * a + bgG * inv) >> 8;
    uint32_t outB = (color.b * a + bgB * inv) >> 8;
    ramBackBuffer[idx] = 0xFF000000U | (outR << 16) | (outG << 8) | outB;
}

void Scene2D::DrawRectangle(int x, int y, int w, int h, Color color) {
    if (!ramBackBuffer || w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = (x + w > width) ? width : (x + w);
    int y1 = (y + h > height) ? height : (y + h);
    uint32_t px = 0xFF000000U | ((uint32_t)color.r << 16) | ((uint32_t)color.g << 8) | (uint32_t)color.b;
    for (int py = y0; py < y1; py++) {
        uint32_t* row = ramBackBuffer + py * width;
        for (int pxx = x0; pxx < x1; pxx++) row[pxx] = px;
    }
}

void Scene2D::CopyToActiveBuffer(const uint32_t* srcPixels) {
    if (ramBackBuffer && srcPixels) memcpy(ramBackBuffer, srcPixels, (size_t)frameBufferSize);
}

bool Scene2D::InitFont(FT_Face* face, const char* fontPath, int fontSize) {
    if (!face || !fontPath) return false;
    std::string p = translate_app0_path(fontPath);
    FILE* fp = fopen(p.c_str(), "rb");
    if (!fp) {
        fprintf(stderr, "InitFont failed to open %s\n", p.c_str());
        return false;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    HostFontFace* hf = new HostFontFace();
    hf->ttfData.resize((size_t)sz);
    fread(hf->ttfData.data(), 1, (size_t)sz, fp);
    fclose(fp);

    if (!stbtt_InitFont(&hf->info, hf->ttfData.data(), stbtt_GetFontOffsetForIndex(hf->ttfData.data(), 0))) {
        delete hf;
        return false;
    }
    hf->pixelSize = fontSize;
    hf->scale = stbtt_ScaleForMappingEmToPixels(&hf->info, (float)fontSize);
    int asc = 0, desc = 0, gap = 0;
    stbtt_GetFontVMetrics(&hf->info, &asc, &desc, &gap);
    hf->ascentPx = (int)roundf((float)asc * hf->scale);
    hf->lineHeightPx = (int)roundf((float)(asc - desc + gap) * hf->scale);
    *face = hf;
    return true;
}

static uint32_t utf8_decode_next(const char* s, size_t& i) {
    uint8_t c0 = (uint8_t)s[i++];
    if (c0 < 0x80) return c0;
    if ((c0 & 0xE0) == 0xC0 && s[i] != '\0') {
        uint8_t c1 = (uint8_t)s[i++];
        if ((c1 & 0xC0) == 0x80) return ((uint32_t)(c0 & 0x1F) << 6) | (uint32_t)(c1 & 0x3F);
    } else if ((c0 & 0xF0) == 0xE0 && s[i] != '\0' && s[i + 1] != '\0') {
        uint8_t c1 = (uint8_t)s[i++];
        uint8_t c2 = (uint8_t)s[i++];
        if ((c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80) {
            return ((uint32_t)(c0 & 0x0F) << 12) | ((uint32_t)(c1 & 0x3F) << 6) | (uint32_t)(c2 & 0x3F);
        }
    } else if ((c0 & 0xF8) == 0xF0 && s[i] && s[i+1] && s[i+2]) {
        uint8_t c1 = (uint8_t)s[i++];
        uint8_t c2 = (uint8_t)s[i++];
        uint8_t c3 = (uint8_t)s[i++];
        if ((c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80 && (c3 & 0xC0) == 0x80) {
            return ((uint32_t)(c0 & 0x07) << 18) | ((uint32_t)(c1 & 0x3F) << 12) | ((uint32_t)(c2 & 0x3F) << 6) | (uint32_t)(c3 & 0x3F);
        }
    }
    return c0;
}

struct HostGlyph {
    int w, h, xoff, yoff, adv;
    std::vector<uint8_t> bmp;
    bool loaded;
    HostGlyph() : w(0), h(0), xoff(0), yoff(0), adv(0), loaded(false) {}
};
static std::map<FT_Face, std::map<uint32_t, HostGlyph> > s_hglyphs;

static const HostGlyph* get_host_glyph(FT_Face face, uint32_t cp) {
    HostGlyph& g = s_hglyphs[face][cp];
    if (!g.loaded && face) {
        int advW = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&face->info, (int)cp, &advW, &lsb);
        g.adv = (int)roundf((float)advW * face->scale);
        int x0 = 0, y0 = 0;
        uint8_t* b = stbtt_GetCodepointBitmap(&face->info, 0, face->scale, (int)cp, &g.w, &g.h, &x0, &y0);
        g.xoff = x0;
        g.yoff = -y0;
        if (b && g.w > 0 && g.h > 0) {
            g.bmp.assign(b, b + (g.w * g.h));
        }
        if (b) stbtt_FreeBitmap(b, NULL);
        g.loaded = true;
    }
    return &g;
}

int Scene2D::GetTextWidth(const char* txt, FT_Face face) {
    if (!txt || !face) return 0;
    int maxW = 0, lineW = 0;
    size_t i = 0;
    while (txt[i] != '\0') {
        if (txt[i] == '\n') {
            if (lineW > maxW) maxW = lineW;
            lineW = 0;
            i++;
            continue;
        }
        uint32_t cp = utf8_decode_next(txt, i);
        const HostGlyph* g = get_host_glyph(face, cp);
        if (g) lineW += g->adv;
    }
    return (lineW > maxW) ? lineW : maxW;
}

void Scene2D::DrawText(char* txt, FT_Face face, int startX, int startY, Color, Color fgColor) {
    if (!txt || !face) return;
    int xOff = 0, yOff = 0;
    size_t i = 0;
    while (txt[i] != '\0') {
        if (txt[i] == '\n') {
            xOff = 0;
            yOff += face->lineHeightPx > 0 ? face->lineHeightPx : 24;
            i++;
            continue;
        }
        uint32_t cp = utf8_decode_next(txt, i);
        const HostGlyph* g = get_host_glyph(face, cp);
        if (!g) continue;
        if (g->w > 0 && g->h > 0 && !g->bmp.empty()) {
            for (int row = 0; row < g->h; row++) {
                int py = startY + row + yOff - g->yoff;
                if (py < 0 || py >= height) continue;
                for (int col = 0; col < g->w; col++) {
                    uint8_t alpha = g->bmp[row * g->w + col];
                    if (alpha != 0) {
                        DrawPixelBlend(startX + col + xOff + g->xoff, py, fgColor, alpha);
                    }
                }
            }
        }
        xOff += g->adv;
    }
}

void Scene2D::DrawTextContainer(char* txt, FT_Face face, int startX, int startY, int, int, Color bg, Color fg) {
    DrawText(txt, face, startX, startY, bg, fg);
}

const Ds4ActionMeta HidProfile::ACTIONS[ACT_COUNT] = {
    { ACT_CROSS,    "cross",    "Cross",          ORBIS_PAD_BUTTON_CROSS,    "" },
    { ACT_CIRCLE,   "circle",   "Circle",         ORBIS_PAD_BUTTON_CIRCLE,   "" },
    { ACT_SQUARE,   "square",   "Square",         ORBIS_PAD_BUTTON_SQUARE,   "" },
    { ACT_TRIANGLE, "triangle", "Triangle",       ORBIS_PAD_BUTTON_TRIANGLE, "" },
    { ACT_L1,       "l1",       "L1 Bumper",      ORBIS_PAD_BUTTON_L1,       "" },
    { ACT_R1,       "r1",       "R1 Bumper",      ORBIS_PAD_BUTTON_R1,       "" },
    { ACT_L2,       "l2",       "L2 Trigger",     ORBIS_PAD_BUTTON_L2,       "" },
    { ACT_R2,       "r2",       "R2 Trigger",     ORBIS_PAD_BUTTON_R2,       "" },
    { ACT_SHARE,    "create",   "Share / Create", 0x00000001,                "" },
    { ACT_OPTIONS,  "options",  "Options",        ORBIS_PAD_BUTTON_OPTIONS,  "" },
    { ACT_PS,       "ps",       "PS Button",      0x00010000,                "" },
    { ACT_TOUCHPAD, "touchpad", "Touchpad Click", ORBIS_PAD_BUTTON_TOUCH_PAD,"" },
    { ACT_L3,       "l3",       "L3 Click",       ORBIS_PAD_BUTTON_L3,       "" },
    { ACT_R3,       "r3",       "R3 Click",       ORBIS_PAD_BUTTON_R3,       "" }
};
HidProfile::HidProfile() : max_buttons(16) { reset_defaults(16); }
void HidProfile::reset_defaults(int nb) {
    max_buttons = nb;
    for (int i = 0; i < ACT_COUNT; i++) assignments[i] = i + 1;
    current_path = "/data/morylepad/controllers/046D_C219.ini";
}
int HidProfile::get_assigned_button(int idx) const { return (idx >= 0 && idx < ACT_COUNT) ? assignments[idx] : 0; }
void HidProfile::set_assigned_button(int idx, int b) { if (idx >= 0 && idx < ACT_COUNT) assignments[idx] = b; }
void HidProfile::cycle_button(int, int) {}
bool HidProfile::load(uint16_t, uint16_t, int nb) { reset_defaults(nb); return true; }
bool HidProfile::save(uint16_t, uint16_t, const std::string&) { return true; }
bool HidProfile::read_status(HidStatus&) { return true; }
UpdaterState PkgUpdater::get_state() const { return UPDATER_UP_TO_DATE; }

static void host_hsv_to_rgb(int hueDeg, int satPct, int& outR, int& outG, int& outB) {
    float h = (float)((hueDeg % 360 + 360) % 360) / 60.0f;
    float s = (float)(satPct < 0 ? 0 : (satPct > 100 ? 100 : satPct)) / 100.0f;
    float v = 1.0f;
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
    outR = (int)roundf(r * 255.0f);
    outG = (int)roundf(g * 255.0f);
    outB = (int)roundf(b * 255.0f);
}

static void save_png_out(Scene2D* scene, const char* path) {
    const uint32_t* fb = scene->GetBackBuffer();
    std::vector<uint8_t> rgba(1920 * 1080 * 4);
    for (int i = 0; i < 1920 * 1080; i++) {
        uint32_t p = fb[i];
        rgba[i * 4 + 0] = (uint8_t)((p >> 16) & 0xFF);
        rgba[i * 4 + 1] = (uint8_t)((p >> 8) & 0xFF);
        rgba[i * 4 + 2] = (uint8_t)(p & 0xFF);
        rgba[i * 4 + 3] = 255;
    }
    stbi_write_png(path, 1920, 1080, 4, rgba.data(), 1920 * 4);
}

static void init_preview_base(AppConfig& cfg, HidStatus& status, TesterState& tester, OrbisPadData& pad, bool withDemo) {
    cfg.set_defaults();
    cfg.ds_lightbar_mode = 1;
    cfg.ds_per_controller_color = 0;
    cfg.ds_lightbar_brightness = 80;
    cfg.ds_custom_r = 0;
    cfg.ds_custom_g = 64;
    cfg.ds_custom_b = 237;

    memset(&pad, 0, sizeof(pad));
    pad.connected = 0;
    pad.leftStick.x = 128; pad.leftStick.y = 128;
    pad.rightStick.x = 128; pad.rightStick.y = 128;

    status = HidStatus();
    status.connected = false;
    status.type = "none";
    status.name = "None";
    status.user_name = "None";
    status.fw_bcd = "Live Host";
    status.ps4_count = 0;
    status.ps5_count = 0;
    status.xbox_count = 0;
    status.buzz_count = 0;
    status.switch_count = 0;
    status.ps3_count = 0;
    status.hid_count = 0;
    status.devices.clear();

    tester = TesterState();
    tester.selectedSlot = 0;
    tester.calib.completed = true;
    tester.calib.maxNoise = 8;
    tester.calib.suggestedIndex = 3;

    if (withDemo) {
        pad.connected = 1;
        pad.analogButtons.l2 = 64;
        status.connected = true;
        status.type = "dualsense_bt";
        status.vid = 0x054C;
        status.pid = 0x0CE6;
        status.name = "DualSense Wireless";
        status.player_slot = 1;
        status.user_name = "Player 1";
        status.battery_pct = 85;
        status.extended_mode = true;
        status.fw_bcd = "0x1250";
        status.cap_rc = 0; status.cap_stage = 1; status.cap_cands = 3; status.cap_mac_hits = 1;
        status.ctx_off = "0x2612750";
        status.ps4_count = 1; status.ps5_count = 3; status.xbox_count = 1; status.buzz_count = 4; status.switch_count = 1;

        DualSenseDeviceInfo d1; d1.player_slot = 1; d1.kind = "dualsense_bt"; d1.name = "DualSense Wireless"; d1.conn = "Bluetooth"; d1.user_name = "Player 1"; d1.user_confirmed = true; d1.mac = "02000000A001"; d1.battery_pct = 85; d1.extended_mode = true;
        DualSenseDeviceInfo d2; d2.player_slot = 2; d2.kind = "dualsense_bt"; d2.name = "DualSense Wireless"; d2.conn = "Bluetooth"; d2.user_name = "Guest"; d2.user_confirmed = true; d2.mac = "02000000A002"; d2.battery_pct = 55; d2.battery_charging = true; d2.extended_mode = true;
        DualSenseDeviceInfo d3; d3.player_slot = 3; d3.kind = "ds4"; d3.name = "DualShock 4"; d3.conn = "Bluetooth"; d3.user_name = "Co-Pilot"; d3.user_confirmed = true; d3.is_copilot = true; d3.mac = "02000000A003"; d3.battery_pct = 92; d3.extended_mode = true;
        DualSenseDeviceInfo d4; d4.player_slot = 4; d4.kind = "xboxone"; d4.name = "Xbox Wireless Controller"; d4.conn = "USB"; d4.user_name = "Player 4"; d4.user_confirmed = true; d4.mac = ""; d4.battery_pct = -1; d4.extended_mode = true;
        DualSenseDeviceInfo d5; d5.player_slot = 2; d5.kind = "buzz"; d5.name = "Sony Buzz! Buzzer 1"; d5.conn = "USB Hub"; d5.user_name = "Player 5"; d5.user_confirmed = true; d5.mac = ""; d5.battery_pct = -1; d5.extended_mode = true;
        DualSenseDeviceInfo d6; d6.player_slot = 3; d6.kind = "switch_pro"; d6.name = "Nintendo Switch Pro"; d6.conn = "USB"; d6.user_name = "Player 6"; d6.user_confirmed = true; d6.mac = ""; d6.battery_pct = -1; d6.extended_mode = true;
        status.devices.push_back(d1);
        status.devices.push_back(d2);
        status.devices.push_back(d3);
        status.devices.push_back(d4);
        status.devices.push_back(d5);
        status.devices.push_back(d6);
        tester.slotConnected[0] = true;
        tester.slotConnected[1] = true;
    }
}

static DualSenseDeviceInfo parse_dev_arg(const std::string& s) {
    DualSenseDeviceInfo d;
    std::vector<std::string> parts;
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t sep = s.find('~', pos);
        if (sep == std::string::npos) {
            parts.push_back(s.substr(pos));
            break;
        }
        parts.push_back(s.substr(pos, sep - pos));
        pos = sep + 1;
    }
    if (parts.size() > 0 && !parts[0].empty()) d.player_slot = atoi(parts[0].c_str());
    d.slot = d.player_slot;
    if (parts.size() > 1 && !parts[1].empty()) d.kind = parts[1];
    if (parts.size() > 2 && !parts[2].empty()) d.name = parts[2];
    if (parts.size() > 3 && !parts[3].empty()) d.conn = parts[3];
    if (parts.size() > 4 && !parts[4].empty()) d.user_name = parts[4];
    if (parts.size() > 5 && !parts[5].empty()) d.battery_pct = atoi(parts[5].c_str());
    if (parts.size() > 6 && !parts[6].empty()) d.battery_charging = (atoi(parts[6].c_str()) != 0);
    if (parts.size() > 7 && !parts[7].empty()) d.user_confirmed = (atoi(parts[7].c_str()) != 0);
    if (parts.size() > 8 && !parts[8].empty()) d.is_copilot = (atoi(parts[8].c_str()) != 0);
    if (parts.size() > 9 && !parts[9].empty()) d.extended_mode = (atoi(parts[9].c_str()) != 0);
    if (parts.size() > 10 && !parts[10].empty()) d.mac = parts[10];
    return d;
}

int main(int argc, char** argv) {
    Scene2D* scene = new Scene2D(1920, 1080, 4);
    UI* ui = new UI();
    if (!ui->init(scene)) {
        fprintf(stderr, "UI init failed!\n");
        return 1;
    }

    AppConfig cfg;
    HidStatus status;
    TesterState tester;
    OrbisPadData pad;
    HidProfile prof;
    init_preview_base(cfg, status, tester, pad, argc < 2 || strcmp(argv[1], "--render") != 0);

    if (argc >= 2 && strcmp(argv[1], "--render") == 0 && argc >= 3) {
        const char* outPng = argv[2];
        int tab = TAB_CONTROLLERS;
        int card = 0, dsCard = 0, colorCard = 0, remapRow = 0;
        int ctrlRow = 0, editorSec = 0;
        bool editorOpen = false;
        bool hasHid = false, remapTest = false, wizard = false, updaterAvail = false;
        int toastFrames = 0;
        std::string toastStr;
        int hue = -1, sat = 100;
        int updatePhase = -1, updatePct = 0, updateFrame = 0;

        for (int i = 3; i < argc; i++) {
            std::string kv(argv[i]);
            size_t eq = kv.find('=');
            if (eq == std::string::npos) continue;
            std::string k = kv.substr(0, eq);
            std::string v = kv.substr(eq + 1);
            int iv = atoi(v.c_str());

            if (k == "demo" && iv != 0) {
                init_preview_base(cfg, status, tester, pad, true);
            } else if (k == "dev") {
                DualSenseDeviceInfo dev = parse_dev_arg(v);
                status.devices.push_back(dev);
                status.connected = true;
                if (status.devices.size() == 1) {
                    status.type = dev.kind;
                    status.name = dev.name;
                    status.player_slot = dev.player_slot;
                    status.user_name = dev.user_name;
                    status.battery_pct = dev.battery_pct >= 0 ? dev.battery_pct : 0;
                    status.battery_charging = dev.battery_charging;
                    status.extended_mode = dev.extended_mode;
                }
                // An unpressed Buzz! handset owns no device, so it lights no slot on a real PS4.
                if (dev.player_slot >= 1 && dev.player_slot <= 4 && !(dev.kind == "buzz" && !dev.user_confirmed))
                    tester.slotConnected[dev.player_slot - 1] = true;
                pad.connected = 1;
            }
            else if (k == "tab") tab = iv;
            else if (k == "update") updatePhase = iv;          // startup update screen: 0/1/2
            else if (k == "update_pct") updatePct = iv;
            else if (k == "update_frame") updateFrame = iv;
            else if (k == "wizard") wizard = (iv != 0);
            else if (k == "ctrl_row") ctrlRow = iv;
            else if (k == "editor") editorOpen = (iv != 0);
            else if (k == "editor_sec") editorSec = iv;
            else if (k == "card") card = iv;
            else if (k == "ds_card") dsCard = iv;
            else if (k == "color_card") colorCard = iv;
            else if (k == "remap_row") remapRow = iv;
            else if (k == "remap_test") remapTest = (iv != 0);
            else if (k == "mode") cfg.ds_lightbar_mode = iv;
            else if (k == "sec") cfg.ds_secondary_color = iv;
            else if (k == "per_ctrl") cfg.ds_per_controller_color = iv ? 1 : 0;
            else if (k == "preset") {
                if (iv >= 0 && iv < (int)ConfigManager::DS_COLOR_OPTIONS.size()) {
                    cfg.ds_lightbar_color = iv;
                    cfg.ds_custom_r = ConfigManager::DS_PRESET_RGB[iv][0];
                    cfg.ds_custom_g = ConfigManager::DS_PRESET_RGB[iv][1];
                    cfg.ds_custom_b = ConfigManager::DS_PRESET_RGB[iv][2];
                }
            }
            else if (k == "hue") hue = iv;
            else if (k == "sat") sat = iv;
            else if (k == "r") cfg.ds_custom_r = iv;
            else if (k == "g") cfg.ds_custom_g = iv;
            else if (k == "b") cfg.ds_custom_b = iv;
            else if (k == "bri") cfg.ds_lightbar_brightness = iv;
            else if (k == "spd") cfg.ds_fx_speed = iv;
            else if (k == "edge") cfg.ds_edge_slot = iv ? 1 : 0;
            else if (k == "bt_mode") cfg.ds_bt_mode = iv;
            else if (k == "usb_mode") cfg.ds_usb_mode = iv;
            else if (k == "trig") cfg.ds_trigger_mode = iv;
            else if (k == "trig_tgt") cfg.ds_trigger_target = iv;
            else if (k == "pleds") cfg.ds_player_leds = iv;
            else if (k == "mute") cfg.ds_mute_action = iv;
            else if (k == "spk") cfg.ds_speaker_volume = iv;
            else if (k == "dz") cfg.deadzone_index = iv;
            else if (k == "tr") cfg.trigger_index = iv;
            else if (k == "swap") cfg.swap_index = iv;
            else if (k == "rumble") cfg.rumble_index = iv;
            else if (k == "sw_layout") cfg.switch_index = iv;
            else if (k == "notif") cfg.notifications_index = iv;
            else if (k == "back") cfg.back_button_index = iv;
            else if (k == "combo") cfg.combo_modifier_index = iv;
            else if (k == "qmb") cfg.quick_menu_battery_index = iv;
            else if (k == "overflow") cfg.overflow_mode = iv;
            else if (k == "ps4") status.ps4_count = iv;
            else if (k == "ps5") status.ps5_count = iv;
            else if (k == "xbox") status.xbox_count = iv;
            else if (k == "buzz") status.buzz_count = iv;
            else if (k == "sw") status.switch_count = iv;
            else if (k == "ps3") status.ps3_count = iv;
            else if (k == "hid") { status.hid_count = iv; hasHid = (iv > 0); }
            else if (k == "ext") {
                status.extended_mode = (iv != 0);
                if (!status.devices.empty()) status.devices[0].extended_mode = status.extended_mode;
            }
            else if (k == "batt") {
                status.battery_pct = iv;
                if (!status.devices.empty()) status.devices[0].battery_pct = iv;
            }
            else if (k == "chg") {
                status.battery_charging = (iv != 0);
                if (!status.devices.empty()) status.devices[0].battery_charging = status.battery_charging;
            }
            else if (k == "pending") {
                if (!status.devices.empty()) {
                    status.devices[0].user_confirmed = (iv == 0);
                    status.devices[0].user_name = (iv != 0) ? "Selecting Profile..." : "Player 1";
                }
            }
            else if (k == "test_mode") tester.testMode = (iv != 0);
            else if (k == "buzz_view") tester.buzzViewMode = (iv != 0);
            else if (k == "buzz_mask_0" || k == "buzz_mask_1" || k == "buzz_mask_2" || k == "buzz_mask_3") {
                int bi = k.back() - '0';
                if (status.buzz_devices.size() <= (size_t)bi) status.buzz_devices.resize(bi + 1);
                status.buzz_devices[bi].mask = (uint8_t)iv;
                status.buzz_devices[bi].player_slot = bi + 1;
                status.buzz_devices[bi].user_confirmed = true;
                char un[32];
                snprintf(un, sizeof(un), "Player %d", bi + 1);
                status.buzz_devices[bi].user_name = un;
                if (status.buzz_count < 4) status.buzz_count = 4;
            }
            else if (k == "rumble_phase") tester.rumblePhase = iv;
            else if (k == "toast" && !v.empty()) { toastStr = v; toastFrames = 120; }
            else if (k == "type") {
                status.type = v;
                if (v == "xboxone") { status.name = "Xbox One Wireless"; status.vid = 0x045E; status.pid = 0x02EA; }
                else if (v == "switch_pro") { status.name = "Nintendo Switch Pro"; status.vid = 0x057E; status.pid = 0x2009; }
                else if (v == "buzz") { status.name = "Sony Buzz! Wireless Hub"; status.vid = 0x054C; status.pid = 0x1000; }
                else if (v == "generic_hid") { status.name = "Logitech F710"; status.vid = 0x046D; status.pid = 0xC219; status.hid_count = 1; hasHid = true; }
                else { status.name = "DualSense Wireless"; status.vid = 0x054C; status.pid = 0x0CE6; }
            }
            else if (k == "lx") pad.leftStick.x = (uint8_t)iv;
            else if (k == "ly") pad.leftStick.y = (uint8_t)iv;
            else if (k == "rx") pad.rightStick.x = (uint8_t)iv;
            else if (k == "ry") pad.rightStick.y = (uint8_t)iv;
            else if (k == "l2") pad.analogButtons.l2 = (uint8_t)iv;
            else if (k == "r2") pad.analogButtons.r2 = (uint8_t)iv;
        }

        if (hue >= 0) {
            host_hsv_to_rgb(hue, sat, cfg.ds_custom_r, cfg.ds_custom_g, cfg.ds_custom_b);
        }

        if (updatePhase >= 0) {
            uint64_t total = 10682368ULL;
            ui->render_update_screen(scene, updatePhase, updatePct, total * updatePct / 100, total, "v1.4.2", updateFrame);
        } else if (wizard) {
            InstallResult res;
            res.isUpdate = true;
            res.payloadCopied = true;
            res.configCreated = true;
            res.autobootConfigured = true;
            ui->render_wizard(scene, res, 0);
        } else {
            if (tab == TAB_REMAP_HID) hasHid = true;
            ui->render(scene, cfg, tab, card, toastFrames, pad, tester,
                       toastFrames > 0 ? toastStr.c_str() : NULL,
                       hasHid, &status, &prof, remapRow, remapTest, NULL,
                       updaterAvail, dsCard, colorCard,
                       ctrlRow, editorOpen, editorSec);
        }
        save_png_out(scene, outPng);
        delete ui;
        delete scene;
        return 0;
    }

    const char* outDir = (argc >= 2) ? argv[1] : ".";
    char outPath[512];
    ui->render(scene, cfg, TAB_CONTROLLERS, 0, 0, pad, tester, NULL, false, &status, &prof, 0, false, NULL, true, 0, 0, 0, false, 0);
    snprintf(outPath, sizeof(outPath), "%s/controllers.png", outDir);
    save_png_out(scene, outPath);

    ui->render(scene, cfg, TAB_CONTROLLERS, 0, 120, pad, tester, "Settings saved & applied live!", false, &status, &prof, 0, false, NULL, true, 0, 0, 0, true, 0);
    snprintf(outPath, sizeof(outPath), "%s/controller_editor.png", outDir);
    save_png_out(scene, outPath);

    ui->render(scene, cfg, TAB_COLOR_STUDIO, 0, 120, pad, tester, "Color Studio saved & applied live!", false, &status, &prof, 0, false, NULL, true, 0, 0);
    snprintf(outPath, sizeof(outPath), "%s/color_studio.png", outDir);
    save_png_out(scene, outPath);

    ui->render(scene, cfg, TAB_DUALSENSE, 0, 0, pad, tester, NULL, false, &status, &prof, 0, false, NULL, true, 1, 0);
    snprintf(outPath, sizeof(outPath), "%s/dualsense_pro.png", outDir);
    save_png_out(scene, outPath);

    ui->render(scene, cfg, TAB_SETTINGS, 8, 0, pad, tester, NULL, false, &status, &prof, 0, false, NULL, true, 0, 0);
    snprintf(outPath, sizeof(outPath), "%s/settings.png", outDir);
    save_png_out(scene, outPath);

    ui->render(scene, cfg, TAB_TESTER, 0, 0, pad, tester, NULL, false, &status, &prof, 0, false, NULL, true, 0, 0);
    snprintf(outPath, sizeof(outPath), "%s/tester.png", outDir);
    save_png_out(scene, outPath);

    HidStatus hidSt = status;
    hidSt.connected = true;
    hidSt.type = "generic_hid";
    hidSt.vid = 0x046D; hidSt.pid = 0xC219;
    hidSt.name = "Logitech F710";
    hidSt.hid_count = 1;
    ui->render(scene, cfg, TAB_REMAP_HID, 0, 0, pad, tester, NULL, true, &hidSt, &prof, 2, false, NULL, false, 0, 0);
    snprintf(outPath, sizeof(outPath), "%s/remap_hid.png", outDir);
    save_png_out(scene, outPath);

    ui->render(scene, cfg, TAB_INFO, 0, 0, pad, tester, NULL, false, &status, &prof, 0, false, NULL, true, 0, 0);
    snprintf(outPath, sizeof(outPath), "%s/system_info.png", outDir);
    save_png_out(scene, outPath);

    InstallResult res;
    res.isUpdate = true;
    res.payloadCopied = true;
    res.configCreated = true;
    res.autobootConfigured = true;
    ui->render_wizard(scene, res, 0);
    snprintf(outPath, sizeof(outPath), "%s/wizard.png", outDir);
    save_png_out(scene, outPath);

    delete ui;
    delete scene;
    return 0;
}
