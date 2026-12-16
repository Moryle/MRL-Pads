/*
 * MorylePad DualSense Bluetooth Driver Subsystem
 *
 * Implements native wireless DualSense support via /dev/bt kernel allowlist patching,
 * 78-byte extended HID report 0x31 decoding, 3D gyro quaternion orientation,
 * touchpad coordinate remapping (1920x1080 -> 1920x942), Color Studio RGB / FX,
 * per-controller distinct player colors, and Bluetooth force feedback.
 */

#include "bt_driver.h"
#include "usb_driver.h"
#include "translator.h"
#include "daemon_syscalls.h"
#include "vpad.h"
#include "log.h"
#include "config.h"
#include <string.h>
#include <stdio.h>

// Sony DualSense Identifiers
#define SONY_VID                 0x054C
#define SONY_DUALSENSE_PID       0x0CE6
#define SONY_DUALSENSE_EDGE_PID  0x0DF2

// Syscall Numbers for FreeBSD / Orbis OS
#define SYS_READ      3
#define SYS_WRITE     4
#define SYS_OPEN      5
#define SYS_CLOSE     6
#define SYS_KEXEC     11
#define SYS_IOCTL     54
#define SYS_KQUEUE    362
#define SYS_KEVENT    363

static volatile bool s_bt_running = false;
static int s_bt_fd = -1;
static int s_bt_queue = -1;
static bool s_bt_registered = false;
static int s_bt_reg_count = 0;
static int s_bt_edge_reg_count = 0;
static bool s_bt_supported = false;
static uint32_t s_current_fw_bcd = 0x1250;
static uint32_t s_discovered_lock = 0;
static uint32_t s_discovered_unlock = 0;
static uint32_t s_discovered_text_anchor = 0;
static uint32_t s_discovered_ctx_off = 0;
static int      s_last_cap_rc = -1;
static uint32_t s_last_cap_stage = 0;
static uint32_t s_last_cap_cands = 0;
static uint32_t s_last_cap_mac_hits = 0;
static uint64_t s_last_reg_retry_us = 0;

// DualSense IMU Calibration & 3D Motion Orientation State
typedef struct {
    float gyro_scale[3];
    float accel_scale[3];
    float accel_bias[3];
} DualSenseCalibration;

#define BT_DISCONNECT_TIMEOUT_US 4500000ULL

typedef struct {
    uint64_t address;               // Bluetooth MAC address (0 = free entry)
    int      vpad_slot;             // virtual pad slot index (0..11, or -1)
    bool     connected;             // reports currently arriving
    bool     extended_mode;         // true once 78-byte 0x31 reports are active
    uint64_t last_input_time;       // timestamp of last changed/active report
    uint64_t last_keepalive_seen_us;// timestamp of last positive ioctl read (for idle 0x01 mode)
    uint64_t away_since;            // legacy field kept zero (no ghost hold on disconnect)
    uint64_t last_output_time;      // timestamp of last sent output report (rumble / keep-alive)
    uint8_t  last_large;            // cached strong motor intensity
    uint8_t  last_small;            // cached weak motor intensity
    uint8_t  last_l2;               // live L2 trigger pull (0..255)
    uint8_t  last_r2;               // live R2 trigger pull (0..255)
    uint8_t  last_sent_l2;          // trigger pull at last output report
    uint8_t  last_sent_r2;          // trigger pull at last output report
    uint8_t  last_color[3];         // cached game lightbar color from GetRemoteSetting
    uint32_t reports_seen;
    uint32_t decode_drops;
    uint8_t  last_drop_len;
    uint8_t  last_drop_id;
    uint8_t  rumble_seq;      // sequence tag for output reports
    uint8_t  battery_pct;
    uint8_t  battery_status;
    uint32_t low_battery_samples;
    bool     low_battery_notified;
    bool     share_combo_active;
    bool     share_was_down;
    bool     share_hold_forwarded;
    uint64_t share_down_since_us;
    uint64_t share_tap_until_us;
    float    orientation[4];  // x, y, z, w
    uint64_t last_motion_time;
    DualSenseCalibration calibration;
    bool     calibration_valid;
    bool     calibration_requested;
    uint64_t last_calibration_attempt;
    OrbisPadData last_pad_data;
    uint8_t  last_raw_report[80];
    long     last_raw_len;
    bool     initialized_output;
    bool     capacity_patched;
    bool     capacity_unsupported;
    uint32_t capacity_attempts;
    uint64_t last_capacity_attempt;
    uint32_t original_capacity;
    uint32_t output_errors;
    bool     output_unsupported;
    int      last_logged_battery_pct;
    uint8_t  last_logged_battery_status;
    uint64_t last_status_write_us;
    uint8_t  last_ev_type;
    long     last_ioctl_rc;
    uint64_t ps_down_since_us;
    bool     ps_quickmenu_notified;
    uint64_t last_qm_notify_us;
    bool     copilot_combo_latched;
} BtDevice;

static BtDevice s_devices[BT_MAX_DEVICES];

static void bt_send_rumble_dev(BtDevice* dev, uint8_t large, uint8_t small, const uint8_t color[3]);
static int apply_controller_capacity(BtDevice* dev, int restore);

static void bt_device_init_entry(BtDevice *dev) {
    if (!dev) return;
    memset(dev, 0, sizeof(*dev));
    dev->vpad_slot = -1;
    dev->battery_pct = 0;
    dev->last_logged_battery_pct = -1;
    dev->orientation[3] = 1.0f;
    dev->last_color[0] = 0;
    dev->last_color[1] = 0;
    dev->last_color[2] = 0; // Distinct per-player palette fills color until PS4 sets one
    dev->last_pad_data.leftStick.x = 128;
    dev->last_pad_data.leftStick.y = 128;
    dev->last_pad_data.rightStick.x = 128;
    dev->last_pad_data.rightStick.y = 128;
    dev->last_pad_data.quat.w = 1.0f;
    // In Sony ScePadData: offset 0x20 ('vel') = acceleration, offset 0x2C ('acell') = angularVelocity
    dev->last_pad_data.vel.x = 0.0f;
    dev->last_pad_data.vel.y = 0.0f;
    dev->last_pad_data.vel.z = 1.0f;
    dev->last_pad_data.acell.x = 0.0f;
    dev->last_pad_data.acell.y = 0.0f;
    dev->last_pad_data.acell.z = 0.0f;
    dev->last_pad_data.connected = 1;
    for (int a = 0; a < 3; ++a) {
        dev->calibration.gyro_scale[a] = (2000.0f * 0.01745329252f) / 32768.0f;
        dev->calibration.accel_scale[a] = 1.0f / 8192.0f;
        dev->calibration.accel_bias[a] = 0.0f;
    }
}

static void bt_devices_reset(void) {
    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        bt_device_init_entry(&s_devices[i]);
    }
}

static void bt_dev_release(BtDevice *dev) {
    if (!dev) return;
    bool was_connected = dev->connected;
    if (dev->capacity_patched && dev->original_capacity != 0) {
        apply_controller_capacity(dev, 1);
    }
    if (dev->vpad_slot >= 0) {
        vpad_slot_close(dev->vpad_slot);
    }
    bt_device_init_entry(dev);
    if (was_connected) {
        int conn = 0;
        for (int i = 0; i < BT_MAX_DEVICES; ++i) {
            if (s_devices[i].connected) conn++;
        }
        if (s_bt_reg_count > conn) s_bt_reg_count = conn;
    }
}

static BtDevice* bt_dev_find(uint64_t address) {
    if (!address) return NULL;
    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        if (s_devices[i].address == address) return &s_devices[i];
    }
    return NULL;
}

static BtDevice* bt_dev_acquire(uint64_t address) {
    BtDevice *dev = bt_dev_find(address);
    if (dev) return dev;
    if (!address) return NULL;

    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        if (s_devices[i].address == 0) {
            bt_device_init_entry(&s_devices[i]);
            s_devices[i].address = address;
            s_devices[i].last_input_time = daemon_sys_time_us();
            s_devices[i].last_keepalive_seen_us = s_devices[i].last_input_time;
            daemon_log(LOG_LEVEL_INFO, "DualSense BT: new device 0x%llX (entry %d)",
                       (unsigned long long)address, i);
            return &s_devices[i];
        }
    }

    BtDevice *oldest = NULL;
    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        if (s_devices[i].away_since != 0) {
            if (!oldest || s_devices[i].away_since < oldest->away_since) {
                oldest = &s_devices[i];
            }
        }
    }
    if (oldest) {
        daemon_log(LOG_LEVEL_INFO,
                   "DualSense BT: all %d entries in use; reclaiming 0x%llX (Slot %d), away longest, for 0x%llX",
                   BT_MAX_DEVICES, (unsigned long long)oldest->address, oldest->vpad_slot,
                   (unsigned long long)address);
        bt_dev_release(oldest);
        return bt_dev_acquire(address);
    }

    daemon_log(LOG_LEVEL_WARN,
               "DualSense BT: all %d device entries in use and connected, ignoring address 0x%llX",
               BT_MAX_DEVICES, (unsigned long long)address);
    return NULL;
}

static long bt_register_pair_ex(uint16_t vid, uint16_t pid, const char *what, bool verbose) {
    struct {
        uint16_t vendor;
        uint16_t product;
    } device = { vid, pid };
    long rc = daemon_syscall(SYS_IOCTL, s_bt_fd, 0x8004622BUL, (long)&device);
    if (verbose || rc == 0) {
        daemon_log(LOG_LEVEL_INFO, "register %s (%04X:%04X) = %ld", what, vid, pid, rc);
    }
    return rc;
}

static long bt_unregister_pair(uint16_t vid, uint16_t pid) {
    struct {
        uint16_t vendor;
        uint16_t product;
    } device = { vid, pid };
    long rc = daemon_syscall(SYS_IOCTL, s_bt_fd, 0x8004622CUL, (long)&device);
    daemon_log(LOG_LEVEL_INFO, "unregister (%04X:%04X) = %ld", vid, pid, rc);
    return rc;
}

// Register DualSense BT filter slots (1 active BT device per 0x8004622B registration).
// Handles ENOENT when controllers are not yet powered on at boot by retrying cleanly later.
static void bt_ensure_registrations(bool verbose) {
    if (s_bt_fd < 0) return;

    int edge_target = g_daemon_config.dualsense_edge_slot ? 2 : 0;
    int std_target = BT_MAX_DEVICES - edge_target;
    while (s_bt_reg_count < std_target) {
        if (bt_register_pair_ex(SONY_VID, SONY_DUALSENSE_PID, "dualsense", verbose) == 0) {
            s_bt_reg_count++;
            s_bt_registered = true;
        } else {
            break;
        }
    }

    while (s_bt_edge_reg_count < edge_target) {
        if (bt_register_pair_ex(SONY_VID, SONY_DUALSENSE_EDGE_PID, "dualsense_edge", verbose) == 0) {
            s_bt_edge_reg_count++;
            s_bt_registered = true;
        } else {
            break;
        }
    }

    // Only fill leftover standard slots up to (BT_MAX_DEVICES - s_bt_edge_reg_count) so Edge slots are preserved.
    int max_std = BT_MAX_DEVICES - s_bt_edge_reg_count;
    while (s_bt_reg_count < max_std) {
        if (bt_register_pair_ex(SONY_VID, SONY_DUALSENSE_PID, "dualsense", false) == 0) {
            s_bt_reg_count++;
            s_bt_registered = true;
        } else {
            break;
        }
    }
}

// -------------------------------------------------------------
// CRC32 Calculation for DualSense Bluetooth Reports
// -------------------------------------------------------------

static inline uint32_t bt_crc_byte(uint32_t crc, uint8_t value) {
    crc ^= value;
    for (unsigned i = 0; i < 8; ++i) {
        crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
    }
    return crc;
}

static uint32_t bt_calc_crc32(uint8_t prefix, const uint8_t* data, size_t len) {
    uint32_t crc = bt_crc_byte(0xFFFFFFFFU, prefix);
    for (size_t i = 0; i < len; ++i) {
        crc = bt_crc_byte(crc, data[i]);
    }
    return ~crc;
}

// -------------------------------------------------------------
// Kernel Allowlist Patching (Multi-Firmware Hybrid: Verified Table + Safe AOB SigScan)
// -------------------------------------------------------------

struct PatchRequest {
    int restore;
    uint32_t fw_version;             // BCD (e.g. 0x1250, 0x1100, 0x0900, 0x1352)
    int is_dynamic;                  // Output: 0 for static table, 1 for dynamic resolution
    int detail_code;                 // Output: internal diagnostic code
    uint32_t pair_count;             // Output: number of pairs patched (5 or 6)
    uint32_t n_vid_found;
    uint32_t n_pid_found;
    uint32_t discovered_vids[8];
    uint32_t discovered_pids[8];
    uint32_t discovered_offsets[12]; // Output: Discovered offsets for future static tables (up to 6 pairs)
    uint32_t discovered_lock;        // Output: Discovered lock offset
    uint32_t discovered_unlock;      // Output: Discovered unlock offset
};

struct PatchArgs {
    void* function;
    struct PatchRequest* request;
};

// -------------------------------------------------------------
// Dynamic AOB Scanner Cache
// -------------------------------------------------------------
static uint32_t s_dyn_offsets[12];
static uint32_t s_dyn_offsets_count = 0;
static bool     s_dyn_offsets_valid = false;

// Helper: Check if p points to a CMP immediate operand
static inline bool aob_is_cmp_imm(const uint8_t* p) {
    uint8_t b1 = p[-1];
    uint8_t b2 = p[-2];
    uint8_t b3 = p[-3];
    // 3D id (CMP eax, id)
    if (b1 == 0x3D) return true;
    // 81 /7 id (CMP r/m32, id) -> ModR/M byte has reg field == 7 ((b >> 3) & 7 == 7)
    if (b2 == 0x81 && ((b1 >> 3) & 7) == 7) return true;
    if (b3 == 0x81 && ((b2 >> 3) & 7) == 7) return true;
    return false;
}

#define AOB_SAFE_SCAN_START 0x004E0000UL
#define AOB_SAFE_SCAN_END   0x00660000UL

static int aob_scan_cluster(uint64_t base, uint32_t vid_val, uint32_t pid_val, bool require_strict_deltas,
                            uint32_t out_offsets[12], uint32_t* out_count, struct PatchRequest* req) {
    uint32_t raw_vids[16];
    uint32_t vids[8];
    uint32_t pids[16];
    int n_raw_vid = 0, n_vid = 0, n_pid = 0;

    for (uint64_t a = base + AOB_SAFE_SCAN_START; a + 4 <= base + AOB_SAFE_SCAN_END; ++a) {
        if (*(const volatile uint32_t*)a == vid_val) {
            if (aob_is_cmp_imm((const uint8_t*)a)) {
                if (n_raw_vid < 16) raw_vids[n_raw_vid++] = (uint32_t)(a - base);
            }
        }
    }

    int cluster_start = -1;
    for (int s = 0; s + 4 < n_raw_vid; ++s) {
        uint32_t span = raw_vids[s + 4] - raw_vids[s];
        uint32_t d01  = raw_vids[s + 1] - raw_vids[s];
        if (span <= 0x8000UL && d01 >= 0x400UL && d01 <= 0x1000UL) {
            cluster_start = s;
            break;
        }
    }

    if (cluster_start >= 0) {
        for (int i = 0; i < 5; ++i) {
            vids[i] = raw_vids[cluster_start + i];
        }
        n_vid = 5;
    } else if (!require_strict_deltas) {
        for (int i = 0; i < n_raw_vid && i < 8; ++i) {
            vids[i] = raw_vids[i];
        }
        n_vid = (n_raw_vid < 8) ? n_raw_vid : 8;
    } else {
        return 0x310;
    }

    if (req && (!require_strict_deltas || req->n_vid_found == 0)) {
        req->n_vid_found = n_vid;
        for (int i = 0; i < n_vid && i < 8; ++i) req->discovered_vids[i] = vids[i];
    }

    if (n_vid < 5 || n_vid > 6) {
        return 0x310 + n_vid;
    }

    uint64_t pid_win_start = (base + vids[0] > 0x800) ? (base + vids[0] - 0x800) : (base + vids[0]);
    uint64_t pid_win_end   = base + vids[n_vid - 1] + 0x8000;
    if (pid_win_end > base + AOB_SAFE_SCAN_END) pid_win_end = base + AOB_SAFE_SCAN_END;

    for (uint64_t a = pid_win_start; a + 4 <= pid_win_end; ++a) {
        if (*(const volatile uint32_t*)a == pid_val) {
            if (aob_is_cmp_imm((const uint8_t*)a)) {
                if (n_pid < 16) pids[n_pid++] = (uint32_t)(a - base);
            }
        }
    }

    if (req && (!require_strict_deltas || req->n_pid_found == 0)) {
        req->n_pid_found = (uint32_t)(n_pid < 8 ? n_pid : 8);
        for (int i = 0; i < n_pid && i < 8; ++i) req->discovered_pids[i] = pids[i];
    }

    if (n_pid < 5) {
        return 0x320 + n_pid;
    }

    static const uint32_t s_arch_deltas[5] = { 0x30, 0x33, 0xBF2, 0x4E1, 0x4F3 };
    bool pid_used[16] = {false};
    uint32_t pairs = 0;

    for (int i = 0; i < n_vid && pairs < 5; ++i) {
        uint32_t v = vids[i];
        int best_idx = -1;

        if (i < 5) {
            uint32_t target = v + s_arch_deltas[i];
            for (int j = 0; j < n_pid; ++j) {
                if (pid_used[j]) continue;
                uint32_t p = pids[j];
                uint32_t diff = (p > target) ? (p - target) : (target - p);
                if (diff <= 16) {
                    best_idx = j;
                    break;
                }
            }
        }

        if (!require_strict_deltas && best_idx < 0) {
            uint32_t best_dist = 0xFFFFFFFFU;
            for (int j = 0; j < n_pid; ++j) {
                if (pid_used[j]) continue;
                uint32_t p = pids[j];
                if (p > v && (p - v) < 4096) {
                    uint32_t dist = p - v;
                    if (dist < best_dist) {
                        best_dist = dist;
                        best_idx = j;
                    }
                }
            }
        }

        if (!require_strict_deltas && best_idx < 0) {
            uint32_t best_dist = 0xFFFFFFFFU;
            for (int j = 0; j < n_pid; ++j) {
                if (pid_used[j]) continue;
                uint32_t p = pids[j];
                uint32_t dist = (p > v) ? (p - v) : (v - p);
                if (dist < best_dist) {
                    best_dist = dist;
                    best_idx = j;
                }
            }
        }

        if (best_idx >= 0) {
            pid_used[best_idx] = true;
            out_offsets[2 * pairs]     = v;
            out_offsets[2 * pairs + 1] = pids[best_idx];
            ++pairs;
        }
    }

    if (pairs < 5) {
        return 0x330 + pairs;
    }

    // FW 13.52+ (and 14.02+) may also check an extra allowlist pair earlier in .text (e.g. 0x59C869 / 0x59C8C0)
    if (cluster_start > 0 && pairs < 6) {
        for (int i = 0; i < cluster_start && pairs < 6; ++i) {
            uint32_t rv = raw_vids[i];
            if (rv + 0x200U >= vids[0]) continue;
            uint64_t ps = base + rv + 0x10U;
            uint64_t pe = base + rv + 0x200U;
            for (uint64_t a = ps; a + 4 <= pe; ++a) {
                if (*(const volatile uint32_t*)a == pid_val && aob_is_cmp_imm((const uint8_t*)a)) {
                    out_offsets[2 * pairs]     = rv;
                    out_offsets[2 * pairs + 1] = (uint32_t)(a - base);
                    ++pairs;
                    break;
                }
            }
        }
    }

    *out_count = pairs;
    return 0;
}

static int aob_find_allowlist_offsets(uint64_t base, uint32_t out_offsets[12], uint32_t* out_count, uint32_t* out_lock, uint32_t* out_unlock, struct PatchRequest* req) {
    // Dynamic firmwares safely use cli/popfq instead of speculative Ring-0 lock function calls
    *out_lock = 0;
    *out_unlock = 0;

    // Try unpatched Thrustmaster 044F:1000 cluster first
    int rc = aob_scan_cluster(base, 0x0000044FUL, 0x00001000UL, false, out_offsets, out_count, req);
    if (rc == 0) {
        return 0;
    }

    // Fallback for re-runs when allowlist was already patched to Sony DualSense 054C:0CE6 (Issue #131)
    if (aob_scan_cluster(base, 0x0000054CUL, 0x00000CE6UL, true, out_offsets, out_count, req) == 0) {
        if (req) req->detail_code = 0x54C;
        return 0;
    }

    return rc;
}

/**
 * Ring 0 Kernel Execution callback (invoked via syscall 11 / kexec)
 * Hybrid Multi-Firmware: Verified Table (12.50) + Safe Contextual AOB Scanner (Other FW)
 */
static int patch_allowlist(void* thread, struct PatchArgs* args) {
    (void)thread;
    uint32_t low, high;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(0xC0000082));
    uint64_t base = (((uint64_t)high << 32) | low) - 0x1C0;

    if ((base >> 48) != 0xFFFF || (base & 0x3FFF) || !args || !args->request) {
        return 22; // EINVAL
    }

    struct PatchRequest* req = args->request;
    int restore = req->restore;
    if (restore != 0 && restore != 1) return 22;

    // Defense-in-depth: Never touch kernel memory or execute AOB scans on firmwares older than 9.00
    if (req->fw_version < 0x0900) {
        req->detail_code = 0x0505;
        return 22; // EINVAL
    }

    uint32_t lock_off = 0;
    uint32_t unlock_off = 0;
    uint32_t active_offsets[12];
    uint32_t total_offsets = 10;

    // Path 1: Verified Static Table (FW 12.50)
    if (req->fw_version == 0x1250) {
        if (*(volatile uint64_t*)(base + 0x5B6D00) != 0x56415741E5894855UL) {
            req->detail_code = 0x1250;
            return 22;
        }
        lock_off = 0x5A6B80;
        unlock_off = 0x5A6C00;
        const uint32_t static_1250[10] = {
            0x5B0DA6, 0x5B0DD6, 0x5B1616, 0x5B1649, 0x5B53D8,
            0x5B5FCA, 0x5B578D, 0x5B5C6E, 0x5B580B, 0x5B5CFE
        };
        for (int i = 0; i < 10; ++i) active_offsets[i] = static_1250[i];
        total_offsets = 10;
        req->is_dynamic = 0;
        req->pair_count = 5;
    }
    // Path 2: Verified Static Table (FW 11.00)
    else if (req->fw_version == 0x1100) {
        uint32_t sig = *(volatile uint32_t*)(base + 0x5A4206);
        if (sig != 0x0000044FUL && sig != 0x0000054CUL) {
            req->detail_code = 0x1100;
            return 22;
        }
        lock_off = 0;
        unlock_off = 0;
        const uint32_t static_1100[10] = {
            0x5A4206, 0x5A4236, // Pair 0 (diff +0x30)
            0x5A4A76, 0x5A4AA9, // Pair 1 (diff +0x33)
            0x5A8838, 0x5A942A, // Pair 2 (diff +0xBF2)
            0x5A8BED, 0x5A90CE, // Pair 3 (diff +0x4E1)
            0x5A8C6B, 0x5A915E  // Pair 4 (diff +0x4F3)
        };
        for (int i = 0; i < 10; ++i) active_offsets[i] = static_1100[i];
        total_offsets = 10;
        req->is_dynamic = 0;
        req->pair_count = 5;
    }
    // Path 3: Verified Static Table (FW 9.00)
    else if (req->fw_version == 0x0900) {
        uint32_t sig = *(volatile uint32_t*)(base + 0x5A5E56);
        if (sig != 0x0000044FUL && sig != 0x0000054CUL) {
            req->detail_code = 0x0900;
            return 22;
        }
        lock_off = 0;
        unlock_off = 0;
        const uint32_t static_0900[10] = {
            0x5A5E56, 0x5A5E86, // Pair 0 (diff +0x30)
            0x5A66C6, 0x5A66F9, // Pair 1 (diff +0x33)
            0x5AA498, 0x5AB08A, // Pair 2 (diff +0xBF2)
            0x5AA84D, 0x5AAD2E, // Pair 3 (diff +0x4E1)
            0x5AA8CB, 0x5AADBE  // Pair 4 (diff +0x4F3)
        };
        for (int i = 0; i < 10; ++i) active_offsets[i] = static_0900[i];
        total_offsets = 10;
        req->is_dynamic = 0;
        req->pair_count = 5;
    }
    // Path 4: Verified Static Table (FW 13.52)
    else if (req->fw_version == 0x1352) {
        uint32_t sig = *(volatile uint32_t*)(base + 0x5B1616);
        if (sig != 0x0000044FUL && sig != 0x0000054CUL) {
            req->detail_code = 0x1352;
            return 22;
        }
        lock_off = 0;
        unlock_off = 0;
        const uint32_t static_1352[12] = {
            0x59C869, 0x59C8C0,
            0x5B1616, 0x5B1646,
            0x5B1E86, 0x5B1EB9,
            0x5B5C48, 0x5B64DE,
            0x5B5FFD, 0x5B656E,
            0x5B607B, 0x5B348A
        };
        for (int i = 0; i < 12; ++i) active_offsets[i] = static_1352[i];
        total_offsets = 12;
        req->is_dynamic = 0;
        req->pair_count = 6;
    }
    // Path 5: Verified Static Table (FW 13.02 - courtesy of @Pomashtain)
    else if (req->fw_version == 0x1302) {
        uint32_t sig = *(volatile uint32_t*)(base + 0x5B0DD6);
        if (sig != 0x0000044FUL && sig != 0x0000054CUL) {
            req->detail_code = 0x1302;
            return 22;
        }
        lock_off = 0x5A6BB0;
        unlock_off = 0x5A6C30;
        const uint32_t static_1302[10] = {
            0x5B0DD6, 0x5B0E06,
            0x5B1646, 0x5B1679,
            0x5B5408, 0x5B5FFA,
            0x5B57BD, 0x5B5C9E,
            0x5B583B, 0x5B5D2E
        };
        for (int i = 0; i < 10; ++i) active_offsets[i] = static_1302[i];
        total_offsets = 10;
        req->is_dynamic = 0;
        req->pair_count = 5;
    }
    // Path 3: Safe Contextual AOB Scanner for unlisted firmwares (11.00, 9.00, 10.xx, etc.)
    else {
        // Path 2: Safe Contextual AOB Scanner for unlisted firmwares (13.52, 9.00, etc.)
        if (restore && s_dyn_offsets_valid) {
            total_offsets = s_dyn_offsets_count;
            for (uint32_t i = 0; i < total_offsets; ++i) active_offsets[i] = s_dyn_offsets[i];
            req->is_dynamic = 1;
            req->pair_count = total_offsets / 2;
        } else {
            uint32_t pair_count = 0;
            int aob_rc = aob_find_allowlist_offsets(base, active_offsets, &pair_count, &lock_off, &unlock_off, req);
            req->detail_code = aob_rc;
            if (aob_rc != 0) {
                return 45; // Safe abort: no memory touched, fallback cleanly to USB
            }
            total_offsets = pair_count * 2;
            for (uint32_t i = 0; i < total_offsets; ++i) s_dyn_offsets[i] = active_offsets[i];
            s_dyn_offsets_count = total_offsets;
            s_dyn_offsets_valid = true;
            req->is_dynamic = 1;
            req->pair_count = pair_count;
        }
    }

    for (uint32_t i = 0; i < total_offsets; ++i) req->discovered_offsets[i] = active_offsets[i];
    req->discovered_lock = lock_off;
    req->discovered_unlock = unlock_off;

    int (*lock)(void) = lock_off ? (void*)(base + lock_off) : NULL;
    int (*unlock)(int) = unlock_off ? (void*)(base + unlock_off) : NULL;

    if (lock) {
        int rc = lock();
        if (rc) return rc;
    }

    unsigned original_count = 0, patched_count = 0;
    for (unsigned i = 0; i < total_offsets; ++i) {
        uint32_t old_value = (i & 1) ? 0x1000 : 0x044F;
        uint32_t new_value = (i & 1) ? 0x0CE6 : 0x054C;
        uint32_t current = *(volatile uint32_t*)(base + active_offsets[i]);
        if (current == old_value) ++original_count;
        else if (current == new_value) ++patched_count;
        else {
            if (unlock) unlock(0);
            return 0x100 + (int)i;
        }
    }

    if (original_count && patched_count) {
        if (unlock) unlock(0);
        return 0x200 + (int)original_count;
    }

    if ((!restore && patched_count == total_offsets) || (restore && original_count == total_offsets)) {
        if (unlock) unlock(0);
        return 0;
    }

    uint64_t flags, cr0;
    __asm__ volatile("pushfq; popq %0; cli; mov %%cr0, %1" : "=r"(flags), "=r"(cr0) :: "memory");
    uint64_t writable = cr0 & ~(1UL << 16);
    __asm__ volatile("mov %0, %%cr0" :: "r"(writable) : "memory");

    for (unsigned i = 0; i < total_offsets; ++i) {
        uint32_t old_value = (i & 1) ? 0x1000 : 0x044F;
        uint32_t new_value = (i & 1) ? 0x0CE6 : 0x054C;
        *(volatile uint32_t*)(base + active_offsets[i]) = restore ? old_value : new_value;
    }

    __asm__ volatile("mov %0, %%cr0; pushq %1; popfq" :: "r"(cr0), "r"(flags) : "memory", "cc");
    if (unlock) unlock(0);
    return 0;
}

static int apply_kernel_allowlist_patch(int restore, uint32_t fw_version) {
    struct PatchRequest req;
    memset(&req, 0, sizeof(req));
    req.restore = restore;
    req.fw_version = fw_version;

    long ret = daemon_syscall(SYS_KEXEC, (long)patch_allowlist, (long)&req, 0);
    daemon_log(LOG_LEVEL_INFO, "DualSense BT Kernel Allowlist Patch (restore=%d, fw=0x%04X, dynamic=%d, detail=0x%X) = %ld",
               restore, fw_version, req.is_dynamic, req.detail_code, ret);

    if (req.n_vid_found > 0) {
        daemon_log(LOG_LEVEL_INFO, "[FW 0x%04X] AOB Scan detected %u VIDs and %u PIDs:", fw_version, req.n_vid_found, req.n_pid_found);
        for (uint32_t i = 0; i < req.n_vid_found && i < 8; ++i) {
            daemon_log(LOG_LEVEL_INFO, "  VID[%u] = 0x%06X", i, req.discovered_vids[i]);
        }
        for (uint32_t i = 0; i < req.n_pid_found && i < 8; ++i) {
            daemon_log(LOG_LEVEL_INFO, "  PID[%u] = 0x%06X", i, req.discovered_pids[i]);
        }
    }

    if (ret == 0 && !restore) {
        s_discovered_lock = req.discovered_lock;
        s_discovered_unlock = req.discovered_unlock;
        if (req.discovered_offsets[0] != 0) {
            s_discovered_text_anchor = req.discovered_offsets[0];
        }
    }

    if (ret == 0 && req.is_dynamic && !restore) {
        daemon_log(LOG_LEVEL_INFO, "[FW 0x%04X] Successfully paired and patched %u Pairs (%u Offsets) for DualSense Wireless Pairing:",
                   fw_version, req.pair_count, req.pair_count * 2);
        for (uint32_t i = 0; i < req.pair_count; ++i) {
            daemon_log(LOG_LEVEL_INFO, "  Pair[%u]: VID=0x%06X, PID=0x%06X",
                       i, req.discovered_offsets[2 * i], req.discovered_offsets[2 * i + 1]);
        }
        daemon_log(LOG_LEVEL_INFO, "  Lock/Unlock: lock=0x%06X, unlock=0x%06X",
                   req.discovered_lock, req.discovered_unlock);
    }
    return (int)ret;
}

// -------------------------------------------------------------
// Output Report Capacity Patch (Universal Link Capacity)
// -------------------------------------------------------------
// In Orbis OS bthid, the Thrustmaster 044F:1000 allowlist entry initializes the per-link
// output and input report capacity (link + 0x1574) to 22 bytes.
// Raising *capacity to 78 bytes allows extended 78-byte 0x31 input and output reports.
// If capacity cannot be patched on unmapped firmwares, the controller remains safely
// in 10-byte 0x01 report mode where it operates cleanly without exceeding 22 bytes.

struct CapacityRequest {
    uint64_t address;
    uint32_t restore;
    uint32_t original;
    uint32_t lock_off;
    uint32_t unlock_off;
    uint32_t ctx_off;
    uint32_t text_anchor;
    uint32_t out_ctx_off;
    uint32_t diag_stage;
    uint32_t diag_cands;
    uint32_t diag_mac_hits;
};

struct CapacityArgs {
    void* function;
    struct CapacityRequest* request;
};

static inline bool cap_is_valid_kheap_ptr(uint64_t va, uint64_t base, bool strict_page) {
    if (va < 0xFFFF800000000000ULL || va >= 0xFFFFFFFFE0000000ULL) return false;
    if (va >= base && va < base + 0x01800000ULL) return false;
    if (strict_page) return (va & 0xFFFULL) == 0;
    return (va & 0x7ULL) == 0;
}

static int cap_try_patch_ctx(uint64_t base, uint8_t* context, struct CapacityRequest* r, bool strict_page) {
    if (!cap_is_valid_kheap_ptr((uint64_t)context, base, strict_page)) return 2;

    int rc = 2;
    for (uint32_t offset = 0x42A8; offset < 0x185A0; offset += 0x1588) {
        uint8_t* link = context + offset;
        if (*(const volatile uint64_t*)(link + 0x30) != r->address) continue;

        r->diag_mac_hits++;
        uint64_t dev_va = *(const volatile uint64_t*)(link + 0x638);
        if (!cap_is_valid_kheap_ptr(dev_va, base, false)) continue;

        const volatile uint8_t* device = (const volatile uint8_t*)dev_va;
        uint16_t vid = *(const volatile uint16_t*)(device + 0x28);
        uint16_t pid = *(const volatile uint16_t*)(device + 0x2A);
        if (vid != 0x054C || (pid != 0x0CE6 && pid != 0x0DF2)) {
            continue;
        }

        volatile uint32_t* capacity = (volatile uint32_t*)(link + 0x1574);
        uint32_t cur = *capacity;
        if (cur != 22 && cur != 49 && cur != 78) {
            continue;
        }

        if (r->restore) {
            if (r->original == 22 || r->original == 49 || r->original == 78) {
                *capacity = r->original;
                rc = 0;
            }
        } else {
            if (r->original == 0 || cur == 22) {
                r->original = cur;
            }
            *capacity = 78;
            rc = 0;
        }
    }
    return rc;
}

static int controller_capacity(void* thread, struct CapacityArgs* args) {
    (void)thread;
    uint32_t low, high;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(0xC0000082));
    uint64_t base = (((uint64_t)high << 32) | low) - 0x1C0;
    if ((base >> 48) != 0xFFFF || (base & 0x3FFF) || !args || !args->request) return 22;

    struct CapacityRequest* r = args->request;
    if (!r->address || (r->address >> 48) || r->restore > 1) return 22;
    if (!r->ctx_off && !r->text_anchor) return 22;

    int (*lock)(void) = r->lock_off ? (void*)(base + r->lock_off) : NULL;
    int (*unlock)(int) = r->unlock_off ? (void*)(base + r->unlock_off) : NULL;

    uint64_t flags = 0;
    if (lock) {
        int lrc = lock();
        if (lrc) return lrc;
    } else {
        __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
    }

    int rc = 2; // Link not found
    r->diag_stage = 0;
    r->diag_cands = 0;
    r->diag_mac_hits = 0;

    if (r->ctx_off != 0) {
        r->diag_stage = 3;
        r->diag_cands = 1;
        uint8_t* context = *(void**)(base + r->ctx_off);
        rc = cap_try_patch_ctx(base, context, r, false);
        if (rc == 0) r->out_ctx_off = r->ctx_off;
    }
    if (rc != 0 && r->text_anchor >= AOB_SAFE_SCAN_START && r->text_anchor <= AOB_SAFE_SCAN_END) {
        // Stage 1: Wide .text scan (+/- 256 KB) around bthid allowlist anchor for 0x1588/0x42A8
        // table strides without premature 32-candidate truncation.
        uint32_t win_start_off = (r->text_anchor > 0x40000U) ? (r->text_anchor - 0x40000U) : 0x4A0000U;
        if (win_start_off < 0x4A0000U) win_start_off = 0x4A0000U;
        uint32_t win_end_off = r->text_anchor + 0x40000U;
        if (win_end_off > 0x6C0000U) win_end_off = 0x6C0000U;

        uint32_t cands[256];
        int n_cands = 0;

        uint64_t scan_s = base + win_start_off;
        uint64_t scan_e = base + win_end_off;
        for (uint64_t ins = scan_s; ins + 4 <= scan_e && n_cands < 256; ++ins) {
            uint32_t imm = *(const volatile uint32_t*)ins;
            if (imm != 0x00001588U && imm != 0x000042A8U) continue;

            uint64_t ls = (ins > scan_s + 0x280U) ? (ins - 0x280U) : scan_s;
            uint64_t le = (ins + 0x100U + 7 <= scan_e) ? (ins + 0x100U) : (scan_e - 7);
            for (uint64_t p = ls; p <= le && n_cands < 256; ++p) {
                const volatile uint8_t* b = (const volatile uint8_t*)p;
                if ((b[0] & 0xF8) == 0x48 && b[1] == 0x8B && (b[2] & 0xC7) == 0x05) {
                    int32_t disp = *(const volatile int32_t*)(p + 3);
                    uint64_t target_va = p + 7 + (int64_t)disp;
                    if (target_va > base + 0x1400000ULL && target_va < base + 0x6000000ULL && (target_va & 0x7ULL) == 0) {
                        uint32_t cand_off = (uint32_t)(target_va - base);
                        bool dup = false;
                        for (int k = 0; k < n_cands; ++k) {
                            if (cands[k] == cand_off) { dup = true; break; }
                        }
                        if (!dup) cands[n_cands++] = cand_off;
                    }
                }
            }
        }

        r->diag_stage = 1;
        r->diag_cands = (uint32_t)n_cands;

        // Pass 1a: Strict 4KB page-aligned kmem allocation match
        for (int k = 0; k < n_cands; ++k) {
            uint8_t* ctx = *(void**)(base + cands[k]);
            if (cap_try_patch_ctx(base, ctx, r, true) == 0) {
                r->out_ctx_off = cands[k];
                rc = 0;
                break;
            }
        }
        // Pass 1b: 8-byte aligned kernel pointer match (still verified by 48-bit MAC + VID/PID)
        if (rc != 0) {
            for (int k = 0; k < n_cands; ++k) {
                uint8_t* ctx = *(void**)(base + cands[k]);
                if (cap_try_patch_ctx(base, ctx, r, false) == 0) {
                    r->out_ctx_off = cands[k];
                    rc = 0;
                    break;
                }
            }
        }

        // Stage 2: Broader bthid .bss pointer scan [0x2200000..0x2B00000] across [0x4A0000..0x6C0000]
        if (rc != 0) {
            uint32_t seen[256];
            int n_seen = 0;
            uint64_t s2_start = base + 0x4A0000U;
            uint64_t s2_end   = base + 0x6C0000U - 7;
            r->diag_stage = 2;
            for (uint64_t p = s2_start; p <= s2_end && n_seen < 256; ++p) {
                const volatile uint8_t* b = (const volatile uint8_t*)p;
                if ((b[0] & 0xF8) == 0x48 && b[1] == 0x8B && (b[2] & 0xC7) == 0x05) {
                    int32_t disp = *(const volatile int32_t*)(p + 3);
                    uint64_t target_va = p + 7 + (int64_t)disp;
                    if (target_va >= base + 0x2200000ULL && target_va <= base + 0x2B00000ULL && (target_va & 0x7ULL) == 0) {
                        uint32_t cand_off = (uint32_t)(target_va - base);
                        bool dup = false;
                        for (int k = 0; k < n_seen; ++k) {
                            if (seen[k] == cand_off) { dup = true; break; }
                        }
                        if (!dup) {
                            seen[n_seen++] = cand_off;
                            uint8_t* ctx = *(void**)(base + cand_off);
                            if (cap_try_patch_ctx(base, ctx, r, true) == 0) {
                                r->out_ctx_off = cand_off;
                                rc = 0;
                                break;
                            }
                        }
                    }
                }
            }
            r->diag_cands += (uint32_t)n_seen;
        }
    }

    if (unlock) {
        unlock(0);
    } else {
        __asm__ volatile("pushq %0; popfq" :: "r"(flags) : "memory", "cc");
    }
    return rc;
}

static int apply_controller_capacity(BtDevice* dev, int restore) {
    if (!dev || !dev->address) return -1;
    uint32_t ctx_off = 0;
    if (s_current_fw_bcd == 0x0900) {
        ctx_off = 0x2613DB0U;
    } else if (s_current_fw_bcd == 0x1250 ||
               s_current_fw_bcd == 0x1302 ||
               s_current_fw_bcd == 0x1304 ||
               s_current_fw_bcd == 0x1350 ||
               s_current_fw_bcd == 0x1352) {
        ctx_off = 0x2612550U;
    } else if (s_discovered_ctx_off != 0) {
        ctx_off = s_discovered_ctx_off;
    }
    if (ctx_off == 0 && s_discovered_text_anchor == 0) {
        return -1;
    }

    struct CapacityRequest req = {
        .address = dev->address,
        .restore = restore ? 1U : 0U,
        .original = restore ? dev->original_capacity : 0U,
        .lock_off = s_discovered_lock,
        .unlock_off = s_discovered_unlock,
        .ctx_off = ctx_off,
        .text_anchor = s_discovered_text_anchor,
        .out_ctx_off = 0U,
        .diag_stage = 0U,
        .diag_cands = 0U,
        .diag_mac_hits = 0U
    };
    long rc = daemon_syscall(SYS_KEXEC, (long)controller_capacity, (long)&req, 0);
    if (!restore) {
        s_last_cap_rc = (int)rc;
        s_last_cap_stage = req.diag_stage;
        s_last_cap_cands = req.diag_cands;
        s_last_cap_mac_hits = req.diag_mac_hits;
    }
    if (rc == 0) {
        if (!restore) {
            if (req.out_ctx_off != 0 && s_discovered_ctx_off == 0) {
                s_discovered_ctx_off = req.out_ctx_off;
                daemon_log(LOG_LEVEL_INFO, "[FW 0x%04X] Dynamic bthid ctx discovered safely at +0x%06X (stage=%u, cands=%u)",
                           s_current_fw_bcd, s_discovered_ctx_off, req.diag_stage, req.diag_cands);
            }
            if (req.original != 78 || dev->original_capacity == 0) {
                dev->original_capacity = req.original;
            }
            dev->capacity_patched = true;
        } else {
            dev->capacity_patched = false;
        }
    }
    return (int)rc;
}

// -------------------------------------------------------------
// Helper Routines for IMU Calibration & Motion Processing
// -------------------------------------------------------------

static inline int16_t read_signed_le16(const uint8_t *data) {
    return (int16_t)((uint16_t)data[0] | ((uint16_t)data[1] << 8));
}

static int dualsense_calibration_bluetooth(const uint8_t *report, size_t length, DualSenseCalibration *calibration) {
    if (!report || !calibration || length != 41 || report[0] != 5) return -1;
    uint32_t crc = bt_calc_crc32(0xA3, report, 37);
    uint32_t expected = (uint32_t)report[37] | ((uint32_t)report[38] << 8) |
                        ((uint32_t)report[39] << 16) | ((uint32_t)report[40] << 24);
    if (crc != expected) return -2;

    int speed = (int)read_signed_le16(report + 19) + (int)read_signed_le16(report + 21);
    if (speed <= 0 || speed > 10000) return -3;

    DualSenseCalibration result;
    for (unsigned i = 0; i < 3; ++i) {
        int bias = read_signed_le16(report + 1 + i * 2);
        int plus = (int)read_signed_le16(report + 7 + i * 4) - bias;
        int minus = (int)read_signed_le16(report + 9 + i * 4) - bias;
        int denominator = (plus < 0 ? -plus : plus) + (minus < 0 ? -minus : minus);
        int accel_plus = read_signed_le16(report + 23 + i * 4);
        int accel_minus = read_signed_le16(report + 25 + i * 4);
        int range = accel_plus - accel_minus;
        if (!denominator || range <= 0) return -3;
        result.gyro_scale[i] = (float)speed * 0.01745329252f / (float)denominator;
        result.accel_scale[i] = 2.0f / (float)range;
        result.accel_bias[i] = (float)accel_plus - (float)range / 2.0f;
    }
    *calibration = result;
    return 0;
}

static inline float root_positive(float value) {
    if (value <= 0.0f) return 0.0f;
    float result = value > 1.0f ? value : 1.0f;
    for (unsigned i = 0; i < 12; ++i) {
        result = (result + value / result) * 0.5f;
    }
    return result;
}

static void bt_write_status_file(void) {
    daemon_sys_mkdir("/data", 0777);
    daemon_sys_mkdir("/data/morylepad", 0777);
    int fd = daemon_sys_open("/data/morylepad/morylepad.status", 0x0001 | 0x0200 | 0x0400, 0666);
    if (fd >= 0) {
        char buf[6144];
        int count = bt_driver_connected_count();
        UsbStatusSummary usb;
        usb_driver_get_summary(&usb);

        BtDevice *first_dev = NULL;
        for (int i = 0; i < BT_MAX_DEVICES; ++i) {
            if (s_devices[i].connected) {
                first_dev = &s_devices[i];
                break;
            }
        }

        int ps5_count = count + usb.ps5_usb_count;
        int virtual_confirmed = vpad_get_confirmed_slot_count();

        bool any_conn = (count > 0 || usb.connected);
        const char *top_type = (count > 0) ? "dualsense_bt" : (usb.connected && usb.type_id ? usb.type_id : "none");
        uint16_t top_vid = (count > 0) ? 0x054C : usb.vid;
        uint16_t top_pid = (count > 0) ? 0x0CE6 : usb.pid;
        const char *top_name = (count > 0) ? "DualSense Wireless" : (usb.connected && usb.name ? usb.name : "None");
        int top_nbuttons = (count > 0) ? 16 : (usb.connected ? usb.nbuttons : 16);

        int first_slot = first_dev ? vpad_get_assigned_slot_num(first_dev->vpad_slot)
                                   : (usb.connected ? usb.player_slot : 1);
        const char *first_user = (first_dev && first_dev->vpad_slot >= 0)
            ? vpad_get_assigned_user_slot(first_dev->vpad_slot)
            : (usb.connected && usb.user_name ? usb.user_name : "None");
        UsbDualSenseEntry usb_ds[6];
        int usb_ds_cnt = usb_driver_get_dualsense_entries(usb_ds, 6);
        int first_batt = first_dev ? first_dev->battery_pct : (usb_ds_cnt > 0 ? (int)usb_ds[0].battery_pct : 0);
        int first_chg  = first_dev ? ((first_dev->battery_status == 1) ? 1 : 0) : (usb_ds_cnt > 0 && usb_ds[0].battery_charging ? 1 : 0);
        int first_ext  = first_dev ? ((first_dev->extended_mode || first_dev->capacity_patched) ? 1 : 0) : (usb_ds_cnt > 0 && usb_ds[0].extended_mode ? 1 : 0);

        // heartbeat goes up on every write (at least every 2 s from the main
        // loop). The app judges "daemon alive" by watching it move, on its own
        // clock -- not by the file's mtime, which it cannot read reliably.
        static unsigned int s_status_heartbeat = 0;
        int offset = snprintf(buf, sizeof(buf), "heartbeat = %u\n", ++s_status_heartbeat);
        offset += snprintf(buf + offset, sizeof(buf) - offset,
            "connected = %d\n"
            "type = %s\n"
            "vid = 0x%04X\n"
            "pid = 0x%04X\n"
            "name = %s\n"
            "nbuttons = %d\n"
            "player_slot = %d\n"
            "user_name = %s\n"
            "battery_pct = %d\n"
            "battery_charging = %d\n"
            "extended_mode = %d\n"
            "fw_bcd = 0x%04X\n"
            "cap_rc = %d\n"
            "cap_stage = %u\n"
            "cap_cands = %u\n"
            "cap_mac_hits = %u\n"
            "ctx_off = 0x%06X\n"
            "count = %d\n"
            "usb_connected = %d\n"
            "usb_type = %s\n"
            "usb_vid = 0x%04X\n"
            "usb_pid = 0x%04X\n"
            "usb_name = %s\n"
            "usb_nbuttons = %d\n"
            "usb_slot = %d\n"
            "usb_user = %s\n"
            "ps5_count = %d\n"
            "ps4_usb_count = %d\n"
            "xbox_count = %d\n"
            "buzz_count = %d\n"
            "switch_count = %d\n"
            "ps3_count = %d\n"
            "hid_count = %d\n"
            "virtual_confirmed = %d\n",
            any_conn ? 1 : 0,
            top_type, top_vid, top_pid, top_name, top_nbuttons,
            first_slot, first_user ? first_user : "None", first_batt, first_chg, first_ext,
            s_current_fw_bcd, s_last_cap_rc, s_last_cap_stage, s_last_cap_cands,
            s_last_cap_mac_hits, s_discovered_ctx_off, count,
            usb.connected ? 1 : 0,
            usb.type_id ? usb.type_id : "none",
            usb.vid, usb.pid,
            usb.name ? usb.name : "None",
            usb.nbuttons,
            usb.player_slot,
            usb.user_name ? usb.user_name : "None",
            ps5_count, usb.ps4_usb_count, usb.xbox_count, usb.buzz_count,
            usb.switch_count, usb.ps3_count, usb.hid_count, virtual_confirmed);

        for (int b = 0; b < 4 && usb.buzz_count > 0 && offset < (int)sizeof(buf) - 180; b++) {
            offset += snprintf(buf + offset, sizeof(buf) - offset,
                "buzz_%d_slot = %d\n"
                "buzz_%d_user = %s\n"
                "buzz_%d_confirmed = %d\n"
                "buzz_%d_mask = %u\n",
                b, usb.buzz_slots[b],
                b, usb.buzz_users[b],
                b, usb.buzz_confirmed[b] ? 1 : 0,
                b, (unsigned)usb.buzz_masks[b]);
        }

        int out_idx = 0;
        for (int i = 0; i < BT_MAX_DEVICES && out_idx < 16 && offset < (int)sizeof(buf) - 300; ++i) {
            if (s_devices[i].connected) {
                int slot = vpad_get_assigned_slot_num(s_devices[i].vpad_slot);
                const char *uname = (s_devices[i].vpad_slot >= 0)
                    ? vpad_get_assigned_user_slot(s_devices[i].vpad_slot)
                    : "Selecting Profile...";
                int confirmed = (s_devices[i].vpad_slot >= 0 && vpad_slot_is_user_confirmed(s_devices[i].vpad_slot)) ? 1 : 0;
                int copilot = (s_devices[i].vpad_slot >= 0 && vpad_slot_is_copilot(s_devices[i].vpad_slot)) ? 1 : 0;
                int ext = (s_devices[i].extended_mode || s_devices[i].capacity_patched) ? 1 : 0;
                offset += snprintf(buf + offset, sizeof(buf) - offset,
                    "dev_%d_slot = %d\n"
                    "dev_%d_kind = dualsense_bt\n"
                    "dev_%d_name = DualSense Wireless\n"
                    "dev_%d_conn = Bluetooth\n"
                    "dev_%d_user = %s\n"
                    "dev_%d_confirmed = %d\n"
                    "dev_%d_copilot = %d\n"
                    "dev_%d_mac = %llX\n"
                    "dev_%d_battery = %d\n"
                    "dev_%d_charging = %d\n"
                    "dev_%d_extended = %d\n",
                    out_idx, slot,
                    out_idx,
                    out_idx,
                    out_idx,
                    out_idx, uname ? uname : "Selecting Profile...",
                    out_idx, confirmed,
                    out_idx, copilot,
                    out_idx, (unsigned long long)s_devices[i].address,
                    out_idx, s_devices[i].battery_pct,
                    out_idx, s_devices[i].battery_status == 1 ? 1 : 0,
                    out_idx, ext);
                out_idx++;
            }
        }
        UsbDualSenseEntry usb_ds2[6];
        int usb_ds2_cnt = (usb_ds_cnt < 6) ? usb_ds_cnt : usb_driver_get_dualsense_entries(usb_ds2, 6);
        const UsbDualSenseEntry *usb_ds_list = (usb_ds_cnt < 6) ? usb_ds : usb_ds2;
        for (int u = 0; u < usb_ds2_cnt && out_idx < 16 && offset < (int)sizeof(buf) - 300; ++u) {
            offset += snprintf(buf + offset, sizeof(buf) - offset,
                "dev_%d_slot = %d\n"
                "dev_%d_kind = dualsense_usb\n"
                "dev_%d_name = DualSense USB\n"
                "dev_%d_conn = USB\n"
                "dev_%d_user = %s\n"
                "dev_%d_confirmed = %d\n"
                "dev_%d_copilot = %d\n"
                "dev_%d_mac = %llX\n"
                "dev_%d_battery = %d\n"
                "dev_%d_charging = %d\n"
                "dev_%d_extended = %d\n",
                out_idx, usb_ds_list[u].player_slot,
                out_idx,
                out_idx,
                out_idx,
                out_idx, usb_ds_list[u].user_name,
                out_idx, usb_ds_list[u].user_confirmed ? 1 : 0,
                out_idx, usb_ds_list[u].is_copilot ? 1 : 0,
                out_idx, (unsigned long long)usb_ds_list[u].mac,
                out_idx, usb_ds_list[u].battery_pct,
                out_idx, usb_ds_list[u].battery_charging ? 1 : 0,
                out_idx, usb_ds_list[u].extended_mode ? 1 : 0);
            out_idx++;
        }
        UsbDeviceEntry usb_other[12];
        int usb_other_cnt = usb_driver_get_device_entries(usb_other, 12);
        for (int u = 0; u < usb_other_cnt && out_idx < 16 && offset < (int)sizeof(buf) - 300; ++u) {
            offset += snprintf(buf + offset, sizeof(buf) - offset,
                "dev_%d_slot = %d\n"
                "dev_%d_kind = %s\n"
                "dev_%d_name = %s\n"
                "dev_%d_conn = %s\n"
                "dev_%d_user = %s\n"
                "dev_%d_confirmed = %d\n"
                "dev_%d_copilot = %d\n"
                "dev_%d_mac = %llX\n"
                "dev_%d_battery = -1\n"
                "dev_%d_charging = 0\n"
                "dev_%d_extended = 1\n",
                out_idx, usb_other[u].player_slot,
                out_idx, usb_other[u].kind,
                out_idx, usb_other[u].name,
                out_idx, usb_other[u].conn,
                out_idx, usb_other[u].user_name,
                out_idx, usb_other[u].user_confirmed ? 1 : 0,
                out_idx, usb_other[u].is_copilot ? 1 : 0,
                out_idx, (unsigned long long)usb_other[u].mac,
                out_idx, out_idx, out_idx);
            out_idx++;
        }
        daemon_sys_write(fd, buf, offset);
        daemon_sys_close(fd);
    }
}

static void extended_sample(BtDevice* dev, OrbisPadData* ds4, const uint8_t* report, float dt) {
    if (!dev) return;
    const uint8_t* data = report + 2;

    // 1. Touchpad Multitouch (2 contact points)
    // Points start at data[32] (report[34])
    memset(&ds4->touch, 0, sizeof(ds4->touch));
    uint8_t contacts = 0;
    for (unsigned i = 0; i < 2; ++i) {
        const uint8_t* point = data + 32 + (i * 4);
        bool active = !(point[0] & 0x80);
        if (!active) continue;

        uint8_t id = point[0] & 0x7F;
        uint16_t raw_x = (uint16_t)point[1] | (((uint16_t)(point[2] & 0x0F)) << 8);
        uint16_t raw_y = (uint16_t)(point[2] >> 4) | (((uint16_t)point[3]) << 4);

        uint16_t x = (raw_x < 1920) ? raw_x : 1919;
        // DualSense resolution is 1920x1080. DualShock 4 is 1920x942.
        uint16_t y = (raw_y < 1080) ? (uint16_t)(((uint32_t)raw_y * 942ULL) / 1080ULL) : 941;

        ds4->touch.touch[contacts].x = x;
        ds4->touch.touch[contacts].y = y;
        ds4->touch.touch[contacts].finger = id;
        contacts++;
    }
    ds4->touch.fingers = contacts;

    // 2. Gyroscope and Accelerometer (16-bit signed LE)
    int16_t raw_gyro[3];
    int16_t raw_accel[3];
    for (unsigned i = 0; i < 3; ++i) {
        raw_gyro[i]  = (int16_t)((uint16_t)data[15 + i * 2] | ((uint16_t)data[16 + i * 2] << 8));
        raw_accel[i] = (int16_t)((uint16_t)data[21 + i * 2] | ((uint16_t)data[22 + i * 2] << 8));
    }

    float omega[3];
    // In Sony ScePadData layout:
    // - offset 0x20 ('vel')   = acceleration in g (accelerometer)
    // - offset 0x2C ('acell') = angularVelocity in rad/s (gyroscope)
    ds4->acell.x = (float)raw_gyro[0] * dev->calibration.gyro_scale[0];
    ds4->acell.y = (float)raw_gyro[1] * dev->calibration.gyro_scale[1];
    ds4->acell.z = (float)raw_gyro[2] * dev->calibration.gyro_scale[2];
    omega[0] = ds4->acell.x;
    omega[1] = ds4->acell.y;
    omega[2] = ds4->acell.z;

    // Acceleration in g (Sony offset 0x20, OpenOrbis 'vel')
    ds4->vel.x = ((float)raw_accel[0] - dev->calibration.accel_bias[0]) * dev->calibration.accel_scale[0];
    ds4->vel.y = ((float)raw_accel[1] - dev->calibration.accel_bias[1]) * dev->calibration.accel_scale[1];
    ds4->vel.z = ((float)raw_accel[2] - dev->calibration.accel_bias[2]) * dev->calibration.accel_scale[2];

    // 3. 3D Orientation Quaternion Integration (Diram1x complementary filter)
    if (dt > 0.0f && dt <= 0.1f) {
        float x = dev->orientation[0];
        float y = dev->orientation[1];
        float z = dev->orientation[2];
        float w = dev->orientation[3];

        float magnitude = root_positive(ds4->vel.x * ds4->vel.x +
                                        ds4->vel.y * ds4->vel.y +
                                        ds4->vel.z * ds4->vel.z);
        if (magnitude > 0.8f && magnitude < 1.2f) {
            float ax = ds4->vel.x / magnitude;
            float ay = ds4->vel.y / magnitude;
            float az = ds4->vel.z / magnitude;
            float gx = 2.0f * (x * y + w * z);
            float gy = 1.0f - 2.0f * (x * x + z * z);
            float gz = 2.0f * (y * z - w * x);
            omega[0] += 2.0f * (ay * gz - az * gy);
            omega[1] += 2.0f * (az * gx - ax * gz);
            omega[2] += 2.0f * (ax * gy - ay * gx);
        }

        float half = dt * 0.5f;
        dev->orientation[0] += ( w * omega[0] + y * omega[2] - z * omega[1]) * half;
        dev->orientation[1] += ( w * omega[1] + z * omega[0] - x * omega[2]) * half;
        dev->orientation[2] += ( w * omega[2] + x * omega[1] - y * omega[0]) * half;
        dev->orientation[3] += (-x * omega[0] - y * omega[1] - z * omega[2]) * half;

        float norm = dev->orientation[0] * dev->orientation[0] +
                     dev->orientation[1] * dev->orientation[1] +
                     dev->orientation[2] * dev->orientation[2] +
                     dev->orientation[3] * dev->orientation[3];
        norm = root_positive(norm);
        if (norm > 0.0001f) {
            dev->orientation[0] /= norm;
            dev->orientation[1] /= norm;
            dev->orientation[2] /= norm;
            dev->orientation[3] /= norm;
        }
    }

    ds4->quat.x = dev->orientation[0];
    ds4->quat.y = dev->orientation[1];
    ds4->quat.z = dev->orientation[2];
    ds4->quat.w = dev->orientation[3];
}

// -------------------------------------------------------------
// Bluetooth Report 0x31 / 0x01 Decoder
// -------------------------------------------------------------

static void decode_dualsense_bt_report(BtDevice* dev, const uint8_t* report, size_t length) {
    static const uint32_t dpad_map[9] = {
        DS4_BUTTON_DPAD_UP,
        DS4_BUTTON_DPAD_UP | DS4_BUTTON_DPAD_RIGHT,
        DS4_BUTTON_DPAD_RIGHT,
        DS4_BUTTON_DPAD_DOWN | DS4_BUTTON_DPAD_RIGHT,
        DS4_BUTTON_DPAD_DOWN,
        DS4_BUTTON_DPAD_DOWN | DS4_BUTTON_DPAD_LEFT,
        DS4_BUTTON_DPAD_LEFT,
        DS4_BUTTON_DPAD_UP | DS4_BUTTON_DPAD_LEFT,
        0
    };

    if (!dev || !report) return;

    uint8_t simple[10] = {0};
    const uint8_t* data = NULL;

    dev->last_drop_len = (uint8_t)(length > 255 ? 255 : length);
    dev->last_drop_id = report[0];

    if (report[0] == 0x01 && length >= 9) {
        // Remap simple report (including 78-byte padded 0x01 on FW 14.00+) to match extended payload indices
        for (unsigned i = 0; i < 4; ++i) simple[i] = report[i + 1];
        if (length >= 10) {
            simple[4] = report[8];       // L2 analog trigger
            simple[5] = report[9];       // R2 analog trigger
        } else {
            simple[4] = (report[6] & 0x04) ? 255 : 0; // L2 digital trigger fallback
            simple[5] = (report[6] & 0x08) ? 255 : 0; // R2 digital trigger fallback
        }
        simple[7] = report[5];       // D-Pad + Face buttons
        simple[8] = report[6];       // Bumpers, triggers, options, L3, R3
        simple[9] = report[7] & 7;   // PS, touchpad and mute buttons (bit 2 is Mute)
        data = simple;
        if (dev->extended_mode) {
            dev->extended_mode = false;
            if (dev->connected) bt_write_status_file();
        }
    } else if (length == 78 && report[0] == 0x31) {
        // Extended 78-byte Bluetooth report with CRC32
        uint32_t expected_crc = (uint32_t)report[74] |
                                ((uint32_t)report[75] << 8) |
                                ((uint32_t)report[76] << 16) |
                                ((uint32_t)report[77] << 24);
        uint32_t computed_crc = bt_calc_crc32(0xA1, report, 74);
        if (computed_crc != expected_crc) {
            if (dev->decode_drops < 5 || (dev->decode_drops % 250 == 0)) {
                daemon_log(LOG_LEVEL_WARN, "DualSense BT (0x%llX): CRC mismatch on 0x31 (calc=0x%08X, exp=0x%08X, drops=%u)",
                           (unsigned long long)dev->address, computed_crc, expected_crc, dev->decode_drops);
            }
            dev->decode_drops++;
            return; // CRC mismatch: corrupted Bluetooth packet
        }
        data = report + 2; // Data payload begins at offset 2
        if (!dev->extended_mode) {
            dev->extended_mode = true;
            if (dev->connected) {
                bt_write_status_file();
            }
        }
    } else {
        if (dev->decode_drops < 5 || (dev->decode_drops % 250 == 0)) {
            daemon_log(LOG_LEVEL_WARN, "DualSense BT (0x%llX): unexpected packet (len=%zu, id=0x%02X, drops=%u)",
                       (unsigned long long)dev->address, length, report[0], dev->decode_drops);
        }
        dev->decode_drops++;
        return;
    }

    if (!data) return;

    unsigned direction = data[7] & 0x0F;
    if (direction > 8) {
        if (dev->decode_drops < 5 || (dev->decode_drops % 250 == 0)) {
            daemon_log(LOG_LEVEL_WARN, "DualSense BT (0x%llX): invalid dpad direction=%u (drops=%u)",
                       (unsigned long long)dev->address, direction, dev->decode_drops);
        }
        dev->decode_drops++;
        return;
    }

    if (!dev->connected) {
        if (dev->vpad_slot >= 0) {
            // Ensure reconnecting devices always open a fresh virtual DS4 -> triggers profile picker
            daemon_log(LOG_LEVEL_INFO, "DualSense BT 0x%llX: closing previous Slot %d so reconnect prompts for user profile",
                       (unsigned long long)dev->address, dev->vpad_slot);
            vpad_slot_close(dev->vpad_slot);
            dev->vpad_slot = -1;
        }
        dev->last_input_time = daemon_sys_time_us();
        dev->last_keepalive_seen_us = dev->last_input_time;

        int open_rc = vpad_slot_open_dev(VPAD_SOURCE_BT, dev->address, &dev->vpad_slot);
        if (open_rc != 0 || dev->vpad_slot < 0) {
            if (open_rc != -16) {
                daemon_log(LOG_LEVEL_WARN, "DualSense BT 0x%llX: no virtual pad slot available (rc=%d)",
                           (unsigned long long)dev->address, open_rc);
            }
            dev->vpad_slot = -1;
            return;
        }
        dev->connected = true;
        dev->away_since = 0;
        dev->last_calibration_attempt = daemon_sys_time_us();
        dev->capacity_attempts = 0;
        int slot_num = vpad_get_assigned_slot_num(dev->vpad_slot);
        if (!vpad_slot_is_copilot(dev->vpad_slot)) {
            daemon_notify_icon("ps5", "MorylePad: DualSense Connected (Select Profile)");
        }
        daemon_log(LOG_LEVEL_INFO, "controller_connected: DualSense BT 0x%llX (Slot %d, Player %d, copilot=%d)",
                   (unsigned long long)dev->address, dev->vpad_slot, slot_num,
                   vpad_slot_is_copilot(dev->vpad_slot) ? 1 : 0);

        if (g_daemon_config.dualsense_bt_mode == 1) {
            int cap_rc = apply_controller_capacity(dev, 0);
            dev->capacity_attempts = 1;
            dev->last_capacity_attempt = daemon_sys_time_us();
            if (cap_rc == 0) {
                daemon_log(LOG_LEVEL_INFO, "DualSense BT (0x%llX): kernel link capacity patched to 78 bytes (orig=%u)",
                           (unsigned long long)dev->address, dev->original_capacity);
            } else {
                if (cap_rc == -1) {
                    dev->capacity_unsupported = true;
                }
                daemon_log(LOG_LEVEL_INFO, "DualSense BT (0x%llX): kernel link capacity patch pending/unavailable (rc=%d, stage=%u, cands=%u, mac=%u)",
                           (unsigned long long)dev->address, cap_rc, s_last_cap_stage, s_last_cap_cands, s_last_cap_mac_hits);
            }
        } else {
            dev->capacity_patched = false;
            daemon_log(LOG_LEVEL_INFO, "DualSense BT (0x%llX): operating in safe 10-byte report mode (dualsense_bt_mode=0)",
                       (unsigned long long)dev->address);
        }
        usb_driver_load_remap_for_bt();
        bt_write_status_file();
    }

    uint64_t now_cap = daemon_sys_time_us();
    if (dev->connected && g_daemon_config.dualsense_bt_mode == 1 &&
        !dev->capacity_patched && !dev->capacity_unsupported &&
        (dev->last_capacity_attempt == 0 || (now_cap - dev->last_capacity_attempt) >= 1000000ULL)) {
        dev->last_capacity_attempt = now_cap;
        dev->capacity_attempts++;
        int cap_rc = apply_controller_capacity(dev, 0);
        if (cap_rc == 0) {
            daemon_log(LOG_LEVEL_INFO, "DualSense BT (0x%llX): kernel link capacity re-patched to 78 bytes (orig=%u)",
                       (unsigned long long)dev->address, dev->original_capacity);
            bt_write_status_file();
        } else if (cap_rc == -1 || dev->capacity_attempts >= 12) {
            dev->capacity_unsupported = true;
            daemon_log(LOG_LEVEL_INFO, "DualSense BT (0x%llX): operating in safe 0x01 mode after %u attempts (rc=%d, stage=%u, cands=%u, mac=%u)",
                       (unsigned long long)dev->address, dev->capacity_attempts, cap_rc,
                       s_last_cap_stage, s_last_cap_cands, s_last_cap_mac_hits);
            bt_write_status_file();
        }
    }

    dev->last_input_time = daemon_sys_time_us();
    dev->last_keepalive_seen_us = dev->last_input_time;
    dev->last_l2 = data[4];
    dev->last_r2 = data[5];

    OrbisPadData ds4;
    memset(&ds4, 0, sizeof(ds4));

    // Analog Sticks
    uint8_t lx = data[0];
    uint8_t ly = data[1];
    uint8_t rx = data[2];
    uint8_t ry = data[3];
    if (g_daemon_config.stick_deadzone > 0) {
        lx = translator_apply_deadzone(lx, g_daemon_config.stick_deadzone);
        ly = translator_apply_deadzone(ly, g_daemon_config.stick_deadzone);
        rx = translator_apply_deadzone(rx, g_daemon_config.stick_deadzone);
        ry = translator_apply_deadzone(ry, g_daemon_config.stick_deadzone);
    }
    ds4.leftStick.x  = lx;
    ds4.leftStick.y  = ly;
    ds4.rightStick.x = rx;
    ds4.rightStick.y = ry;

    // Analog Triggers
    if (g_daemon_config.swap_triggers_bumpers) {
        ds4.analogButtons.l2 = (data[8] & 0x01) ? 255 : 0;
        ds4.analogButtons.r2 = (data[8] & 0x02) ? 255 : 0;
    } else {
        ds4.analogButtons.l2 = data[4];
        ds4.analogButtons.r2 = data[5];
    }

    // D-Pad
    ds4.buttons = dpad_map[direction];

    // Face Buttons
    if (data[7] & 0x10) ds4.buttons |= DS4_BUTTON_SQUARE;
    if (data[7] & 0x20) ds4.buttons |= DS4_BUTTON_CROSS;
    if (data[7] & 0x40) ds4.buttons |= DS4_BUTTON_CIRCLE;
    if (data[7] & 0x80) ds4.buttons |= DS4_BUTTON_TRIANGLE;

    // Bumpers, Triggers & Stick Clicks
    if (g_daemon_config.swap_triggers_bumpers) {
        if (data[8] & 0x01) ds4.buttons |= DS4_BUTTON_L2;
        if (data[8] & 0x02) ds4.buttons |= DS4_BUTTON_R2;
        if ((data[8] & 0x04) || data[4] >= g_daemon_config.trigger_threshold) ds4.buttons |= DS4_BUTTON_L1;
        if ((data[8] & 0x08) || data[5] >= g_daemon_config.trigger_threshold) ds4.buttons |= DS4_BUTTON_R1;
    } else {
        if (data[8] & 0x01) ds4.buttons |= DS4_BUTTON_L1;
        if (data[8] & 0x02) ds4.buttons |= DS4_BUTTON_R1;
        if ((data[8] & 0x04) || data[4] >= g_daemon_config.trigger_threshold) ds4.buttons |= DS4_BUTTON_L2;
        if ((data[8] & 0x08) || data[5] >= g_daemon_config.trigger_threshold) ds4.buttons |= DS4_BUTTON_R2;
    }
    if (data[8] & 0x10) ds4.buttons |= DS4_BUTTON_SHARE;   // Create
    if (data[8] & 0x20) ds4.buttons |= DS4_BUTTON_OPTIONS; // Options
    if (data[8] & 0x40) ds4.buttons |= DS4_BUTTON_L3;
    if (data[8] & 0x80) ds4.buttons |= DS4_BUTTON_R3;

    // System Buttons
    if (data[9] & 0x01) ds4.buttons |= DS4_BUTTON_PS;
    if (data[9] & 0x02) ds4.buttons |= DS4_BUTTON_TOUCHPAD;

    // DualSense Mute Button (bit 2 of data[9])
    if (g_daemon_config.dualsense_mute_action == 1 && (data[9] & 0x04)) {
        ds4.buttons |= DS4_BUTTON_TOUCHPAD;
    }

    // Co-Pilot Target Switch Hotkey (L3 + R3 + Options) when controller >4 is sharing Player 1..4
    if (dev->vpad_slot >= 0 && vpad_slot_is_copilot(dev->vpad_slot)) {
        const uint32_t cp_combo = DS4_BUTTON_L3 | DS4_BUTTON_R3 | DS4_BUTTON_OPTIONS;
        if ((ds4.buttons & cp_combo) == cp_combo) {
            if (!dev->copilot_combo_latched) {
                dev->copilot_combo_latched = true;
                vpad_cycle_copilot_target(dev->vpad_slot);
            }
            ds4.buttons &= ~cp_combo;
        } else {
            dev->copilot_combo_latched = false;
        }
    } else {
        dev->copilot_combo_latched = false;
    }

    // Apply per-controller custom button remap rules (054C_0CE6.ini / 054C_0DF2.ini)
    usb_driver_apply_bt_remap(&ds4);

    // Universal Shortcuts & Deferred Share / De-ghosting for DualSense BT (Issues #82, #83, #88, #89, #100)
    int combo_mod = g_daemon_config.touchpad_combo_modifier;
    uint16_t synth_touch_x = 0;
    uint16_t synth_touch_y = 0;
    bool synth_touch_active = false;
    uint64_t now_combo = dev->last_input_time;

    if (combo_mod == CONFIG_COMBO_MOD_DISABLED) {
        dev->share_combo_active = false;
        dev->share_was_down = false;
        dev->share_hold_forwarded = false;
        dev->share_tap_until_us = 0;
    } else {
        uint32_t mod_bit = (combo_mod == CONFIG_COMBO_MOD_L3) ? DS4_BUTTON_L3 : DS4_BUTTON_SHARE;
        bool mod_phys_down = (ds4.buttons & mod_bit) != 0;

        if (combo_mod == CONFIG_COMBO_MOD_SHARE) {
            if (mod_phys_down && !dev->share_was_down) {
                dev->share_was_down = true;
                dev->share_down_since_us = now_combo;
                dev->share_combo_active = false;
                dev->share_hold_forwarded = false;
                dev->share_tap_until_us = 0;
            } else if (!mod_phys_down && dev->share_was_down) {
                dev->share_was_down = false;
                if (!dev->share_combo_active && !dev->share_hold_forwarded) {
                    dev->share_tap_until_us = now_combo + 80000ULL;
                }
                dev->share_combo_active = false;
                dev->share_hold_forwarded = false;
            }
        } else {
            dev->share_was_down = false;
            dev->share_hold_forwarded = false;
            dev->share_tap_until_us = 0;
        }

        if (mod_phys_down) {
            bool eval_combos = (combo_mod == CONFIG_COMBO_MOD_L3) || !dev->share_hold_forwarded;
            bool combo_matched = false;
            if (eval_combos) {
                int rx_delta = (int)ds4.rightStick.x - 128;
                int ry_delta = (int)ds4.rightStick.y - 128;

                // 1. Modifier + Options -> Center Touchpad Click
                if (ds4.buttons & DS4_BUTTON_OPTIONS) {
                    ds4.buttons &= ~(mod_bit | DS4_BUTTON_OPTIONS);
                    ds4.buttons |= DS4_BUTTON_TOUCHPAD;
                    synth_touch_x = 960;
                    synth_touch_y = 470;
                    synth_touch_active = true;
                    combo_matched = true;
                }
                // 2. Modifier + D-Pad Up -> Center Touchpad Click
                else if (ds4.buttons & DS4_BUTTON_DPAD_UP) {
                    ds4.buttons &= ~(mod_bit | DS4_BUTTON_DPAD_UP);
                    ds4.buttons |= DS4_BUTTON_TOUCHPAD;
                    synth_touch_x = 960;
                    synth_touch_y = 470;
                    synth_touch_active = true;
                    combo_matched = true;
                }
                // 3. Modifier + L1 or D-Pad Left -> Left Touchpad Click (Issue #89)
                else if (ds4.buttons & (DS4_BUTTON_L1 | DS4_BUTTON_DPAD_LEFT)) {
                    ds4.buttons &= ~(mod_bit | DS4_BUTTON_L1 | DS4_BUTTON_DPAD_LEFT);
                    ds4.buttons |= DS4_BUTTON_TOUCHPAD;
                    synth_touch_x = 400;
                    synth_touch_y = 470;
                    synth_touch_active = true;
                    combo_matched = true;
                }
                // 4. Modifier + R1 or D-Pad Right -> Right Touchpad Click (Issue #89)
                else if (ds4.buttons & (DS4_BUTTON_R1 | DS4_BUTTON_DPAD_RIGHT)) {
                    ds4.buttons &= ~(mod_bit | DS4_BUTTON_R1 | DS4_BUTTON_DPAD_RIGHT);
                    ds4.buttons |= DS4_BUTTON_TOUCHPAD;
                    synth_touch_x = 1520;
                    synth_touch_y = 470;
                    synth_touch_active = true;
                    combo_matched = true;
                }
                // 5. Modifier + D-Pad Down -> PS Button
                else if (ds4.buttons & DS4_BUTTON_DPAD_DOWN) {
                    ds4.buttons &= ~(mod_bit | DS4_BUTTON_DPAD_DOWN);
                    ds4.buttons |= DS4_BUTTON_PS;
                    combo_matched = true;
                }
                // 6. Modifier + Right Stick -> Directional Capacitive Touchpad Swipe (Issues #82, #83, #88)
                else if (rx_delta > 45 || rx_delta < -45 || ry_delta > 45 || ry_delta < -45) {
                    ds4.buttons &= ~mod_bit;
                    ds4.rightStick.x = 128;
                    ds4.rightStick.y = 128;
                    uint32_t phase = (uint32_t)((dev->last_input_time / 1000ULL) % 180ULL);
                    int abs_rx = rx_delta < 0 ? -rx_delta : rx_delta;
                    int abs_ry = ry_delta < 0 ? -ry_delta : ry_delta;
                    if (abs_rx >= abs_ry) {
                        synth_touch_y = 470;
                        if (rx_delta > 0) {
                            synth_touch_x = (uint16_t)(360 + (phase * 1200) / 180);
                        } else {
                            synth_touch_x = (uint16_t)(1560 - (phase * 1200) / 180);
                        }
                    } else {
                        synth_touch_x = 960;
                        if (ry_delta > 0) {
                            synth_touch_y = (uint16_t)(170 + (phase * 600) / 180);
                        } else {
                            synth_touch_y = (uint16_t)(770 - (phase * 600) / 180);
                        }
                    }
                    synth_touch_active = true;
                    combo_matched = true;
                }
            }

            if (combo_matched) {
                dev->share_combo_active = true;
            } else if (dev->share_combo_active) {
                // Asynchronous release de-ghosting
                ds4.buttons &= ~mod_bit;
            } else if (combo_mod == CONFIG_COMBO_MOD_SHARE && !dev->share_hold_forwarded) {
                if ((now_combo - dev->share_down_since_us) >= 600000ULL) {
                    dev->share_hold_forwarded = true;
                } else {
                    ds4.buttons &= ~DS4_BUTTON_SHARE;
                }
            }
        } else {
            dev->share_combo_active = false;
            if (combo_mod == CONFIG_COMBO_MOD_SHARE && dev->share_tap_until_us != 0) {
                if (now_combo < dev->share_tap_until_us) {
                    ds4.buttons |= DS4_BUTTON_SHARE;
                } else {
                    dev->share_tap_until_us = 0;
                }
            }
        }
    }

    ds4.connected = 1;
    ds4.timestamp = dev->last_input_time;

    if (dev->extended_mode) {
        // Battery status & level from report 0x31 (data[52])
        uint8_t raw_battery = data[52] & 0x0F;
        uint8_t battery_status = (data[52] >> 4) & 0x0F;
        uint8_t battery_pct = (battery_status == 2) ? 100 : (raw_battery < 10 ? (raw_battery * 10 + 5) : 100);

        dev->battery_pct = battery_pct;
        dev->battery_status = battery_status;

        // Debounced low-battery notification (Issue #78 & #73):
        // Require at least 20 consecutive discharging (status == 0) reports with battery_pct <= 15%
        // before emitting a single notification, and reset only when charging/full or >= 30%.
        if (battery_status == 0 && battery_pct > 0 && battery_pct <= 15) {
            if (dev->low_battery_samples < 1000) {
                dev->low_battery_samples++;
            }
            if (dev->low_battery_samples >= 20 && !dev->low_battery_notified) {
                dev->low_battery_notified = true;
                int slot_num = dev->vpad_slot >= 0 ? vpad_get_assigned_slot_num(dev->vpad_slot) : 1;
                daemon_notify("MRL Pad's: DualSense (Player %d) Low Battery (%d%%)", slot_num, battery_pct);
            }
        } else if (battery_status == 1 || battery_status == 2 || battery_pct >= 30) {
            dev->low_battery_samples = 0;
            dev->low_battery_notified = false;
        }

        bool batt_changed = ((int)battery_pct != dev->last_logged_battery_pct ||
                             battery_status != dev->last_logged_battery_status);
        if (batt_changed) {
            dev->last_logged_battery_pct = (int)battery_pct;
            dev->last_logged_battery_status = battery_status;
            dev->last_status_write_us = dev->last_input_time;
            bt_write_status_file();
            daemon_log(LOG_LEVEL_INFO, "DualSense BT 0x%llX Battery: %d%% (status=%s)",
                       (unsigned long long)dev->address,
                       battery_pct,
                       battery_status == 1 ? "Charging" : (battery_status == 2 ? "Full" : "Discharging"));
        } else if (dev->last_status_write_us == 0 ||
                   (dev->last_input_time - dev->last_status_write_us) >= 30000000ULL) {
            dev->last_status_write_us = dev->last_input_time;
            bt_write_status_file();
        }

        float dt = 0.0f;
        if (dev->last_motion_time > 0 && dev->last_input_time > dev->last_motion_time) {
            dt = (float)(dev->last_input_time - dev->last_motion_time) / 1000000.0f;
        }
        dev->last_motion_time = dev->last_input_time;

        extended_sample(dev, &ds4, report, dt);
    } else {
        ds4.quat.w = 1.0f;
    }

    if (synth_touch_active && ds4.touch.fingers == 0) {
        ds4.touch.fingers = 1;
        ds4.touch.touch[0].finger = 1;
        ds4.touch.touch[0].x = synth_touch_x;
        ds4.touch.touch[0].y = synth_touch_y;
    }

    dev->last_pad_data = ds4;

    // Quick Menu Battery Popup: PS4 SceShellUI only renders native battery bars for kernel /dev/hid DS4s,
    // so holding the PS button (>= 450ms to open Quick Menu) displays an instant non-intrusive PS4 toast
    // showing the live DualSense battery percentage & charging status right inside Quick Menu!
    if (g_daemon_config.quick_menu_battery && (ds4.buttons & DS4_BUTTON_PS)) {
        uint64_t now_ps = dev->last_input_time;
        if (dev->ps_down_since_us == 0) {
            dev->ps_down_since_us = now_ps;
            dev->ps_quickmenu_notified = false;
        } else if (!dev->ps_quickmenu_notified && (now_ps - dev->ps_down_since_us) >= 450000ULL) {
            dev->ps_quickmenu_notified = true;
            if (dev->last_qm_notify_us == 0 || (now_ps - dev->last_qm_notify_us) >= 6000000ULL) {
                dev->last_qm_notify_us = now_ps;
                char msg[256];
                int off = snprintf(msg, sizeof(msg), "MRL Pad's Battery:");
                int shown = 0;
                for (int j = 0; j < BT_MAX_DEVICES && off < (int)sizeof(msg) - 48; ++j) {
                    if (!s_devices[j].connected || !s_devices[j].extended_mode) continue;
                    int snum = (s_devices[j].vpad_slot >= 0) ? vpad_get_assigned_slot_num(s_devices[j].vpad_slot) : (j + 1);
                    const char* cp = (s_devices[j].vpad_slot >= 0 && vpad_slot_is_copilot(s_devices[j].vpad_slot)) ? "[Co]" : "";
                    const char* tag = (s_devices[j].battery_status == 1) ? " (Chg)"
                                    : (s_devices[j].battery_status == 2 ? " (Full)" : "");
                    off += snprintf(msg + off, sizeof(msg) - off, "%s P%d%s %d%%%s",
                                    shown > 0 ? " |" : "", snum, cp, s_devices[j].battery_pct, tag);
                    shown++;
                }
                UsbDualSenseEntry usb_ds[6];
                int usb_ds_cnt = usb_driver_get_dualsense_entries(usb_ds, 6);
                for (int u = 0; u < usb_ds_cnt && off < (int)sizeof(msg) - 48; ++u) {
                    const char* cp = usb_ds[u].is_copilot ? "[Co]" : "";
                    const char* tag = usb_ds[u].battery_charging ? " (Chg)" : " (USB)";
                    off += snprintf(msg + off, sizeof(msg) - off, "%s P%d%s %d%%%s",
                                    shown > 0 ? " |" : "", usb_ds[u].player_slot, cp, usb_ds[u].battery_pct, tag);
                    shown++;
                }
                if (shown > 0) {
                    daemon_log(LOG_LEVEL_INFO, "Quick Menu Battery Toast: %s", msg);
                    daemon_kernel_notify(msg);
                }
            }
        }
    } else if (!(ds4.buttons & DS4_BUTTON_PS)) {
        dev->ps_down_since_us = 0;
        dev->ps_quickmenu_notified = false;
    }

    // Send translated controller packet to Virtual DualShock 4
    if (dev->vpad_slot >= 0) {
        if (vpad_send_data_slot(dev->vpad_slot, &ds4) == -2) {
            dev->vpad_slot = -1;
            dev->connected = false;
        }
    }
}

static void bt_check_timeouts(void) {
    uint64_t now = daemon_sys_time_us();

    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        BtDevice *dev = &s_devices[i];
        if (!dev->address) continue;

        if (!dev->connected) {
            if (now - dev->last_input_time > BT_DISCONNECT_TIMEOUT_US) {
                daemon_log(LOG_LEVEL_INFO, "DualSense BT: dropping silent device 0x%llX (entry %d)",
                           (unsigned long long)dev->address, i);
                bt_dev_release(dev);
            }
            continue;
        }

        if (now - dev->last_input_time <= BT_DISCONNECT_TIMEOUT_US) continue;
        /*
         * An untouched pad still answers ioctl 0x80206233 with > 0, and so does
         * one whose packets are arriving but failing CRC. last_input_time only
         * advances when the decoder accepts a packet, so without this net a run
         * of CRC drops in 78-byte extended mode reads as a silent controller:
         * the device gets released, the slot is closed, and the user is thrown
         * back to the profile picker while the pad is still transmitting. The
         * check used to be limited to 0x01 safe mode, which is the one mode
         * where CRC drops cannot happen.
         */
        if (dev->last_ioctl_rc > 0 &&
            (now - dev->last_keepalive_seen_us) <= BT_DISCONNECT_TIMEOUT_US) {
            continue;
        }

        int player = dev->vpad_slot >= 0 ? vpad_get_assigned_slot_num(dev->vpad_slot) : 0;
        daemon_log(LOG_LEVEL_INFO,
                   "controller_disconnected: DualSense BT 0x%llX disconnected (Slot %d, Player %d, last_ev=0x%02X, last_rc=%ld, ext=%d)",
                   (unsigned long long)dev->address, dev->vpad_slot, player,
                   dev->last_ev_type, dev->last_ioctl_rc, dev->extended_mode ? 1 : 0);
        bt_dev_release(dev);
        daemon_notify_icon("ps5", "MRL Pad's: DualSense (Player %d) Disconnected", player);
        bt_write_status_file();
    }
}

// -------------------------------------------------------------
// Non-Blocking Polling Step (250 Hz Daemon Loop)
// -------------------------------------------------------------

void bt_driver_poll_step(void) {
    if (!s_bt_running || s_bt_fd < 0 || s_bt_queue < 0) return;

    uint64_t now_us = daemon_sys_time_us();
    static uint64_t s_last_poll_step_us = 0;
    if (s_last_poll_step_us != 0 && (now_us - s_last_poll_step_us) > 15000000ULL) {
        daemon_log(LOG_LEVEL_INFO, "DualSense BT: system resume from Rest Mode detected (gap=%llu ms) — reinitializing /dev/bt",
                   (unsigned long long)((now_us - s_last_poll_step_us) / 1000ULL));
        s_last_poll_step_us = now_us;
        bt_driver_shutdown();
        bt_driver_init();
        return;
    }
    s_last_poll_step_us = now_us;

    bt_check_timeouts();

    // Retry /dev/bt (VID, PID) slot registration every 2s while additional BT DualSense slots remain
    int wanted_edge_slots = g_daemon_config.dualsense_edge_slot ? 2 : 0;
    int wanted_bt_slots = BT_MAX_DEVICES - (g_daemon_config.dualsense_edge_slot ? s_bt_edge_reg_count : 0);
    if ((s_bt_reg_count < wanted_bt_slots || s_bt_edge_reg_count < wanted_edge_slots) &&
        (s_last_reg_retry_us == 0 || (now_us - s_last_reg_retry_us) >= 2000000ULL)) {
        s_last_reg_retry_us = now_us;
        bt_ensure_registrations(false);
    }

    // Feature Report 0x05 request for factory IMU calibration and 0x01 -> 0x31 extended mode switch
    // Strictly gated on dev->capacity_patched (AGENTS.md Section 2.1 & 2.3), with 3s retry if 0x31 never arrived.
    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        BtDevice *dev = &s_devices[i];
        if (dev->calibration_requested && !dev->calibration_valid && !dev->extended_mode &&
            (now_us - dev->last_calibration_attempt >= 3000000ULL)) {
            dev->calibration_requested = false;
        }
        if (g_daemon_config.dualsense_bt_mode == 1 && dev->connected && dev->address &&
            dev->capacity_patched && !dev->calibration_requested &&
            (now_us - dev->last_calibration_attempt >= 1000000ULL)) {
            dev->last_calibration_attempt = now_us;
            struct {
                uint64_t address;
                uint8_t  report_id;
                uint8_t  reserved[7];
            } feature = { dev->address, 5, {0} };
            long rc = daemon_syscall(SYS_IOCTL, s_bt_fd, 0x8010622FUL, (long)&feature);
            if (rc == 0) {
                dev->calibration_requested = true;
                daemon_log(LOG_LEVEL_INFO, "DualSense BT (0x%llX): requested IMU factory calibration (Feature Report 0x05)",
                           (unsigned long long)dev->address);
            }
        }
    }

    // Periodic Bluetooth output report heartbeat (20ms init, 50ms in animated FX modes, reactive in Trigger mode, 2500ms static)
    // Strictly gated on devices where controller_capacity (78-byte output report size) is active.
    int cur_lb_mode = g_daemon_config.dualsense_lightbar_mode;
    bool animated_mode = (cur_lb_mode == 2 || cur_lb_mode == 3 || cur_lb_mode == 4 || cur_lb_mode == 7);
    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        BtDevice *dev = &s_devices[i];
        if (g_daemon_config.dualsense_bt_mode == 1 && dev->connected && dev->address && dev->capacity_patched && !dev->output_unsupported) {
            bool dev_animated = animated_mode || (cur_lb_mode == 5 && dev->battery_status == 1);
            bool trig_changed = (cur_lb_mode == 6) &&
                                ((dev->last_l2 > dev->last_sent_l2 ? dev->last_l2 - dev->last_sent_l2 : dev->last_sent_l2 - dev->last_l2) >= 8 ||
                                 (dev->last_r2 > dev->last_sent_r2 ? dev->last_r2 - dev->last_sent_r2 : dev->last_sent_r2 - dev->last_r2) >= 8);
            uint64_t interval = !dev->initialized_output
                ? 20000ULL
                : (dev_animated ? 50000ULL : (trig_changed ? 30000ULL : 2500000ULL));
            if (now_us - dev->last_output_time >= interval) {
                dev->last_sent_l2 = dev->last_l2;
                dev->last_sent_r2 = dev->last_r2;
                bt_send_rumble_dev(dev, dev->last_large, dev->last_small, dev->last_color);
            }
        }
    }

    // Continuous Virtual DS4 keep-alive feed while connected:
    // Avoid zeroing held inputs in 0x01 mode while /dev/bt still reports a live packet stream.
    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        BtDevice *dev = &s_devices[i];
        if (dev->vpad_slot >= 0 && dev->connected) {
            bool wipe_stale = (dev->extended_mode && (now_us - dev->last_input_time > 500000ULL)) ||
                              (!dev->extended_mode && dev->last_ioctl_rc <= 0 && (now_us - dev->last_input_time > 500000ULL));
            if (wipe_stale) {
                dev->last_pad_data.buttons = 0;
                dev->last_pad_data.leftStick.x = 128;
                dev->last_pad_data.leftStick.y = 128;
                dev->last_pad_data.rightStick.x = 128;
                dev->last_pad_data.rightStick.y = 128;
                dev->last_pad_data.analogButtons.l2 = 0;
                dev->last_pad_data.analogButtons.r2 = 0;
                memset(&dev->last_pad_data.touch, 0, sizeof(dev->last_pad_data.touch));
                dev->last_pad_data.acell.x = 0.0f;
                dev->last_pad_data.acell.y = 0.0f;
                dev->last_pad_data.acell.z = 0.0f;
                dev->last_pad_data.vel.x = 0.0f;
                dev->last_pad_data.vel.y = 0.0f;
                dev->last_pad_data.vel.z = 1.0f;
            }
            dev->last_pad_data.connected = 1;
            dev->last_pad_data.timestamp = now_us;

            if (dev->connected && g_daemon_config.touchpad_combo_modifier == CONFIG_COMBO_MOD_SHARE) {
                if (dev->share_tap_until_us != 0) {
                    if (now_us < dev->share_tap_until_us) {
                        dev->last_pad_data.buttons |= DS4_BUTTON_SHARE;
                    } else {
                        dev->share_tap_until_us = 0;
                        dev->last_pad_data.buttons &= ~DS4_BUTTON_SHARE;
                    }
                } else if (dev->share_was_down && !dev->share_combo_active) {
                    if (dev->share_hold_forwarded || (now_us - dev->share_down_since_us) >= 600000ULL) {
                        dev->share_hold_forwarded = true;
                        dev->last_pad_data.buttons |= DS4_BUTTON_SHARE;
                    }
                }
            }

            vpad_send_data_slot(dev->vpad_slot, &dev->last_pad_data);
        }
    }

    struct {
        long seconds;
        long nanoseconds;
    } timeout = { 0, 0 };

    struct {
        uint64_t ident;
        short    filter;
        uint16_t flags;
        uint32_t fflags;
        long     data;
        void*    udata;
    } event;

    long ready = daemon_sys_call6(SYS_KEVENT, s_bt_queue, 0, 0, (long)&event, 1, (long)&timeout);
    if (ready < 0 && ready != -4 /* -EINTR */) {
        daemon_log(LOG_LEVEL_WARN, "DualSense BT: kevent returned %ld — reinitializing /dev/bt after Rest Mode / reset", ready);
        bt_driver_shutdown();
        bt_driver_init();
        return;
    }
    if (ready > 0) {
        for (int rb = 0; rb < 4; ++rb) {
            uint8_t buffer[256];
            long count = daemon_sys_read(s_bt_fd, buffer, sizeof(buffer));
            if (count < 0 && count != -35 /* -EAGAIN */ && count != -4 /* -EINTR */) {
                daemon_log(LOG_LEVEL_WARN, "DualSense BT: /dev/bt read returned %ld — reinitializing Bluetooth subsystem", count);
                bt_driver_shutdown();
                bt_driver_init();
                return;
            }
            if (count <= 0) break;
            if (count <= (long)sizeof(buffer)) {
                for (long pos = 0; pos + 16 <= count; pos += 16) {
                    uint8_t ev_type = buffer[pos];
                    if (ev_type < 0x18 || ev_type > 0x20) continue;

                    uint64_t address = 0;
                    for (unsigned i = 0; i < 8; ++i) {
                        address |= ((uint64_t)buffer[pos + 8 + i]) << (8 * i);
                    }

                    if (ev_type == 0x18 || ev_type == 0x19) {
                        daemon_log(LOG_LEVEL_INFO, "DualSense BT (0x%llX): kernel connect event (ev_type=0x%02X)",
                                   (unsigned long long)address, ev_type);
                        bt_ensure_registrations(false);
                        BtDevice *existing = bt_dev_find(address);
                        if (existing) {
                            if (existing->vpad_slot >= 0) {
                                daemon_log(LOG_LEVEL_INFO, "DualSense BT (0x%llX): releasing previous virtual pad Slot %d on reconnect event",
                                           (unsigned long long)address, existing->vpad_slot);
                                bt_dev_release(existing);
                                bt_write_status_file();
                            } else {
                                existing->calibration_requested = false;
                                existing->calibration_valid = false;
                                existing->extended_mode = false;
                                existing->initialized_output = false;
                                existing->capacity_patched = false;
                                existing->capacity_unsupported = false;
                                existing->last_capacity_attempt = 0;
                                existing->last_calibration_attempt = 0;
                                existing->output_errors = 0;
                                existing->output_unsupported = false;
                                existing->battery_pct = 0;
                                existing->battery_status = 0;
                                existing->last_raw_len = 0;
                                existing->last_input_time = daemon_sys_time_us();
                                existing->last_ev_type = ev_type;
                            }
                        }
                    }

                    for (int drain = 0; drain < 8; ++drain) {
                        uint8_t report[80];
                        memset(report, 0, sizeof(report));
                        struct {
                            uint64_t address;
                            void*    buffer;
                            uint64_t capacity;
                            uint64_t reserved;
                        } req = { address, report, sizeof(report), 0 };

                        long result = daemon_syscall(SYS_IOCTL, s_bt_fd, 0x80206233UL, (long)&req);
                        if (result <= 0 || result > (long)sizeof(report)) {
                            BtDevice *cur = bt_dev_find(address);
                            if (cur) {
                                cur->last_ev_type = ev_type;
                                if (drain == 0) cur->last_ioctl_rc = result;
                            }
                            break;
                        }

                        BtDevice* dev = bt_dev_acquire(address);
                        if (!dev) break;
                        dev->last_ev_type = ev_type;
                        dev->last_ioctl_rc = result;
                        // A packet arrived. That is proof the link is alive even
                        // if it fails CRC below and never reaches the decoder,
                        // which is the only place last_input_time advances.
                        dev->last_keepalive_seen_us = daemon_sys_time_us();

                        if (drain > 0 && dev->vpad_slot >= 0 && result == dev->last_raw_len &&
                            memcmp(report, dev->last_raw_report, (size_t)result) == 0) {
                            break;
                        }
                        memcpy(dev->last_raw_report, report, (size_t)result);
                        dev->last_raw_len = result;

                        if (result == 43 && report[0] == 41 && report[2] == 5) {
                            int rc = dualsense_calibration_bluetooth(report + 2, 41, &dev->calibration);
                            if (rc == 0) {
                                dev->calibration_valid = true;
                                daemon_log(LOG_LEVEL_INFO, "DualSense BT (0x%llX): factory calibration loaded",
                                           (unsigned long long)address);
                            } else {
                                daemon_log(LOG_LEVEL_WARN, "DualSense BT (0x%llX): calibration decode failed (rc=%d)",
                                           (unsigned long long)address, rc);
                            }
                        } else if (result >= 2 && result <= 80 && report[0] + 2 == result &&
                                   (report[1] == 0x1F || report[2] == 0x01 || report[2] == 0x31)) {
                            dev->reports_seen++;
                            if (dev->reports_seen <= 5) {
                                daemon_log(LOG_LEVEL_INFO, "DualSense BT (0x%llX): input packet #%u (res=%ld, id=0x%02X, len=%zu)",
                                           (unsigned long long)address, dev->reports_seen, result, (report + 2)[0], (size_t)(result - 2));
                            }
                            decode_dualsense_bt_report(dev, report + 2, (size_t)(result - 2));
                        } else {
                            static uint32_t s_kevent_drop_cnt = 0;
                            if (s_kevent_drop_cnt < 5 || (s_kevent_drop_cnt % 500 == 0)) {
                                daemon_log(LOG_LEVEL_INFO, "DualSense BT (0x%llX): kevent packet skipped (res=%ld, rep[0]=%u, rep[1]=0x%02X, rep[2]=0x%02X)",
                                           (unsigned long long)address, result, (unsigned)report[0], report[1], report[2]);
                            }
                            s_kevent_drop_cnt++;
                        }
                    }
                }
            }
            if (count < (long)sizeof(buffer)) break;
        }
    }

    // Fallback poll (AGENTS.md Section 2.3 & Issue #74):
    // Directly check ioctl 0x80206233UL for any known device that has been quiet for >= 16ms,
    // even when another DualSense controller triggered kevent during this tick.
    now_us = daemon_sys_time_us();
    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        BtDevice *dev = &s_devices[i];
        if (!dev->address || (now_us - dev->last_input_time < 16000ULL)) continue;

        uint8_t report[80];
        memset(report, 0, sizeof(report));
        struct {
            uint64_t address;
            void*    buffer;
            uint64_t capacity;
            uint64_t reserved;
        } req = { dev->address, report, sizeof(report), 0 };

        long result = daemon_syscall(SYS_IOCTL, s_bt_fd, 0x80206233UL, (long)&req);
        dev->last_ioctl_rc = result;
        if (result > 0 && result <= (long)sizeof(report)) {
            dev->last_keepalive_seen_us = now_us;
            if (dev->vpad_slot < 0 || result != dev->last_raw_len ||
                memcmp(report, dev->last_raw_report, (size_t)result) != 0) {
                memcpy(dev->last_raw_report, report, (size_t)result);
                dev->last_raw_len = result;
                if (result == 43 && report[0] == 41 && report[2] == 5) {
                    int rc = dualsense_calibration_bluetooth(report + 2, 41, &dev->calibration);
                    if (rc == 0) {
                        dev->calibration_valid = true;
                        daemon_log(LOG_LEVEL_INFO, "DualSense BT (0x%llX): factory calibration loaded",
                                   (unsigned long long)dev->address);
                    } else {
                        daemon_log(LOG_LEVEL_WARN, "DualSense BT (0x%llX): calibration decode failed (rc=%d)",
                                   (unsigned long long)dev->address, rc);
                    }
                } else if (result >= 2 && result <= 80 && report[0] + 2 == result &&
                           (report[1] == 0x1F || report[2] == 0x01 || report[2] == 0x31)) {
                    dev->reports_seen++;
                    if (dev->reports_seen <= 5) {
                        daemon_log(LOG_LEVEL_INFO, "DualSense BT (0x%llX): input packet #%u (res=%ld, id=0x%02X, len=%zu)",
                                   (unsigned long long)dev->address, dev->reports_seen, result, (report + 2)[0], (size_t)(result - 2));
                    }
                    decode_dualsense_bt_report(dev, report + 2, (size_t)(result - 2));
                } else {
                    static uint32_t s_fallback_drop_cnt = 0;
                    if (s_fallback_drop_cnt < 5 || (s_fallback_drop_cnt % 500 == 0)) {
                        daemon_log(LOG_LEVEL_INFO, "DualSense BT (0x%llX): fallback packet skipped (res=%ld, rep[0]=%u, rep[1]=0x%02X, rep[2]=0x%02X)",
                                   (unsigned long long)dev->address, result, (unsigned)report[0], report[1], report[2]);
                    }
                    s_fallback_drop_cnt++;
                }
            }
        }
    }
}

// -------------------------------------------------------------
// Public Subsystem API
// -------------------------------------------------------------

int bt_driver_init(void) {
    daemon_log(LOG_LEVEL_INFO, "Initializing DualSense Bluetooth Subsystem (up to %d controllers)...", BT_MAX_DEVICES);
    bt_devices_reset();

    // 1. Verify firmware version (sceKernelGetSystemSwVersion)
    struct {
        uint64_t size;
        char     text[28];
        uint32_t version;
    } sw_info = { .size = 40 };

    int (*get_sw_version)(void*) = NULL;
    int hKernel = daemon_kernel_get_handle();
    if (hKernel != 0) {
        daemon_sys_dlsym(hKernel, "sceKernelGetSystemSwVersion", (void**)&get_sw_version);
    }
    if (!get_sw_version) {
        daemon_syscall(591, 0x2001, (long)"sceKernelGetSystemSwVersion", (long)&get_sw_version);
    }

    if (get_sw_version) {
        int v_rc = get_sw_version(&sw_info);
        daemon_log(LOG_LEVEL_INFO, "resolve_version: rc=%d, firmware=0x%08X (%s)",
                   v_rc, sw_info.version, sw_info.text);
        if (v_rc == 0) {
            s_current_fw_bcd = (sw_info.version >> 16);
        }
    } else {
        daemon_log(LOG_LEVEL_WARN, "DualSense BT: sceKernelGetSystemSwVersion unresolved, defaulting to FW 0x1250 / dynamic.");
    }

    // FW Guard: DualSense Bluetooth stack and allowlist patches require FW 9.00 - 13.52.
    if (s_current_fw_bcd != 0 && s_current_fw_bcd < 0x0900) {
        daemon_log(LOG_LEVEL_INFO, "DualSense BT Subsystem skipped: FW 0x%04X < 0x0900 (BT requires FW 9.00+). USB controllers fully active.",
                   s_current_fw_bcd);
        s_bt_supported = false;
        return -1;
    }

    // 2. Open /dev/bt device node
    s_bt_fd = daemon_sys_open("/dev/bt", 2 /* O_RDWR */, 0);
    daemon_log(LOG_LEVEL_INFO, "open_hid (/dev/bt) = %d", s_bt_fd);
    if (s_bt_fd < 0) {
        daemon_log(LOG_LEVEL_WARN, "Failed to open /dev/bt (fd=%d)", s_bt_fd);
        return -2;
    }

    // 3. Create kqueue
    s_bt_queue = daemon_syscall(SYS_KQUEUE, 0, 0, 0);
    daemon_log(LOG_LEVEL_INFO, "kqueue = %d", s_bt_queue);
    if (s_bt_queue < 0) {
        daemon_sys_close(s_bt_fd);
        s_bt_fd = -1;
        return -3;
    }

    // 4. Watch EVFILT_READ on s_bt_fd via kevent
    struct {
        uint64_t ident;
        short    filter; // EVFILT_READ = -1
        uint16_t flags;  // EV_ADD = 1
        uint32_t fflags;
        long     data;
        void*    udata;
    } change = {
        (uint64_t)s_bt_fd, -1, 1, 0, 0, NULL
    };
    long kevent_rc = daemon_sys_call6(SYS_KEVENT, s_bt_queue, (long)&change, 1, 0, 0, 0);
    daemon_log(LOG_LEVEL_INFO, "watch_read = %ld", kevent_rc);
    if (kevent_rc != 0) {
        daemon_sys_close(s_bt_queue);
        s_bt_queue = -1;
        daemon_sys_close(s_bt_fd);
        s_bt_fd = -1;
        return -4;
    }

    // 5. Subscribe to Bluetooth controller read stream with mask
    uint64_t mask = 0x1FF000000UL;
    long sub_rc = daemon_sys_write(s_bt_fd, &mask, sizeof(mask));
    daemon_log(LOG_LEVEL_INFO, "subscribe = %ld (expected 8)", sub_rc);
    if (sub_rc != (long)sizeof(mask)) {
        daemon_sys_close(s_bt_queue);
        s_bt_queue = -1;
        daemon_sys_close(s_bt_fd);
        s_bt_fd = -1;
        return -5;
    }

    // 6. Apply temporary kernel allowlist patch (Ring 0)
    int patch_rc = apply_kernel_allowlist_patch(0 /* patch */, s_current_fw_bcd);
    if (patch_rc != 0) {
        daemon_log(LOG_LEVEL_WARN, "DualSense BT: Kernel allowlist patch failed or FW 0x%04X not supported (rc=%d)",
                   s_current_fw_bcd, patch_rc);
        daemon_sys_close(s_bt_queue);
        s_bt_queue = -1;
        daemon_sys_close(s_bt_fd);
        s_bt_fd = -1;
        s_bt_supported = false;
        return -6;
    }

    // 7. Register DualSense devices with Bluetooth driver (ioctl 0x8004622B)
    // Register up to BT_MAX_DEVICES (4) filter entries so multiple DualSense PS5 controllers stream simultaneously.
    s_bt_reg_count = 0;
    s_bt_edge_reg_count = 0;
    s_bt_registered = false;
    s_last_reg_retry_us = daemon_sys_time_us();
    bt_ensure_registrations(true);

    s_bt_running = true;
    s_bt_supported = true;
    daemon_log(LOG_LEVEL_INFO, "DualSense Bluetooth Subsystem initialized (FW 0x%04X, std_reg=%d, edge_reg=%d)",
               s_current_fw_bcd, s_bt_reg_count, s_bt_edge_reg_count);
    return 0;
}

void bt_driver_shutdown(void) {
    if (!s_bt_running && s_bt_fd < 0 && !s_bt_registered) return;

    daemon_log(LOG_LEVEL_INFO, "Shutting down DualSense Bluetooth Subsystem...");
    s_bt_running = false;
    s_bt_supported = false;

    if (s_bt_registered && s_bt_fd >= 0) {
        for (int i = 0; i < s_bt_reg_count; ++i) {
            bt_unregister_pair(SONY_VID, SONY_DUALSENSE_PID);
        }
        for (int i = 0; i < s_bt_edge_reg_count; ++i) {
            bt_unregister_pair(SONY_VID, SONY_DUALSENSE_EDGE_PID);
        }
        s_bt_reg_count = 0;
        s_bt_edge_reg_count = 0;
        s_bt_registered = false;
    }

    apply_kernel_allowlist_patch(1 /* restore */, s_current_fw_bcd);
    s_discovered_text_anchor = 0;
    s_discovered_ctx_off = 0;

    if (s_bt_queue >= 0) {
        daemon_sys_close(s_bt_queue);
        s_bt_queue = -1;
    }

    if (s_bt_fd >= 0) {
        daemon_sys_close(s_bt_fd);
        s_bt_fd = -1;
    }

    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        if (s_devices[i].address) {
            bt_dev_release(&s_devices[i]);
        }
    }
    bt_devices_reset();
    bt_write_status_file();
}

bool bt_driver_is_supported(void) {
    return s_bt_supported;
}

bool bt_driver_is_connected(void) {
    return bt_driver_connected_count() > 0;
}

int bt_driver_connected_count(void) {
    int count = 0;
    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        if (s_devices[i].connected) count++;
    }
    return count;
}

bool bt_driver_has_connected_address(uint64_t mac_le, uint64_t mac_be) {
    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        if (!s_devices[i].connected || s_devices[i].address == 0) continue;
        uint64_t a48 = s_devices[i].address & 0x0000FFFFFFFFFFFFULL;
        if ((mac_le != 0 && a48 == (mac_le & 0x0000FFFFFFFFFFFFULL)) ||
            (mac_be != 0 && a48 == (mac_be & 0x0000FFFFFFFFFFFFULL))) {
            return true;
        }
    }
    return false;
}

static const uint8_t s_color_presets[10][3] = {
    {   0, 112, 209 }, // 0: PlayStation Blue
    { 255,  25,  25 }, // 1: Crimson Red
    {   0, 225,  45 }, // 2: Emerald Green
    { 165,  25, 255 }, // 3: Royal Purple
    {   0, 235, 255 }, // 4: Neon Cyan
    { 255, 255, 255 }, // 5: Crisp White
    { 255, 115,   0 }, // 6: Blaze Orange
    { 255,  25, 150 }, // 7: Magenta Pink
    { 255, 205,   0 }, // 8: Solar Gold
    {   0, 255, 145 }  // 9: Aqua Mint
};

static const uint8_t s_player_palette[12][3] = {
    {   0, 112, 255 }, // P1: PlayStation Blue
    { 255,  25,  25 }, // P2: Crimson Red
    {   0, 225,  45 }, // P3: Emerald Green
    { 165,  25, 255 }, // P4: Royal Purple
    { 255, 115,   0 }, // P5: Blaze Orange
    {   0, 235, 255 }, // P6: Neon Cyan
    { 255, 200,   0 }, // P7: Solar Gold
    { 255,  25, 150 }, // P8: Hyper Pink
    { 235, 240, 255 }, // P9: Pure White
    {   0, 255, 145 }, // P10: Cyber Mint
    { 255,  60,  30 }, // P11: Coral Red
    {  90,  60, 255 }  // P12: Deep Indigo
};

static int bt_player_color_index(const BtDevice* dev) {
    if (!dev) return 0;
    int self_idx = (int)(dev - s_devices);
    if (self_idx < 0 || self_idx >= BT_MAX_DEVICES) self_idx = 0;

    bool taken[12];
    memset(taken, 0, sizeof(taken));

    // Reserve colors for confirmed non-copilot virtual slots first so pending pads cannot collide with them.
    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        if (i == self_idx || !s_devices[i].connected) continue;
        if (s_devices[i].vpad_slot >= 0 && !vpad_slot_is_copilot(s_devices[i].vpad_slot) &&
            vpad_slot_is_user_confirmed(s_devices[i].vpad_slot)) {
            int pslot = vpad_get_assigned_slot_num(s_devices[i].vpad_slot);
            int c = (pslot >= 1 && pslot <= 4) ? (pslot - 1) : ((s_devices[i].vpad_slot % 12 + 12) % 12);
            taken[c] = true;
        }
    }

    int chosen = 0;
    for (int i = 0; i <= self_idx; ++i) {
        if (i < self_idx && !s_devices[i].connected) continue;
        if (i < self_idx && s_devices[i].vpad_slot >= 0 && !vpad_slot_is_copilot(s_devices[i].vpad_slot) &&
            vpad_slot_is_user_confirmed(s_devices[i].vpad_slot)) {
            continue;
        }
        int wanted = i;
        if (s_devices[i].vpad_slot >= 0) {
            if (!vpad_slot_is_copilot(s_devices[i].vpad_slot) && vpad_slot_is_user_confirmed(s_devices[i].vpad_slot)) {
                int pslot = vpad_get_assigned_slot_num(s_devices[i].vpad_slot);
                wanted = (pslot >= 1 && pslot <= 4) ? (pslot - 1) : s_devices[i].vpad_slot;
            } else {
                wanted = s_devices[i].vpad_slot;
            }
        }
        int c = ((wanted % 12) + 12) % 12;
        chosen = c;
        for (int step = 0; step < 12; ++step) {
            int probe = (c + step) % 12;
            if (!taken[probe]) {
                chosen = probe;
                break;
            }
        }
        if (i < self_idx) {
            taken[chosen % 12] = true;
        }
    }
    return chosen;
}

static void bt_blend_rgb(const uint8_t a[3], const uint8_t b[3], uint32_t weight_b_255, uint8_t out[3]) {
    uint32_t wb = (weight_b_255 > 255U) ? 255U : weight_b_255;
    uint32_t wa = 255U - wb;
    out[0] = (uint8_t)(((uint32_t)a[0] * wa + (uint32_t)b[0] * wb) / 255U);
    out[1] = (uint8_t)(((uint32_t)a[1] * wa + (uint32_t)b[1] * wb) / 255U);
    out[2] = (uint8_t)(((uint32_t)a[2] * wa + (uint32_t)b[2] * wb) / 255U);
}

static void bt_rainbow_rgb(uint64_t now_us, uint64_t phase_offset_us, uint64_t period_us, uint8_t out_rgb[3]) {
    if (period_us == 0) period_us = 6000000ULL;
    uint32_t step = (uint32_t)((((now_us + phase_offset_us) % period_us) * 1536ULL) / period_us);
    uint8_t sector = (uint8_t)((step >> 8) % 6U);
    uint8_t frac = (uint8_t)(step & 0xFFU);
    switch (sector) {
        case 0: out_rgb[0] = 255;          out_rgb[1] = frac;         out_rgb[2] = 0;           break;
        case 1: out_rgb[0] = 255U - frac;  out_rgb[1] = 255;          out_rgb[2] = 0;           break;
        case 2: out_rgb[0] = 0;            out_rgb[1] = 255;          out_rgb[2] = frac;        break;
        case 3: out_rgb[0] = 0;            out_rgb[1] = 255U - frac;  out_rgb[2] = 255;         break;
        case 4: out_rgb[0] = frac;         out_rgb[1] = 0;            out_rgb[2] = 255;         break;
        default:out_rgb[0] = 255;          out_rgb[1] = 0;            out_rgb[2] = 255U - frac; break;
    }
}

static void bt_rotate_rgb_hue(uint8_t rgb[3], int deg) {
    deg = ((deg % 360) + 360) % 360;
    if (deg == 0) return;
    int r = rgb[0], g = rgb[1], b = rgb[2];
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    int mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    int diff = mx - mn;
    if (diff == 0) {
        // Achromatic custom color: fall back to vivid palette offset
        const uint8_t alt[3] = { 255, 60, 30 };
        rgb[0] = alt[0]; rgb[1] = alt[1]; rgb[2] = alt[2];
        return;
    }
    int h = 0;
    if (mx == r)      h = (60 * (g - b)) / diff + (g < b ? 360 : 0);
    else if (mx == g) h = (60 * (b - r)) / diff + 120;
    else              h = (60 * (r - g)) / diff + 240;
    h = ((h + deg) % 360 + 360) % 360;
    int sector = h / 60;
    int rem = h % 60;
    int up = mn + (diff * rem) / 60;
    int dn = mx - (diff * rem) / 60;
    switch (sector) {
        case 0: rgb[0] = (uint8_t)mx; rgb[1] = (uint8_t)up; rgb[2] = (uint8_t)mn; break;
        case 1: rgb[0] = (uint8_t)dn; rgb[1] = (uint8_t)mx; rgb[2] = (uint8_t)mn; break;
        case 2: rgb[0] = (uint8_t)mn; rgb[1] = (uint8_t)mx; rgb[2] = (uint8_t)up; break;
        case 3: rgb[0] = (uint8_t)mn; rgb[1] = (uint8_t)dn; rgb[2] = (uint8_t)mx; break;
        case 4: rgb[0] = (uint8_t)up; rgb[1] = (uint8_t)mn; rgb[2] = (uint8_t)mx; break;
        default:rgb[0] = (uint8_t)mx; rgb[1] = (uint8_t)mn; rgb[2] = (uint8_t)dn; break;
    }
}

static void bt_resolve_lightbar_color(BtDevice* dev, uint64_t now_us, const uint8_t game_color[3], uint8_t out_rgb[3]) {
    int lb_mode = g_daemon_config.dualsense_lightbar_mode;
    int distinct = g_daemon_config.dualsense_per_controller_color;
    int p_idx = bt_player_color_index(dev);
    int ds_idx = 0;
    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        if (&s_devices[i] == dev) break;
        if (s_devices[i].connected) ds_idx++;
    }

    int cr = g_daemon_config.dualsense_custom_r;
    int cg = g_daemon_config.dualsense_custom_g;
    int cb = g_daemon_config.dualsense_custom_b;
    uint8_t primary[3] = {
        (uint8_t)(cr < 0 ? 0 : (cr > 255 ? 255 : cr)),
        (uint8_t)(cg < 0 ? 0 : (cg > 255 ? 255 : cg)),
        (uint8_t)(cb < 0 ? 0 : (cb > 255 ? 255 : cb))
    };

    // In Color Studio / Custom modes, keep the primary DualSense faithful to the user's Color Hue Spectrum,
    // while shifting additional DualSense controllers by distinct hue offsets so all pads remain distinguishable
    // AND every pad reacts immediately when dragging Color Hue Spectrum.
    if (distinct && ds_idx > 0 && lb_mode != 0) {
        bt_rotate_rgb_hue(primary, (ds_idx * 130) % 360);
    }

    int sec_idx = g_daemon_config.dualsense_secondary_color;
    if (sec_idx < 0 || sec_idx > 9) sec_idx = 7;
    uint8_t secondary[3] = {
        s_color_presets[sec_idx][0],
        s_color_presets[sec_idx][1],
        s_color_presets[sec_idx][2]
    };
    if (distinct && p_idx > 0) {
        int alt = (sec_idx + p_idx * 2) % 10;
        secondary[0] = s_color_presets[alt][0];
        secondary[1] = s_color_presets[alt][1];
        secondary[2] = s_color_presets[alt][2];
    }

    int spd = g_daemon_config.dualsense_fx_speed;
    if (spd < 1) spd = 1;
    if (spd > 10) spd = 10;
    // Period scales smoothly from 14s (speed=1) down to 1.4s (speed=10)
    uint64_t period_us = (uint64_t)(15400000ULL - (uint64_t)spd * 1400000ULL);

    if (lb_mode == 1) {
        // 1: Custom / Player Color
        out_rgb[0] = primary[0];
        out_rgb[1] = primary[1];
        out_rgb[2] = primary[2];
    } else if (lb_mode == 2) {
        // 2: Rainbow Cycle (staggered phase per controller when Distinct is ON)
        uint64_t phase = distinct ? ((period_us / 4ULL) * (uint64_t)(p_idx % 4)) : 0ULL;
        bt_rainbow_rgb(now_us, phase, period_us, out_rgb);
    } else if (lb_mode == 3) {
        // 3: Breathing Pulse (smooth triangular cosine feel 18% .. 100%)
        uint64_t b_period = period_us / 2ULL;
        if (b_period < 600000ULL) b_period = 600000ULL;
        uint64_t phase = distinct ? ((b_period / 4ULL) * (uint64_t)(p_idx % 4)) : 0ULL;
        uint32_t t = (uint32_t)((((now_us + phase) % b_period) * 510ULL) / b_period);
        uint32_t tri = (t <= 255U) ? t : (510U - t); // 0..255..0
        uint32_t gain = 46U + ((tri * 209U) / 255U);
        out_rgb[0] = (uint8_t)(((uint32_t)primary[0] * gain) / 255U);
        out_rgb[1] = (uint8_t)(((uint32_t)primary[1] * gain) / 255U);
        out_rgb[2] = (uint8_t)(((uint32_t)primary[2] * gain) / 255U);
    } else if (lb_mode == 4) {
        // 4: Color Shift (Dual-Color Morph between Primary and Secondary)
        uint64_t m_period = period_us / 2ULL;
        if (m_period < 700000ULL) m_period = 700000ULL;
        uint32_t t = (uint32_t)(((now_us % m_period) * 510ULL) / m_period);
        uint32_t w = (t <= 255U) ? t : (510U - t);
        bt_blend_rgb(primary, secondary, w, out_rgb);
    } else if (lb_mode == 5) {
        // 5: Battery Level Gradient (Green -> Yellow -> Red)
        if (!dev->extended_mode) {
            out_rgb[0] = primary[0]; out_rgb[1] = primary[1]; out_rgb[2] = primary[2];
        } else if (dev->battery_status == 1) {
            // Charging pulse in Emerald-Cyan
            uint32_t t = (uint32_t)(((now_us % 2000000ULL) * 510ULL) / 2000000ULL);
            uint32_t tri = (t <= 255U) ? t : (510U - t);
            uint8_t c_dim[3] = { 0, 80, 90 };
            uint8_t c_hi[3]  = { 0, 255, 160 };
            bt_blend_rgb(c_dim, c_hi, tri, out_rgb);
        } else if (dev->battery_pct > 60) {
            out_rgb[0] = 0; out_rgb[1] = 255; out_rgb[2] = 40;
        } else if (dev->battery_pct >= 25) {
            out_rgb[0] = 255; out_rgb[1] = 190; out_rgb[2] = 0;
        } else {
            out_rgb[0] = 255; out_rgb[1] = 0; out_rgb[2] = 0;
        }
    } else if (lb_mode == 6) {
        // 6: Trigger Reactive (Blends Primary -> Accent Color as L2 or R2 is pulled)
        uint8_t pull = (dev->last_l2 > dev->last_r2) ? dev->last_l2 : dev->last_r2;
        bt_blend_rgb(primary, secondary, pull, out_rgb);
    } else if (lb_mode == 7) {
        // 7: Police / Arcade Strobe
        uint64_t step_us = (uint64_t)(280000ULL - (uint64_t)spd * 22000ULL);
        if (step_us < 50000ULL) step_us = 50000ULL;
        uint32_t phase = (uint32_t)(((now_us / step_us) + (uint64_t)p_idx) & 3U);
        if (phase == 0 || phase == 1) {
            out_rgb[0] = (phase == 0) ? 255 : 40;
            out_rgb[1] = 0;
            out_rgb[2] = (phase == 1) ? 40 : 0;
        } else {
            out_rgb[0] = 0;
            out_rgb[1] = 30;
            out_rgb[2] = (phase == 2) ? 255 : 40;
        }
    } else if (lb_mode == 8) {
        // 8: Stealth Off
        out_rgb[0] = 0;
        out_rgb[1] = 0;
        out_rgb[2] = 0;
        return;
    } else {
        // 0: Game Sync (with automatic distinct per-controller colors + PS4 system brightness support)
        const uint8_t *gc = (game_color && (game_color[0] || game_color[1] || game_color[2]))
            ? game_color : dev->last_color;
        bool has_gc = (gc && (gc[0] || gc[1] || gc[2]));
        if (distinct && p_idx > 0) {
            bool generic_blue = (!has_gc) || (gc[0] < 24 && gc[1] < 48 && gc[2] >= 20);
            if (generic_blue) {
                // Keep P2=Red, P3=Green, P4=Purple, ... AND honor PS4 System Dim/Medium/Standard intensity!
                int intensity = 255;
                if (has_gc) {
                    intensity = gc[0];
                    if (gc[1] > intensity) intensity = gc[1];
                    if (gc[2] > intensity) intensity = gc[2];
                }
                const uint8_t *pal = s_player_palette[p_idx % 12];
                out_rgb[0] = (uint8_t)(((int)pal[0] * intensity) / 255);
                out_rgb[1] = (uint8_t)(((int)pal[1] * intensity) / 255);
                out_rgb[2] = (uint8_t)(((int)pal[2] * intensity) / 255);
            } else {
                out_rgb[0] = gc[0];
                out_rgb[1] = gc[1];
                out_rgb[2] = gc[2];
            }
        } else if (has_gc) {
            out_rgb[0] = gc[0];
            out_rgb[1] = gc[1];
            out_rgb[2] = gc[2];
        } else {
            const uint8_t *pal = s_player_palette[distinct ? (p_idx % 12) : 0];
            out_rgb[0] = pal[0];
            out_rgb[1] = pal[1];
            out_rgb[2] = pal[2];
        }
    }

    // Apply MorylePad Color Studio Lightbar Brightness (5..100%)
    int br_pct = g_daemon_config.dualsense_lightbar_brightness;
    if (br_pct < 5) br_pct = 5;
    if (br_pct > 100) br_pct = 100;
    if (br_pct < 100) {
        for (int c = 0; c < 3; ++c) {
            if (out_rgb[c] > 0) {
                int scaled = ((int)out_rgb[c] * br_pct + 50) / 100;
                out_rgb[c] = (uint8_t)(scaled < 1 ? 1 : scaled);
            }
        }
    }
}

static void bt_send_rumble_dev(BtDevice* dev, uint8_t large, uint8_t small, const uint8_t color[3]) {
    if (!dev || !dev->connected || s_bt_fd < 0 || !dev->address) return;
    if (g_daemon_config.dualsense_bt_mode == 0 || dev->output_unsupported || !dev->capacity_patched) return;

    uint64_t now_us = daemon_sys_time_us();
    dev->last_output_time = now_us;
    dev->last_large = large;
    dev->last_small = small;
    if (color && (color[0] || color[1] || color[2])) {
        dev->last_color[0] = color[0];
        dev->last_color[1] = color[1];
        dev->last_color[2] = color[2];
    }

    uint8_t out[78];
    memset(out, 0, sizeof(out));

    out[0] = 0x31;                  // Extended BT Output Report ID
    out[1] = (dev->rumble_seq & 0x0F) << 4;
    dev->rumble_seq = (dev->rumble_seq + 1) & 0x0F;
    out[2] = 0x10;

    if (!dev->initialized_output) {
        // First output report: exit DualSense Bluetooth pairing lightbar fade animation (Diram1x reset_leds)
        out[41] = 0x02;
        out[44] = 0x02;
    } else {
        out[3] = 0x03 | 0x0C;       // Enable motors (0x03) + Trigger effects (0x0C) - Audio routing isolated to USB
        out[4] = 0x14;              // Player Indicator Control Enable (0x10) | Lightbar Control Enable (0x04)
        out[5] = small;             // Weak motor
        out[6] = large;             // Strong motor

        // 1. Adaptive Trigger Effects (calibrated physical presets for DualSense Simple Modes)
        int trig = g_daemon_config.dualsense_trigger_mode;
        int target = g_daemon_config.dualsense_trigger_target; // 0=Both, 1=R2 Only, 2=L2 Only
        uint8_t eff[4] = { 0x05, 0x00, 0x00, 0x00 };
        if (trig == 1) {
            eff[0] = 0x02; eff[1] = 0x20; eff[2] = 0x50; eff[3] = 0xFF;
        } else if (trig == 2) {
            eff[0] = 0x01; eff[1] = 0x00; eff[2] = 0x64; eff[3] = 0x00;
        } else if (trig == 3) {
            eff[0] = 0x06; eff[1] = 0x0C; eff[2] = 0xC8; eff[3] = 0x00;
        } else if (trig == 4) {
            eff[0] = 0x01; eff[1] = 0xA0; eff[2] = 0xFF; eff[3] = 0x00;
        }

        if (trig > 0 && (target == 0 || target == 1)) {
            out[13] = eff[0]; out[14] = eff[1]; out[15] = eff[2]; out[16] = eff[3];
        } else {
            out[13] = 0x05;
        }

        if (trig > 0 && (target == 0 || target == 2)) {
            out[24] = eff[0]; out[25] = eff[1]; out[26] = eff[2]; out[27] = eff[3];
        } else {
            out[24] = 0x05;
        }

        // 2. Player Indicator Dot Brightness (synced to lightbar brightness or manual override)
        int br_pct = g_daemon_config.dualsense_lightbar_brightness;
        int br = g_daemon_config.dualsense_brightness;
        if (br_pct < 38) br = 2;
        else if (br_pct < 73 && br == 0) br = 1;
        if (br < 0 || br > 2) br = 0;
        out[41] = 0x01;             // Player indicator brightness control enable
        out[45] = (uint8_t)br;      // 0=High, 1=Medium, 2=Low

        // 3. Player Indicator LEDs (out[46])
        int p_led = g_daemon_config.dualsense_player_leds;
        if (p_led == 1) {
            out[46] = 0x1F; // All 5 LEDs On
        } else if (p_led == 2) {
            out[46] = 0x00; // Off
        } else {
            int slot = vpad_get_assigned_slot_num(dev->vpad_slot);
            if (slot == 2) {
                out[46] = 0x0A; // Player 2: 2 LEDs
            } else if (slot == 3) {
                out[46] = 0x15; // Player 3: 3 LEDs
            } else if (slot == 4) {
                out[46] = 0x1B; // Player 4: 4 LEDs
            } else {
                out[46] = 0x04; // Player 1: Center LED
            }
        }

        // 4. Lightbar RGB (out[47..49]) with Color Studio + Brightness scaling + Distinct Multi-Pad colors
        bt_resolve_lightbar_color(dev, now_us, color, &out[47]);
    }

    // Compute CRC32 checksum for Bluetooth output packet
    uint32_t crc = bt_calc_crc32(0xA2, out, 74);
    for (unsigned i = 0; i < 4; ++i) {
        out[74 + i] = (uint8_t)(crc >> (8 * i));
    }

    // Send Bluetooth output request via ioctl addressed directly to this controller
    struct {
        uint64_t address;
        void* buffer;
        uint64_t size;
        uint64_t report_id;
    } req = { dev->address, out, 78, 0x31 };

    long rc = daemon_syscall(SYS_IOCTL, s_bt_fd, 0x80206232UL, (long)&req);
    if (rc == 0) {
        dev->initialized_output = true;
        dev->output_errors = 0;
    } else if ((uint32_t)rc != 0x802F3707U) {
        if (++dev->output_errors >= 3) {
            dev->output_unsupported = true;
            daemon_log(LOG_LEVEL_WARN, "DualSense BT (0x%llX): disabling output reports after error 0x%lX",
                       (unsigned long long)dev->address, rc);
        }
    }
}

void bt_driver_send_rumble_slot(int vpad_slot, uint8_t large, uint8_t small, const uint8_t color[3]) {
    if (vpad_slot < 0) return;

    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        if (s_devices[i].connected && s_devices[i].vpad_slot == vpad_slot) {
            bt_send_rumble_dev(&s_devices[i], large, small, color);
            return;
        }
    }
}

void bt_driver_send_rumble(uint8_t large, uint8_t small, const uint8_t color[3]) {
    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        if (s_devices[i].connected) {
            bt_send_rumble_dev(&s_devices[i], large, small, color);
        }
    }
}

void bt_driver_write_status(void) {
    bt_write_status_file();
}

void bt_driver_refresh_settings(void) {
    usb_driver_load_remap_for_bt();
    bt_ensure_registrations(false);
    for (int i = 0; i < BT_MAX_DEVICES; ++i) {
        if (s_devices[i].connected) {
            bt_send_rumble_dev(&s_devices[i], s_devices[i].last_large, s_devices[i].last_small, s_devices[i].last_color);
        }
    }
    usb_driver_refresh_settings();
}
