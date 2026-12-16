/*
 * Virtual DualShock 4 Device Handler for Moryle Family Daemon
 * Creates native Virtual DualShock 4 (Device Type 1) via libScePad
 * Compatible with XMB, PS4 games, homebrew, and system overlays
 * Supports Multi-User & Player Slot binding via libSceUserService & libSceMbus
 */

#include "vpad.h"
#include "bt_driver.h"
#include "usb_driver.h"
#include "config.h"
#include "log.h"
#include "daemon_syscalls.h"
#include "ds4.h"
#include "audio_probe.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint32_t size;
    uint32_t type;
    uint32_t flags;
    uint32_t reserved;
} ScePadVirtualDeviceParam;

// libScePad APIs
typedef int (*scePadInit_t)(void);
typedef int (*scePadMbusInit_t)(void);
typedef int (*scePadSetProcessPrivilege_t)(int);
typedef int (*scePadSetConnection_t)(int handle, int connection);
typedef int (*scePadVirtualDeviceAddDevice_t)(const ScePadVirtualDeviceParam *param, int *out_handle);
typedef int (*scePadVirtualDeviceInsertData_t)(int handle, const void *data);
typedef int (*scePadVirtualDeviceDeleteDevice_t)(int handle);
typedef int (*scePadVirtualDeviceGetRemoteSetting_t)(int handle, void *out_setting);
typedef int32_t (*scePadGetHandle_t)(int32_t userId, uint32_t type, uint32_t index);
typedef int32_t (*scePadOpen_t)(int32_t userId, int32_t type, int32_t index, void *param);
typedef int32_t (*scePadClose_t)(int32_t handle);
typedef int32_t (*scePadReadState_t)(int32_t handle, void *pData);
typedef int32_t (*scePadGetControllerInformation_t)(int32_t handle, void *pInfo);
typedef int32_t (*scePadGetDeviceId_t)(int32_t handle, int64_t *outDeviceId);
typedef int32_t (*scePadDisconnectPort_t)(int32_t handle);
typedef int32_t (*scePadDisconnectDevice_t)(int32_t handle_or_devId);

// libSceMbus APIs
typedef int (*sceMbusInit_t)(void);
typedef int (*sceMbusBindDeviceWithUserId_t)(int deviceId, int32_t userId);
typedef int (*sceMbusDisconnectDevice_t)(int deviceId);
typedef int32_t (*sceMbusResolveByHandle_t)(int32_t handle, int64_t *outDeviceId);

// libSceHidControl APIs
typedef int32_t (*sceHidControlInit_t)(void);
typedef int32_t (*sceHidControlGetDeviceId_t)(int32_t handle, int64_t *outDeviceId);
typedef int32_t (*sceHidControlDisconnectPort_t)(int32_t handle);
typedef int32_t (*sceHidControlDisconnectDevice_t)(int32_t deviceId);
typedef int32_t (*sceHidControlDisconnectHandle_t)(int32_t handle);

// libSceUserService APIs
#define SCE_USER_SERVICE_MAX_LOGIN_USERS 4
#define SCE_USER_SERVICE_USER_ID_INVALID (-1)

typedef int32_t SceUserServiceUserId;

typedef struct {
    SceUserServiceUserId userId[SCE_USER_SERVICE_MAX_LOGIN_USERS];
} SceUserServiceLoginUserIdList;

typedef int (*sceUserServiceInitialize_t)(void *params);
typedef int (*sceUserServiceGetInitialUser_t)(SceUserServiceUserId *userId);
typedef int (*sceUserServiceGetLoginUserIdList_t)(SceUserServiceLoginUserIdList *userIdList);
typedef int (*sceUserServiceGetUserName_t)(SceUserServiceUserId userId, char *userName, size_t size);
typedef int (*sceUserServiceGetUserColor_t)(SceUserServiceUserId userId, int *outColor);

static int g_hMbus = 0;
static int g_hPad = 0;
static int g_hUserService = 0;
static int g_hHidControl = 0;
static int g_vpad_handle = -1;
static bool g_vpad_active = false;
static vpad_rumble_cb_t g_rumble_cb = NULL;
static vpad_slot_rumble_cb_t g_slot_rumble_cb = NULL;

typedef struct {
    int handle;
    bool active;
    VPadSource source;
    uint64_t last_send_time_us;
    OrbisPadData last_sent_data;
    bool has_sent_first;
    int last_ps_state;
    uint32_t last_logged_buttons;
    int logged_insert_packets;
    int logged_ps_transitions;
    uint8_t last_rumble_lg;
    uint8_t last_rumble_sm;
    uint8_t last_raw_rumble_lg;
    uint8_t last_raw_rumble_sm;
    uint64_t last_rumble_change_us;
    uint8_t last_color_r;
    uint8_t last_color_g;
    uint8_t last_color_b;
    uint64_t last_rumble_send_us;
    int stop_retries_remaining;
    int assigned_slot;
    char assigned_username[64];
    uint8_t packet_counter;
    uint64_t device_key;
    SceUserServiceUserId bound_user_id;
    bool needs_user_picker;
    bool user_identified;
    bool user_notified;
    int8_t remote_slot_hint;
    int8_t hint_pending;       // light-bar colour seen last poll, +1 (0 = none yet)
    uint64_t hint_since_us;    // when hint_pending was first seen
    bool hint_conflict_logged;
    uint64_t picker_circle_us; // last Circle press while the pad had no profile
    uint64_t picker_cross_us;  // last Cross press while the pad had no profile
    bool parked;               // picker cancelled: pad drives nobody until PS is pressed
    bool parked_ps_down;
    uint32_t insert_failures;
    uint64_t opened_at_us;
    uint64_t ps_pulse_until_us;
    bool ps_pulse_active;
    bool is_copilot;
    bool party_handset;
    uint8_t party_bits;      // raw Buzz! colour bits of this handset (BUZZ_BTN_*), party slots only
    int copilot_target_slot;
    OrbisPadData last_raw_input;
    bool has_raw_input;
    uint64_t last_input_rx_us;
} VPadSlotState;

static VPadSlotState g_slots[VPAD_MAX_SLOTS];

static scePadInit_t                          p_scePadInit = NULL;
static scePadMbusInit_t                      p_scePadMbusInit = NULL;
static scePadSetProcessPrivilege_t           p_scePadSetProcessPrivilege = NULL;
static scePadSetConnection_t                 p_scePadSetConnection = NULL;
static scePadVirtualDeviceAddDevice_t        p_scePadVirtualDeviceAddDevice = NULL;
static scePadVirtualDeviceInsertData_t       p_scePadVirtualDeviceInsertData = NULL;
static scePadVirtualDeviceDeleteDevice_t     p_scePadVirtualDeviceDeleteDevice = NULL;
static scePadVirtualDeviceGetRemoteSetting_t p_scePadVirtualDeviceGetRemoteSetting = NULL;
static scePadGetHandle_t                     p_scePadGetHandle = NULL;
static scePadOpen_t                          p_scePadOpen = NULL;
static scePadClose_t                         p_scePadClose = NULL;
static scePadReadState_t                     p_scePadReadState = NULL;
static scePadGetControllerInformation_t      p_scePadGetControllerInformation = NULL;
static scePadGetDeviceId_t                   p_scePadGetDeviceId = NULL;
static scePadDisconnectPort_t                p_scePadDisconnectPort = NULL;
static scePadDisconnectDevice_t              p_scePadDisconnectDevice = NULL;

static sceMbusInit_t                         p_sceMbusInit = NULL;
static sceMbusBindDeviceWithUserId_t         p_sceMbusBindDeviceWithUserId = NULL;
static sceMbusDisconnectDevice_t             p_sceMbusDisconnectDevice = NULL;
static sceMbusResolveByHandle_t              p_sceMbusResolveByHandle = NULL;

static sceHidControlInit_t                   p_sceHidControlInit = NULL;
static sceHidControlGetDeviceId_t            p_sceHidControlGetDeviceId = NULL;
static sceHidControlDisconnectPort_t         p_sceHidControlDisconnectPort = NULL;
static sceHidControlDisconnectDevice_t       p_sceHidControlDisconnectDevice = NULL;
static sceHidControlDisconnectHandle_t       p_sceHidControlDisconnectHandle = NULL;

static sceUserServiceInitialize_t           p_sceUserServiceInitialize = NULL;
static sceUserServiceGetInitialUser_t       p_sceUserServiceGetInitialUser = NULL;
static sceUserServiceGetLoginUserIdList_t   p_sceUserServiceGetLoginUserIdList = NULL;
static sceUserServiceGetUserName_t          p_sceUserServiceGetUserName = NULL;
static sceUserServiceGetUserColor_t         p_sceUserServiceGetUserColor = NULL;

static int s_assigned_slot = 1;
static char s_assigned_username[64] = "Player 1";
static int s_last_login_count = -1;
static SceUserServiceUserId s_prev_login_users[SCE_USER_SERVICE_MAX_LOGIN_USERS];
static bool s_prev_login_init = false;
static uint64_t s_last_add_device_us = 0;
static uint64_t s_last_close_device_us = 0;
static bool s_shutting_down = false;
static bool g_vibe_override_active = false;
static uint8_t g_vibe_override_lg = 0;
static uint8_t g_vibe_override_sm = 0;

struct ElevateArgs {
    uint64_t target_authid;
    uint64_t original_authid;
    uint8_t target_caps[16];
    uint8_t original_caps[16];
    uint8_t original_attr;
    int restore;
    int rc;
};

struct ElevateKexecArgs {
    void* fn;
    struct ElevateArgs* req;
};

static int kernel_elevate_ucred(void* thread, void* uap) {
    if (!thread || !uap) return 22;
    struct ElevateKexecArgs* ka = (struct ElevateKexecArgs*)uap;
    struct ElevateArgs* args = ka->req;
    if (!args) return 22;

    uint8_t* td = (uint8_t*)thread;
    uint8_t* proc = *(uint8_t**)(td + 8); // td->td_proc
    if (!proc || ((uint64_t)proc >> 48) != 0xFFFF) return 2;

    // In FreeBSD 9 / Orbis OS struct proc, p_ucred is at offset 0x40
    uint8_t* ucred = *(uint8_t**)(proc + 0x40);
    if (!ucred || ((uint64_t)ucred >> 48) != 0xFFFF) {
        ucred = *(uint8_t**)(td + 0x130); // td->td_ucred fallback
    }
    if (!ucred || ((uint64_t)ucred >> 48) != 0xFFFF) {
        ucred = *(uint8_t**)(td + 0x138);
    }
    if (!ucred || ((uint64_t)ucred >> 48) != 0xFFFF) {
        ucred = *(uint8_t**)(td + 0x140);
    }
    if (!ucred || ((uint64_t)ucred >> 48) != 0xFFFF) {
        ucred = *(uint8_t**)(proc + 0x140);
        if (!ucred || ((uint64_t)ucred >> 48) != 0xFFFF) return 3;
    }

    uint64_t* authid_ptr = (uint64_t*)(ucred + 0x58);
    uint64_t* caps_ptr   = (uint64_t*)(ucred + 0x60);
    uint8_t*  attr_ptr   = (uint8_t*)(ucred + 0x83);

    if (args->restore) {
        if (args->original_authid != 0) {
            *authid_ptr = args->original_authid;
            memcpy(caps_ptr, args->original_caps, 16);
            *attr_ptr = args->original_attr;
        }
    } else {
        args->original_authid = *authid_ptr;
        memcpy(args->original_caps, caps_ptr, 16);
        args->original_attr = *attr_ptr;
        if (args->target_authid != 0) {
            *authid_ptr = args->target_authid;
        }
        caps_ptr[0] = 0xFFFFFFFFFFFFFFFFULL;
        caps_ptr[1] = 0xFFFFFFFFFFFFFFFFULL;
        *attr_ptr |= 0x80;
    }
    args->rc = 0;
    return 0;
}

static int vpad_elevate_creds(int restore) {
    static uint64_t s_orig_authid = 0;
    static uint8_t s_orig_caps[16];
    static uint8_t s_orig_attr = 0;
    static bool s_is_elevated = false;

    if (restore) {
        if (!s_is_elevated) return 0;
        struct ElevateArgs args;
        memset(&args, 0, sizeof(args));
        args.restore = 1;
        args.original_authid = s_orig_authid;
        memcpy(args.original_caps, s_orig_caps, 16);
        args.original_attr = s_orig_attr;
        long ret = daemon_syscall(11 /* SYS_KEXEC */, (long)kernel_elevate_ucred, (long)&args, 0);
        if (ret == 0 && args.rc == 0) {
            s_is_elevated = false;
            daemon_log(LOG_LEVEL_INFO, "vpad: Original credentials restored (authid=0x%llX)", (unsigned long long)s_orig_authid);
            return 0;
        }
        return -1;
    }

    if (s_is_elevated) return 0;

    struct ElevateArgs args;
    memset(&args, 0, sizeof(args));
    args.target_authid = 0x3800000000010003ULL; // SceShellCore system service authority
    args.restore = 0;
    long ret = daemon_syscall(11 /* SYS_KEXEC */, (long)kernel_elevate_ucred, (long)&args, 0);
    if (ret == 0 && args.rc == 0) {
        s_orig_authid = args.original_authid;
        memcpy(s_orig_caps, args.original_caps, 16);
        s_orig_attr = args.original_attr;
        s_is_elevated = true;
        daemon_log(LOG_LEVEL_INFO, "vpad: Credentials elevated to system service (orig_authid=0x%llX -> 0x%llX)",
                   (unsigned long long)s_orig_authid, (unsigned long long)args.target_authid);
        return 0;
    }
    daemon_log(LOG_LEVEL_WARN, "vpad: Credential elevation returned ret=%ld rc=%d", ret, args.rc);
    return -1;
}

static inline int abs_diff(int a, int b) {
    int d = a - b;
    return d < 0 ? -d : d;
}

static int load_prx(const char *name, int *out_h) {
    char path[256];
    int h = 0;

    // 1. Try full system library path
    snprintf(path, sizeof(path), "/system/common/lib/%s", name);
    if (daemon_sys_load_prx(path, &h) >= 0 && h != 0) {
        *out_h = h;
        return 0;
    }

    // 2. Try raw library name
    if (daemon_sys_load_prx(name, &h) >= 0 && h != 0) {
        *out_h = h;
        return 0;
    }

    return -1;
}

static void init_user_service(void) {
    if (g_hUserService == 0) {
        if (load_prx("libSceUserService.sprx", &g_hUserService) == 0 && g_hUserService != 0) {
            daemon_log(LOG_LEVEL_INFO, "libSceUserService.sprx loaded successfully (handle=0x%X)", g_hUserService);
            daemon_sys_dlsym(g_hUserService, "sceUserServiceInitialize", (void**)&p_sceUserServiceInitialize);
            daemon_sys_dlsym(g_hUserService, "sceUserServiceGetInitialUser", (void**)&p_sceUserServiceGetInitialUser);
            daemon_sys_dlsym(g_hUserService, "sceUserServiceGetLoginUserIdList", (void**)&p_sceUserServiceGetLoginUserIdList);
            daemon_sys_dlsym(g_hUserService, "sceUserServiceGetUserName", (void**)&p_sceUserServiceGetUserName);
            daemon_sys_dlsym(g_hUserService, "sceUserServiceGetUserColor", (void**)&p_sceUserServiceGetUserColor);
            if (p_sceUserServiceInitialize) {
                int r = p_sceUserServiceInitialize(NULL);
                daemon_log(LOG_LEVEL_INFO, "sceUserServiceInitialize() = 0x%08X", r);
            }
        } else {
            daemon_log(LOG_LEVEL_WARN, "Failed to load libSceUserService.sprx");
        }
    }
}

static void init_hid_control(void) {
    if (g_hHidControl == 0) {
        if (load_prx("libSceHidControl.sprx", &g_hHidControl) == 0 && g_hHidControl != 0) {
            daemon_log(LOG_LEVEL_INFO, "libSceHidControl.sprx loaded successfully (handle=0x%X)", g_hHidControl);
            daemon_sys_dlsym(g_hHidControl, "sceHidControlInit", (void**)&p_sceHidControlInit);
            daemon_sys_dlsym(g_hHidControl, "sceHidControlGetDeviceId", (void**)&p_sceHidControlGetDeviceId);
            daemon_sys_dlsym(g_hHidControl, "sceHidControlDisconnectPort", (void**)&p_sceHidControlDisconnectPort);
            daemon_sys_dlsym(g_hHidControl, "sceHidControlDisconnectDevice", (void**)&p_sceHidControlDisconnectDevice);
            daemon_sys_dlsym(g_hHidControl, "sceHidControlDisconnectHandle", (void**)&p_sceHidControlDisconnectHandle);
            if (p_sceHidControlInit) {
                int r = p_sceHidControlInit();
                daemon_log(LOG_LEVEL_INFO, "sceHidControlInit() = 0x%08X", r);
            }
        }
    }
}

static inline bool is_valid_dev_id(int64_t id) {
    return (id > 0 && (uint32_t)id != 0xFFFFFFFFU);
}

static bool is_our_virtual_handle(int32_t h) {
    if (h < 0) return false;
    if (h == g_vpad_handle) return true;
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (g_slots[i].active && g_slots[i].handle == h) {
            return true;
        }
    }
    return false;
}

static void vpad_poweroff_physical_ds4(void) {
    // Power off is active in MERGE mode unconditionally, and in AUTO mode only when
    // exactly 1 user is logged in (i.e. the USB controller will take Player 1 slot).
    // In AUTO mode with 2+ users the USB controller goes to Player 2: leave DS4 on Player 1 alone.
    if (g_daemon_config.mode == CONFIG_MODE_SECONDARY) {
        daemon_log(LOG_LEVEL_INFO, "Skipping physical DS4 power-off (CONFIG_MODE_SECONDARY)");
        return;
    }

    init_user_service();
    init_hid_control();

    if (g_daemon_config.mode == CONFIG_MODE_AUTO) {
        // Count currently logged-in users to decide
        SceUserServiceLoginUserIdList chk;
        memset(&chk, 0, sizeof(chk));
        for (int i = 0; i < SCE_USER_SERVICE_MAX_LOGIN_USERS; i++) chk.userId[i] = SCE_USER_SERVICE_USER_ID_INVALID;
        if (p_sceUserServiceGetLoginUserIdList) p_sceUserServiceGetLoginUserIdList(&chk);
        int chk_logged = 0;
        for (int i = 0; i < SCE_USER_SERVICE_MAX_LOGIN_USERS; i++) {
            if (chk.userId[i] != SCE_USER_SERVICE_USER_ID_INVALID && chk.userId[i] != 0 && (uint32_t)chk.userId[i] != 0xFFFFFFFFU)
                chk_logged++;
        }
        if (chk_logged >= 2) {
            daemon_log(LOG_LEVEL_INFO, "Skipping physical DS4 power-off (AUTO mode, %d users logged in — USB controller goes to Player 2)", chk_logged);
            return;
        }
        daemon_log(LOG_LEVEL_INFO, "Physical DS4 power-off: AUTO mode with %d user logged in, treating as Player 1 (MERGE-equivalent)", chk_logged);
    }

    SceUserServiceLoginUserIdList list;
    memset(&list, 0, sizeof(list));
    for (int i = 0; i < SCE_USER_SERVICE_MAX_LOGIN_USERS; i++) {
        list.userId[i] = SCE_USER_SERVICE_USER_ID_INVALID;
    }

    if (p_sceUserServiceGetLoginUserIdList) {
        p_sceUserServiceGetLoginUserIdList(&list);
    }
    if (list.userId[0] == SCE_USER_SERVICE_USER_ID_INVALID && p_sceUserServiceGetInitialUser) {
        p_sceUserServiceGetInitialUser(&list.userId[0]);
    }

    bool any_disconnected = false;
    for (int i = 0; i < SCE_USER_SERVICE_MAX_LOGIN_USERS; i++) {
        SceUserServiceUserId uid = list.userId[i];
        if (uid == SCE_USER_SERVICE_USER_ID_INVALID || uid == 0 || (uint32_t)uid == 0xFFFFFFFFU) {
            continue;
        }

        int32_t pad_handle = -1;
        bool opened_temp = false;
        if (p_scePadGetHandle) {
            pad_handle = p_scePadGetHandle(uid, 0, 0);
        }
        if (pad_handle < 0 && p_scePadOpen) {
            pad_handle = p_scePadOpen(uid, 0, 0, NULL);
            if (pad_handle >= 0) {
                opened_temp = true;
            }
        }

        if (pad_handle >= 0 && !is_our_virtual_handle(pad_handle)) {
            uint8_t dummy_state[256];
            if (p_scePadReadState) {
                memset(dummy_state, 0, sizeof(dummy_state));
                p_scePadReadState(pad_handle, dummy_state);
            }
            if (p_scePadGetControllerInformation) {
                memset(dummy_state, 0, sizeof(dummy_state));
                p_scePadGetControllerInformation(pad_handle, dummy_state);
            }

            int64_t dev_id[4] = {0, 0, 0, 0};
            if (p_scePadGetDeviceId) {
                int r_id = p_scePadGetDeviceId(pad_handle, dev_id);
                if (!is_valid_dev_id(dev_id[0]) && p_scePadReadState) {
                    daemon_sys_usleep(10000);
                    memset(dummy_state, 0, sizeof(dummy_state));
                    p_scePadReadState(pad_handle, dummy_state);
                    r_id = p_scePadGetDeviceId(pad_handle, dev_id);
                }
                daemon_log(LOG_LEVEL_INFO, "Physical DS4 [user=0x%X, handle=0x%X]: scePadGetDeviceId() = 0x%08X, dev_id=0x%llX",
                           uid, pad_handle, r_id, (unsigned long long)dev_id[0]);
            }
            if (!is_valid_dev_id(dev_id[0]) && p_sceHidControlGetDeviceId) {
                dev_id[0] = 0;
                int r_hid = p_sceHidControlGetDeviceId(pad_handle, dev_id);
                daemon_log(LOG_LEVEL_INFO, "Physical DS4 [user=0x%X, handle=0x%X]: sceHidControlGetDeviceId() = 0x%08X, dev_id=0x%llX",
                           uid, pad_handle, r_hid, (unsigned long long)dev_id[0]);
            }
            if (!is_valid_dev_id(dev_id[0]) && p_sceMbusResolveByHandle) {
                dev_id[0] = 0;
                int r_mbus = p_sceMbusResolveByHandle(pad_handle, dev_id);
                daemon_log(LOG_LEVEL_INFO, "Physical DS4 [user=0x%X, handle=0x%X]: sceMbusResolveByHandle() = 0x%08X, dev_id=0x%llX",
                           uid, pad_handle, r_mbus, (unsigned long long)dev_id[0]);
            }

            // Always attempt direct handle-based disconnect APIs first
            if (p_scePadDisconnectPort) {
                int r = p_scePadDisconnectPort(pad_handle);
                daemon_log(LOG_LEVEL_INFO, "scePadDisconnectPort(handle=0x%X) = 0x%08X", pad_handle, r);
                if (r == 0) any_disconnected = true;
            }
            if (p_sceHidControlDisconnectPort) {
                int r = p_sceHidControlDisconnectPort(pad_handle);
                daemon_log(LOG_LEVEL_INFO, "sceHidControlDisconnectPort(handle=0x%X) = 0x%08X", pad_handle, r);
                if (r == 0) any_disconnected = true;
            }
            if (p_sceHidControlDisconnectHandle) {
                int r = p_sceHidControlDisconnectHandle(pad_handle);
                daemon_log(LOG_LEVEL_INFO, "sceHidControlDisconnectHandle(handle=0x%X) = 0x%08X", pad_handle, r);
                if (r == 0) any_disconnected = true;
            }
            if (p_scePadDisconnectDevice) {
                int r = p_scePadDisconnectDevice(pad_handle);
                daemon_log(LOG_LEVEL_INFO, "scePadDisconnectDevice(handle=0x%X) = 0x%08X", pad_handle, r);
                if (r == 0) any_disconnected = true;
            }

            if (is_valid_dev_id(dev_id[0])) {
                daemon_log(LOG_LEVEL_INFO, "Powering off physical DS4 for user 0x%X (handle=0x%X, dev_id=0x%X)...",
                           uid, pad_handle, (int32_t)dev_id[0]);
                if (p_sceMbusDisconnectDevice) {
                    int r = p_sceMbusDisconnectDevice((int32_t)dev_id[0]);
                    daemon_log(LOG_LEVEL_INFO, "sceMbusDisconnectDevice(0x%X) = 0x%08X", (int32_t)dev_id[0], r);
                }
                if (p_sceHidControlDisconnectDevice) {
                    int r = p_sceHidControlDisconnectDevice((int32_t)dev_id[0]);
                    daemon_log(LOG_LEVEL_INFO, "sceHidControlDisconnectDevice(0x%X) = 0x%08X", (int32_t)dev_id[0], r);
                }
                if (p_scePadDisconnectDevice && (int32_t)dev_id[0] != pad_handle) {
                    int r = p_scePadDisconnectDevice((int32_t)dev_id[0]);
                    daemon_log(LOG_LEVEL_INFO, "scePadDisconnectDevice(dev_id=0x%X) = 0x%08X", (int32_t)dev_id[0], r);
                }
                any_disconnected = true;
            }

            if (opened_temp && p_scePadClose) {
                p_scePadClose(pad_handle);
            }
        }
    }

    if (any_disconnected) {
        // Wait 100ms for Bluetooth/Mbus stack to complete physical DS4 power-off
        daemon_sys_usleep(100000);
    }
}

static bool vpad_uid_valid(SceUserServiceUserId uid);
static bool vpad_uid_already_bound(SceUserServiceUserId uid, int exclude_slot);
static void vpad_sync_copilots_for(int target);

static int vpad_bind_user_slot(int slot_idx, ConfigMode mode, int *out_slot, char *out_username, size_t username_len) {
    if (slot_idx < 0 || slot_idx >= VPAD_MAX_SLOTS || !g_slots[slot_idx].active || g_slots[slot_idx].handle < 0) {
        return -1;
    }

    init_user_service();

    SceUserServiceLoginUserIdList list;
    memset(&list, 0, sizeof(list));
    for (int i = 0; i < SCE_USER_SERVICE_MAX_LOGIN_USERS; i++) {
        list.userId[i] = SCE_USER_SERVICE_USER_ID_INVALID;
    }

    if (p_sceUserServiceGetLoginUserIdList) {
        int r = p_sceUserServiceGetLoginUserIdList(&list);
        daemon_log(LOG_LEVEL_INFO, "sceUserServiceGetLoginUserIdList() = 0x%08X (u0=0x%X, u1=0x%X, u2=0x%X, u3=0x%X)",
                   r, list.userId[0], list.userId[1], list.userId[2], list.userId[3]);
    }

    SceUserServiceUserId valid_users[SCE_USER_SERVICE_MAX_LOGIN_USERS];
    int num_logged_in = 0;
    for (int i = 0; i < SCE_USER_SERVICE_MAX_LOGIN_USERS; i++) {
        if (list.userId[i] != SCE_USER_SERVICE_USER_ID_INVALID &&
            list.userId[i] != 0 &&
            (uint32_t)list.userId[i] != 0xFFFFFFFFU) {
            valid_users[num_logged_in++] = list.userId[i];
        }
    }
    s_last_login_count = num_logged_in;

    SceUserServiceUserId target_user = SCE_USER_SERVICE_USER_ID_INVALID;
    int player_slot = slot_idx + 1;
    bool open_picker = false;

    /*
     * Buzz! handsets ride along on the account in front, in every mode, and
     * never see "Who is using this controller?".
     *
     * A handset that took an account through that picker took it away from the
     * pad that had it -- the console keeps one picker-chosen pad per account.
     * Unplug the hub and the account had no pad at all: the home screen
     * ignored the controller still in your hand until it was switched off and
     * on. sceMbusBindDeviceWithUserId adds a device to an account instead, so
     * the controller you had keeps it and the handsets just join in.
     *
     * Nothing is lost by sharing. The PS2 Buzz! games read each handset from
     * the daemon's party state file (see "party state file" below), not from
     * the account a handset is on.
     */
    if (g_slots[slot_idx].party_handset) {
        SceUserServiceUserId initial = SCE_USER_SERVICE_USER_ID_INVALID;
        if (p_sceUserServiceGetInitialUser &&
            p_sceUserServiceGetInitialUser(&initial) == 0 && vpad_uid_valid(initial)) {
            target_user = initial;
        } else if (num_logged_in > 0) {
            target_user = valid_users[0];
        }
        if (vpad_uid_valid(target_user)) {
            player_slot = 1;
            daemon_log(LOG_LEVEL_INFO, "Virtual slot %d (Buzz! handset): sharing user 0x%08X, no profile picker",
                       slot_idx, target_user);
        } else if (mode != CONFIG_MODE_AUTO) {
            // Nobody signed in yet: the picker is the sign-in screen.
            open_picker = true;
        }
    }

    // In AUTO mode, never force sceMbusBindDeviceWithUserId:
    // always let the user choose the profile via the native Orbis OS "Who is using this controller?" screen.
    if (mode == CONFIG_MODE_AUTO && !vpad_uid_valid(target_user)) {
        int player_slot = slot_idx + 1;
        g_slots[slot_idx].assigned_slot = player_slot;
        if (g_slots[slot_idx].assigned_username[0] == '\0') {
            snprintf(g_slots[slot_idx].assigned_username, sizeof(g_slots[slot_idx].assigned_username), "User %d", player_slot);
        }
        if (slot_idx == 0) {
            s_assigned_slot = player_slot;
            strncpy(s_assigned_username, g_slots[slot_idx].assigned_username, sizeof(s_assigned_username) - 1);
            s_assigned_username[sizeof(s_assigned_username) - 1] = '\0';
        }
        if (out_slot) *out_slot = player_slot;
        if (out_username && username_len > 0) {
            strncpy(out_username, g_slots[slot_idx].assigned_username, username_len - 1);
            out_username[username_len - 1] = '\0';
        }
        return 0;
    }

    if (g_slots[slot_idx].party_handset) {
        // decided above
    } else if (mode == CONFIG_MODE_SECONDARY) {
        // Explicitly forced to Player 2 (coexistence with physical DS4 on Player 1)
        int user_idx = slot_idx + 1;
        if (num_logged_in > user_idx) {
            target_user = valid_users[user_idx];
            player_slot = user_idx + 1;
        } else if (num_logged_in >= 2) {
            target_user = valid_users[1];
            player_slot = 2;
        } else {
            // Only 1 user logged in: leave unbound and trigger user picker so P2 can log in
            target_user = SCE_USER_SERVICE_USER_ID_INVALID;
            player_slot = 2;
            open_picker = true;
        }
    } else if (mode == CONFIG_MODE_MERGE) {
        // Explicitly forced to Player 1
        if (num_logged_in >= 1) {
            target_user = valid_users[0];
            player_slot = 1;
        }
    }

    if (!open_picker && target_user == SCE_USER_SERVICE_USER_ID_INVALID && p_sceUserServiceGetInitialUser) {
        /*
         * The initial user belongs to whoever took it first. A pad that finds
         * the account already taken stays unbound, which is what puts the
         * native "Who is using this controller?" screen in front of it.
         * (Buzz! handsets are the exception, handled above: they share.)
         */
        SceUserServiceUserId initial = SCE_USER_SERVICE_USER_ID_INVALID;
        if (p_sceUserServiceGetInitialUser(&initial) == 0 && vpad_uid_valid(initial) &&
            !vpad_uid_already_bound(initial, slot_idx)) {
            target_user = initial;
            player_slot = 1;
        } else {
            open_picker = true;
            daemon_log(LOG_LEVEL_INFO, "Virtual slot %d: initial user 0x%08X already in use — leaving unbound for the profile picker",
                       slot_idx, initial);
        }
    }

    g_slots[slot_idx].assigned_slot = player_slot;
    g_slots[slot_idx].bound_user_id = target_user;
    g_slots[slot_idx].needs_user_picker = open_picker;
    g_slots[slot_idx].assigned_username[0] = '\0';

    if (target_user != SCE_USER_SERVICE_USER_ID_INVALID && p_sceUserServiceGetUserName) {
        p_sceUserServiceGetUserName(target_user, g_slots[slot_idx].assigned_username, sizeof(g_slots[slot_idx].assigned_username));
    }
    if (g_slots[slot_idx].assigned_username[0] == '\0') {
        snprintf(g_slots[slot_idx].assigned_username, sizeof(g_slots[slot_idx].assigned_username), "User %d", player_slot);
    }

    if (slot_idx == 0) {
        s_assigned_slot = player_slot;
        strncpy(s_assigned_username, g_slots[slot_idx].assigned_username, sizeof(s_assigned_username) - 1);
        s_assigned_username[sizeof(s_assigned_username) - 1] = '\0';
    }

    if (target_user != SCE_USER_SERVICE_USER_ID_INVALID && p_sceMbusBindDeviceWithUserId) {
        int r = p_sceMbusBindDeviceWithUserId(g_slots[slot_idx].handle, target_user);
        daemon_log(LOG_LEVEL_INFO, "sceMbusBindDeviceWithUserId(slot=%d, handle=0x%X, user=0x%08X, player=%d, name='%s') = 0x%08X",
                   slot_idx, g_slots[slot_idx].handle, target_user, player_slot, g_slots[slot_idx].assigned_username, r);
        if (r == 0) {
            if (p_sceUserServiceGetUserColor) {
                int ucol = -1;
                if (p_sceUserServiceGetUserColor(target_user, &ucol) == 0 && ucol >= 0 && ucol < 4) {
                    player_slot = ucol + 1;
                    g_slots[slot_idx].assigned_slot = player_slot;
                }
            }
            g_slots[slot_idx].user_identified = true;
            g_slots[slot_idx].user_notified = true;
        } else if (r < 0) {
            daemon_log(LOG_LEVEL_WARN, "sceMbusBindDeviceWithUserId failed (0x%08X) — falling back to PS button pulse", r);
            vpad_pulse_ps_button_slot(slot_idx);
        }
    } else {
        daemon_log(LOG_LEVEL_INFO, "Virtual DS4 slot %d awaiting user selection (mode=%d, player=%d)",
                   slot_idx, mode, player_slot);
        if (mode != CONFIG_MODE_AUTO) {
            vpad_pulse_ps_button_slot(slot_idx);
        }
    }

    // Buzz! handsets riding this pad (see vpad_slot_open_dev_ex) follow its account.
    vpad_sync_copilots_for(slot_idx);

    if (out_slot) *out_slot = player_slot;
    if (out_username && username_len > 0) {
        strncpy(out_username, g_slots[slot_idx].assigned_username, username_len - 1);
        out_username[username_len - 1] = '\0';
    }

    return 0;
}

int vpad_bind_user(ConfigMode mode, int *out_slot, char *out_username, size_t username_len) {
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (g_slots[i].active) {
            return vpad_bind_user_slot(i, mode, out_slot, out_username, username_len);
        }
    }
    return -1;
}

void vpad_pulse_ps_button_slot(int slot) {
    if (slot < 0 || slot >= VPAD_MAX_SLOTS || !g_slots[slot].active || g_slots[slot].handle < 0 || !p_scePadVirtualDeviceInsertData) {
        return;
    }
    daemon_log(LOG_LEVEL_INFO, "vpad_pulse_ps_button_slot(%d): Scheduling non-blocking PS button pulse (120ms)...", slot);

    uint64_t now = daemon_sys_time_us();
    g_slots[slot].ps_pulse_until_us = now + 120000ULL;
    g_slots[slot].ps_pulse_active = true;

    if (++g_slots[slot].packet_counter == 0) {
        g_slots[slot].packet_counter = 1;
    }

    OrbisPadData pulse;
    memset(&pulse, 0, sizeof(pulse));
    pulse.leftStick.x = 128;
    pulse.leftStick.y = 128;
    pulse.rightStick.x = 128;
    pulse.rightStick.y = 128;
    pulse.connected = 1;
    pulse.count = 1;
    pulse.buttons = DS4_BUTTON_PS;
    pulse.timestamp = now;
    pulse.quat.w = 1.0f;
    pulse.vel.z = 1.0f;

    // Send initial PS button press frame without blocking the polling thread
    p_scePadVirtualDeviceInsertData(g_slots[slot].handle, &pulse);
    g_slots[slot].last_send_time_us = now;
    g_slots[slot].last_sent_data = pulse;
    g_slots[slot].has_sent_first = true;
}

void vpad_pulse_ps_button(void) {
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (g_slots[i].active) {
            vpad_pulse_ps_button_slot(i);
            return;
        }
    }
}

void vpad_reactivate_slot(int slot) {
    if (slot < 0 || slot >= VPAD_MAX_SLOTS || !g_slots[slot].active || g_slots[slot].handle < 0) {
        return;
    }
    if (p_scePadSetConnection) {
        int r = p_scePadSetConnection(g_slots[slot].handle, 1);
        daemon_log(LOG_LEVEL_INFO, "vpad_reactivate_slot(%d): scePadSetConnection(0x%X, 1) = 0x%08X",
                   slot, g_slots[slot].handle, r);
    }
}

int vpad_get_assigned_slot(void) {
    return s_assigned_slot;
}

const char* vpad_get_assigned_user(void) {
    return s_assigned_username;
}

static void vpad_sync_global_handle(void) {
    bool any_active = false;
    int first_hw = -1;
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (g_slots[i].active) {
            any_active = true;
            if (!g_slots[i].is_copilot && g_slots[i].handle >= 0 && first_hw < 0) {
                first_hw = g_slots[i].handle;
            }
        }
    }
    g_vpad_active = any_active;
    g_vpad_handle = first_hw;
}

static void vpad_delete_kernel_handle_only(int slot) {
    if (slot < 0 || slot >= VPAD_MAX_SLOTS) return;
    int handle = g_slots[slot].handle;
    if (handle >= 0) {
        if (p_scePadSetConnection) {
            p_scePadSetConnection(handle, 0);
        }
        if (p_sceMbusDisconnectDevice) {
            p_sceMbusDisconnectDevice(handle);
        }
        daemon_sys_usleep(30000);
        if (p_scePadVirtualDeviceDeleteDevice) {
            p_scePadVirtualDeviceDeleteDevice(handle);
        }
        s_last_close_device_us = daemon_sys_time_us();
    }
    g_slots[slot].handle = -1;
    vpad_sync_global_handle();
}

static int vpad_count_copilots_for(int target_slot) {
    int n = 0;
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (g_slots[i].active && g_slots[i].is_copilot && g_slots[i].copilot_target_slot == target_slot) {
            n++;
        }
    }
    return n;
}

static int vpad_pick_copilot_target(int exclude_slot) {
    int best_confirmed = -1;
    int best_conf_score = 0x7FFFFFFF;
    int best_any = -1;
    int best_any_score = 0x7FFFFFFF;

    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (i == exclude_slot) continue;
        if (!g_slots[i].active || g_slots[i].is_copilot || g_slots[i].handle < 0) continue;
        int cps = vpad_count_copilots_for(i);
        int pslot = (g_slots[i].assigned_slot > 0) ? g_slots[i].assigned_slot : (i + 1);
        int score = cps * 100 + pslot;
        if (g_slots[i].user_identified) {
            if (score < best_conf_score) {
                best_conf_score = score;
                best_confirmed = i;
            }
        } else {
            if (score < best_any_score) {
                best_any_score = score;
                best_any = i;
            }
        }
    }
    return (best_confirmed >= 0) ? best_confirmed : best_any;
}

static void vpad_format_copilot_name(int slot, int target) {
    const char *base = (target >= 0 && target < VPAD_MAX_SLOTS && g_slots[target].assigned_username[0] != '\0')
        ? g_slots[target].assigned_username : "Player";
    char tmp[36];
    strncpy(tmp, base, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';
    if (g_slots[slot].party_handset && target >= 0 && target < VPAD_MAX_SLOTS && g_slots[target].party_handset) {
        // A Buzz! handset riding its hub's pad is just on that account.
        snprintf(g_slots[slot].assigned_username, sizeof(g_slots[slot].assigned_username), "%s", tmp);
        return;
    }
    snprintf(g_slots[slot].assigned_username, sizeof(g_slots[slot].assigned_username), "Co-Pilot -> %s", tmp);
}

static void vpad_sync_copilots_for(int target) {
    if (target < 0 || target >= VPAD_MAX_SLOTS) return;
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (g_slots[i].active && g_slots[i].is_copilot && g_slots[i].copilot_target_slot == target) {
            g_slots[i].bound_user_id = g_slots[target].bound_user_id;
            g_slots[i].assigned_slot = g_slots[target].assigned_slot;
            g_slots[i].user_identified = g_slots[target].user_identified;
            vpad_format_copilot_name(i, target);
        }
    }
}

static bool vpad_convert_to_copilot(int slot, int target, const char *reason, bool notify) {
    if (slot < 0 || slot >= VPAD_MAX_SLOTS || target < 0 || target >= VPAD_MAX_SLOTS || slot == target) {
        return false;
    }
    if (!g_slots[target].active || g_slots[target].is_copilot || g_slots[target].handle < 0) {
        return false;
    }

    if (g_slots[slot].handle >= 0) {
        vpad_delete_kernel_handle_only(slot);
    }

    g_slots[slot].active = true;
    g_slots[slot].is_copilot = true;
    g_slots[slot].copilot_target_slot = target;
    g_slots[slot].bound_user_id = g_slots[target].bound_user_id;
    g_slots[slot].assigned_slot = g_slots[target].assigned_slot;
    g_slots[slot].user_identified = true;
    g_slots[slot].user_notified = true;
    g_slots[slot].ps_pulse_active = false;
    g_slots[slot].remote_slot_hint = -1;
    vpad_format_copilot_name(slot, target);

    // Repoint any existing Co-Pilots that targeted 'slot' onto 'target' so they don't orphan
    for (int k = 0; k < VPAD_MAX_SLOTS; k++) {
        if (k != slot && k != target && g_slots[k].active && g_slots[k].is_copilot &&
            g_slots[k].copilot_target_slot == slot) {
            g_slots[k].copilot_target_slot = target;
        }
    }
    vpad_sync_copilots_for(target);

    daemon_log(LOG_LEVEL_INFO,
               "Virtual slot %d converted to Co-Pilot -> Slot %d (Player %d, '%s', reason=%s)",
               slot, target, g_slots[slot].assigned_slot, g_slots[target].assigned_username,
               reason ? reason : "overflow");
    if (notify) {
        daemon_notify("MorylePad: %s -> Co-Pilot P%d (%s)",
                      reason ? reason : "Overflow",
                      g_slots[slot].assigned_slot,
                      g_slots[target].assigned_username);
    }
    bt_driver_write_status();
    bt_driver_refresh_settings();
    return true;
}

static int vpad_pick_idle_victim(int exclude_slot, uint64_t now_us, bool confirmed_only) {
    int best_unconfirmed = -1;
    uint64_t oldest_unconfirmed_ts = UINT64_MAX;
    int best_idle = -1;
    uint64_t oldest_input_ts = UINT64_MAX;

    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (i == exclude_slot || !g_slots[i].active || g_slots[i].is_copilot || g_slots[i].handle < 0) continue;
        if (confirmed_only && !g_slots[i].user_identified) continue;
        if (!confirmed_only && !g_slots[i].user_identified && g_slots[i].opened_at_us != 0 &&
            (now_us - g_slots[i].opened_at_us) >= 3000000ULL) {
            if (g_slots[i].opened_at_us < oldest_unconfirmed_ts) {
                oldest_unconfirmed_ts = g_slots[i].opened_at_us;
                best_unconfirmed = i;
            }
        }
        uint64_t act_ts = (g_slots[i].last_input_rx_us != 0) ? g_slots[i].last_input_rx_us : g_slots[i].opened_at_us;
        if (act_ts < oldest_input_ts) {
            oldest_input_ts = act_ts;
            best_idle = i;
        }
    }
    if (!confirmed_only && best_unconfirmed >= 0) return best_unconfirmed;
    return best_idle;
}

static bool vpad_promote_copilot_slot(int slot) {
    if (s_shutting_down) return false;
    if (slot < 0 || slot >= VPAD_MAX_SLOTS || !g_slots[slot].active || !g_slots[slot].is_copilot) {
        return false;
    }

    if (p_scePadVirtualDeviceAddDevice) {
        ScePadVirtualDeviceParam param;
        memset(&param, 0, sizeof(param));
        param.size = sizeof(param);
        param.type = 1;
        param.flags = 0;

        int vHandle = -1;
        int ret = p_scePadVirtualDeviceAddDevice(&param, &vHandle);
        if (ret < 0 || vHandle < 0) {
            if (vpad_elevate_creds(0) == 0) {
                ret = p_scePadVirtualDeviceAddDevice(&param, &vHandle);
                vpad_elevate_creds(1);
            }
        }
        if (ret == 0 && vHandle >= 0) {
            g_slots[slot].handle = vHandle;
            g_slots[slot].is_copilot = false;
            g_slots[slot].copilot_target_slot = -1;
            g_slots[slot].bound_user_id = SCE_USER_SERVICE_USER_ID_INVALID;
            g_slots[slot].user_identified = false;
            g_slots[slot].user_notified = false;
            g_slots[slot].remote_slot_hint = -1;
            g_slots[slot].has_sent_first = false;
            memset(&g_slots[slot].last_sent_data, 0, sizeof(OrbisPadData));
            g_slots[slot].last_color_r = 0;
            g_slots[slot].last_color_g = 0;
            g_slots[slot].last_color_b = 0;
            g_slots[slot].last_rumble_lg = 0;
            g_slots[slot].last_rumble_sm = 0;
            g_slots[slot].last_raw_rumble_lg = 0;
            g_slots[slot].last_raw_rumble_sm = 0;
            g_slots[slot].last_rumble_change_us = 0;
            g_slots[slot].last_rumble_send_us = 0;
            g_slots[slot].stop_retries_remaining = 0;
            g_slots[slot].insert_failures = 0;
            g_slots[slot].last_ps_state = 0;
            g_slots[slot].ps_pulse_active = false;
            g_slots[slot].ps_pulse_until_us = 0;
            g_slots[slot].opened_at_us = daemon_sys_time_us();
            g_slots[slot].assigned_slot = slot + 1;
            snprintf(g_slots[slot].assigned_username, sizeof(g_slots[slot].assigned_username), "Selecting Profile...");
            vpad_sync_global_handle();
            s_last_add_device_us = g_slots[slot].opened_at_us;
            if (p_scePadSetConnection) {
                p_scePadSetConnection(vHandle, 1);
            }
            if (g_daemon_config.mode != CONFIG_MODE_AUTO || g_slots[slot].party_handset) {
                vpad_bind_user_slot(slot, g_daemon_config.mode, NULL, NULL, 0);
            }
            daemon_log(LOG_LEVEL_INFO, "Co-Pilot Slot %d promoted to hardware Virtual DS4 (handle=0x%X)", slot, vHandle);
            daemon_notify("MorylePad: Pad Promoted to Free Player Slot (Select Profile)");
            bt_driver_write_status();
            bt_driver_refresh_settings();
            return true;
        }
    }

    int next_target = vpad_pick_copilot_target(slot);
    if (next_target >= 0) {
        return vpad_convert_to_copilot(slot, next_target, "Re-Routed", true);
    }
    return false;
}

/*
 * ------------------------------------------------------------ cancelled picker
 *
 * Switch on a pad and the console asks "Who is using this controller?". Back
 * out of that with Circle and the console hands the pad to an account that is
 * already signed in anyway, so a pad nobody wanted ends up driving someone
 * else's player. A pad whose picker was cancelled is parked instead: it stays
 * connected but every button except PS reads as released, so it drives nobody.
 * Pressing PS on it re-plugs its virtual device, which puts a fresh picker on
 * screen, and the pad joins whoever is picked there.
 */
static bool vpad_picker_was_cancelled(int s, uint64_t now) {
    if (g_slots[s].party_handset || g_slots[s].is_copilot) return false;
    // Circle with no Cross at all since the pad appeared: nothing was ever picked. One Cross, and the
    // pad is treated as picked for good -- a later Circle in a game must never park a pad in use.
    uint64_t c = g_slots[s].picker_circle_us;
    if (c == 0 || now - c > 5000000ULL) return false;
    return g_slots[s].picker_cross_us == 0;
}

static void vpad_park_slot(int s, SceUserServiceUserId uid) {
    if (g_slots[s].parked) return;
    g_slots[s].parked = true;
    g_slots[s].parked_ps_down = false;
    g_slots[s].remote_slot_hint = -1;
    g_slots[s].hint_pending = 0;
    snprintf(g_slots[s].assigned_username, sizeof(g_slots[s].assigned_username), "No profile (press PS)");
    daemon_log(LOG_LEVEL_INFO, "Virtual slot %d: profile picker cancelled -- not taking user 0x%08X, pad parked until PS",
               s, uid);
    daemon_notify("MRL Pad's: Controller not signed in. Press PS on it to pick a profile.");
    bt_driver_write_status();
}

static bool vpad_replug_for_picker(int s) {
    if (s_shutting_down || !p_scePadVirtualDeviceAddDevice) return false;
    vpad_delete_kernel_handle_only(s);
    daemon_sys_usleep(400000); // let SceMbus finish DEVICE_REMOVED first

    ScePadVirtualDeviceParam param;
    memset(&param, 0, sizeof(param));
    param.size = sizeof(param);
    param.type = 1;
    param.flags = 0;

    int vHandle = -1;
    int ret = -1;
    for (int attempt = 0; attempt < 3 && (ret < 0 || vHandle < 0); attempt++) {
        if (attempt > 0) daemon_sys_usleep(300000);
        ret = p_scePadVirtualDeviceAddDevice(&param, &vHandle);
        if (ret < 0 || vHandle < 0) {
            if (vpad_elevate_creds(0) == 0) {
                ret = p_scePadVirtualDeviceAddDevice(&param, &vHandle);
                vpad_elevate_creds(1);
            }
        }
    }
    if (ret < 0 || vHandle < 0) {
        daemon_log(LOG_LEVEL_ERROR, "Virtual slot %d: re-plug for the profile picker failed (0x%08X)", s, ret);
        return false;
    }

    g_slots[s].handle = vHandle;
    g_slots[s].parked = false;
    g_slots[s].parked_ps_down = false;
    g_slots[s].picker_circle_us = 0;
    g_slots[s].picker_cross_us = 0;
    g_slots[s].bound_user_id = SCE_USER_SERVICE_USER_ID_INVALID;
    g_slots[s].user_identified = false;
    g_slots[s].user_notified = false;
    g_slots[s].remote_slot_hint = -1;
    g_slots[s].hint_pending = 0;
    g_slots[s].hint_conflict_logged = false;
    g_slots[s].has_sent_first = false;
    memset(&g_slots[s].last_sent_data, 0, sizeof(OrbisPadData));
    g_slots[s].last_color_r = 0;
    g_slots[s].last_color_g = 0;
    g_slots[s].last_color_b = 0;
    g_slots[s].insert_failures = 0;
    g_slots[s].last_ps_state = 0;
    g_slots[s].ps_pulse_active = false;
    g_slots[s].ps_pulse_until_us = 0;
    g_slots[s].opened_at_us = daemon_sys_time_us();
    snprintf(g_slots[s].assigned_username, sizeof(g_slots[s].assigned_username), "Selecting Profile...");
    vpad_sync_global_handle();
    s_last_add_device_us = g_slots[s].opened_at_us;
    if (p_scePadSetConnection) {
        p_scePadSetConnection(vHandle, 1);
    }
    daemon_log(LOG_LEVEL_INFO, "Virtual slot %d re-plugged (handle=0x%X): profile picker on screen", s, vHandle);
    bt_driver_write_status();
    return true;
}

static bool vpad_uid_valid(SceUserServiceUserId uid) {
    return (uid != SCE_USER_SERVICE_USER_ID_INVALID && uid != 0 && (uint32_t)uid != 0xFFFFFFFFU);
}

static bool vpad_uid_already_bound(SceUserServiceUserId uid, int exclude_slot) {
    if (!vpad_uid_valid(uid)) return false;
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (i != exclude_slot && g_slots[i].active && g_slots[i].bound_user_id == uid) {
            return true;
        }
    }
    return false;
}

static bool vpad_assign_slot_to_user(int s, SceUserServiceUserId uid, int slot_num_1based) {
    if (s < 0 || s >= VPAD_MAX_SLOTS || !g_slots[s].active || g_slots[s].is_copilot || !vpad_uid_valid(uid)) return false;
    g_slots[s].bound_user_id = uid;
    g_slots[s].assigned_slot = slot_num_1based;
    g_slots[s].user_identified = true;
    g_slots[s].assigned_username[0] = '\0';
    if (p_sceUserServiceGetUserName) {
        p_sceUserServiceGetUserName(uid, g_slots[s].assigned_username, sizeof(g_slots[s].assigned_username));
    }
    if (g_slots[s].assigned_username[0] == '\0') {
        snprintf(g_slots[s].assigned_username, sizeof(g_slots[s].assigned_username), "User %d", slot_num_1based);
    }
    if (s == 0) {
        s_assigned_slot = g_slots[s].assigned_slot;
        strncpy(s_assigned_username, g_slots[s].assigned_username, sizeof(s_assigned_username) - 1);
        s_assigned_username[sizeof(s_assigned_username) - 1] = '\0';
    }
    vpad_sync_copilots_for(s);
    if (!g_slots[s].user_notified) {
        g_slots[s].user_notified = true;
        daemon_notify_icon(g_slots[s].party_handset ? "buzz" : NULL, "MorylePad: Player %d -> %s Connected",
                      g_slots[s].assigned_slot, g_slots[s].assigned_username);
    }
    daemon_log(LOG_LEVEL_INFO, "Virtual DS4 slot %d bound to Player %d ('%s', uid=0x%08X)",
               s, g_slots[s].assigned_slot, g_slots[s].assigned_username, uid);
    // Diagnostic, off unless audio_probe = 1: this is the first moment a real
    // userId exists for a virtual pad, which is what sceAudioOutOpen wants.
    audio_probe_run(uid, g_slots[s].assigned_slot);
    return true;
}

void vpad_check_user_rebind(ConfigMode mode) {
    if (!g_vpad_active || g_vpad_handle < 0 || !p_sceUserServiceGetLoginUserIdList) {
        return;
    }

    SceUserServiceLoginUserIdList list;
    memset(&list, 0, sizeof(list));
    for (int i = 0; i < SCE_USER_SERVICE_MAX_LOGIN_USERS; i++) {
        list.userId[i] = SCE_USER_SERVICE_USER_ID_INVALID;
    }
    if (p_sceUserServiceGetLoginUserIdList(&list) == 0) {
        int num_logged_in = 0;
        for (int i = 0; i < SCE_USER_SERVICE_MAX_LOGIN_USERS; i++) {
            if (vpad_uid_valid(list.userId[i])) {
                num_logged_in++;
            } else {
                list.userId[i] = SCE_USER_SERVICE_USER_ID_INVALID;
            }
        }

        if (!s_prev_login_init) {
            for (int i = 0; i < SCE_USER_SERVICE_MAX_LOGIN_USERS; i++) {
                s_prev_login_users[i] = list.userId[i];
            }
            s_prev_login_init = true;
        }

        bool meta_changed = false;
        for (int s = 0; s < VPAD_MAX_SLOTS; s++) {
            if (!g_slots[s].active) continue;
            if (vpad_uid_valid(g_slots[s].bound_user_id) && !g_slots[s].is_copilot) {
                bool still_in = false;
                for (int u = 0; u < SCE_USER_SERVICE_MAX_LOGIN_USERS; u++) {
                    if (list.userId[u] == g_slots[s].bound_user_id) {
                        int actual_pslot = u + 1;
                        if (p_sceUserServiceGetUserColor) {
                            int ucol = -1;
                            if (p_sceUserServiceGetUserColor(list.userId[u], &ucol) == 0 && ucol >= 0 && ucol < 4) {
                                actual_pslot = ucol + 1;
                            }
                        }
                        if (g_slots[s].assigned_slot != actual_pslot) {
                            g_slots[s].assigned_slot = actual_pslot;
                            vpad_sync_copilots_for(s);
                            meta_changed = true;
                        }
                        still_in = true;
                        break;
                    }
                }
                if (!still_in) {
                    g_slots[s].bound_user_id = SCE_USER_SERVICE_USER_ID_INVALID;
                    g_slots[s].user_identified = false;
                    g_slots[s].user_notified = false;
                    g_slots[s].remote_slot_hint = -1;
                    vpad_sync_copilots_for(s);
                    meta_changed = true;
                }
            }
        }

        // Step 1: Match newly signed-in users (!was_present) to unbound virtual hardware slots
        for (int u = 0; u < SCE_USER_SERVICE_MAX_LOGIN_USERS; u++) {
            SceUserServiceUserId uid = list.userId[u];
            if (!vpad_uid_valid(uid) || vpad_uid_already_bound(uid, -1)) continue;
            bool was_present = false;
            for (int k = 0; k < SCE_USER_SERVICE_MAX_LOGIN_USERS; k++) {
                if (s_prev_login_users[k] == uid) {
                    was_present = true;
                    break;
                }
            }
            if (!was_present) {
                int chosen = -1;
                for (int s = 0; s < VPAD_MAX_SLOTS; s++) {
                    if (g_slots[s].active && !g_slots[s].is_copilot && !g_slots[s].user_identified && !g_slots[s].parked && g_slots[s].remote_slot_hint == u) {
                        chosen = s;
                        break;
                    }
                }
                if (chosen < 0) {
                    for (int s = 0; s < VPAD_MAX_SLOTS; s++) {
                        if (g_slots[s].active && !g_slots[s].is_copilot && !g_slots[s].user_identified && !g_slots[s].parked) {
                            chosen = s;
                            break;
                        }
                    }
                }
                if (chosen >= 0) {
                    int actual_pslot = u + 1;
                    if (p_sceUserServiceGetUserColor) {
                        int ucol = -1;
                        if (p_sceUserServiceGetUserColor(uid, &ucol) == 0 && ucol >= 0 && ucol < 4) {
                            actual_pslot = ucol + 1;
                        }
                    }
                    if (vpad_assign_slot_to_user(chosen, uid, actual_pslot)) {
                        meta_changed = true;
                    }
                }
            }
        }

        // Step 2: Match already-signed-in users via PS4 lightbar color / sceUserServiceGetUserColor,
        // clean up displaced slots without leaking kernel handles, and handle >4 controller overflow!
        uint64_t now_rebind = daemon_sys_time_us();
        for (int s = 0; s < VPAD_MAX_SLOTS; s++) {
            if (!g_slots[s].active || g_slots[s].is_copilot || g_slots[s].user_identified || g_slots[s].parked) continue;
            int hint = g_slots[s].remote_slot_hint;
            if (hint >= 0 && hint < SCE_USER_SERVICE_MAX_LOGIN_USERS) {
                SceUserServiceUserId uid = SCE_USER_SERVICE_USER_ID_INVALID;
                int matched_u = hint;
                if (p_sceUserServiceGetUserColor) {
                    for (int u = 0; u < SCE_USER_SERVICE_MAX_LOGIN_USERS; u++) {
                        if (!vpad_uid_valid(list.userId[u])) continue;
                        int ucol = -1;
                        if (p_sceUserServiceGetUserColor(list.userId[u], &ucol) == 0 && ucol == hint) {
                            uid = list.userId[u];
                            matched_u = u;
                            break;
                        }
                    }
                }
                int actual_pslot = matched_u + 1;
                if (p_sceUserServiceGetUserColor) {
                    int ucol = -1;
                    if (p_sceUserServiceGetUserColor(uid, &ucol) == 0 && ucol >= 0 && ucol < 4) {
                        actual_pslot = ucol + 1;
                    }
                } else {
                    if (!vpad_uid_valid(uid)) {
                        uid = list.userId[hint];
                        actual_pslot = hint + 1;
                    }
                }
                if (vpad_uid_valid(uid)) {
                    /*
                     * Buzz! handsets share the account in front (see
                     * vpad_bind_user_slot). A handset joining an account takes
                     * it from nobody, and a pad picking an account handsets are
                     * on does not push them off it.
                     */
                    if (g_slots[s].party_handset) {
                        if (vpad_assign_slot_to_user(s, uid, actual_pslot)) meta_changed = true;
                        continue;
                    }
                    // The picker was backed out of: whatever account the pad landed on, it was not chosen.
                    if (vpad_picker_was_cancelled(s, now_rebind)) {
                        vpad_park_slot(s, uid);
                        meta_changed = true;
                        continue;
                    }
                    /*
                     * Every other pad is its own controller, as on a PC with
                     * DS4Windows. The colour is only a guess at who picked this
                     * pad -- a pad that was just switched on glows blue, the
                     * colour of Player 1, before anyone has picked anything.
                     * That guess used to win: it took the account from the pad
                     * that really had it and folded that pad into the new one
                     * as a Co-Pilot, so two people drove one player and the
                     * second account had no controller. A guess that lands on
                     * an account another live pad already has is now ignored;
                     * the pad keeps waiting for its own colour.
                     */
                    int holder = -1;
                    for (int k = 0; k < VPAD_MAX_SLOTS; k++) {
                        if (k != s && g_slots[k].active && !g_slots[k].is_copilot && !g_slots[k].party_handset &&
                            g_slots[k].handle >= 0 && g_slots[k].bound_user_id == uid) {
                            holder = k;
                            break;
                        }
                    }
                    if (holder >= 0) {
                        if (!g_slots[s].hint_conflict_logged) {
                            g_slots[s].hint_conflict_logged = true;
                            daemon_log(LOG_LEVEL_INFO,
                                       "Virtual slot %d: light-bar colour points at '%s', which slot %d already has -- waiting for its own profile",
                                       s, g_slots[holder].assigned_username, holder);
                        }
                        g_slots[s].remote_slot_hint = -1;
                        continue;
                    }
                    if (vpad_assign_slot_to_user(s, uid, actual_pslot)) {
                        meta_changed = true;
                        continue;
                    }
                }
            }

            if (mode == CONFIG_MODE_AUTO && g_slots[s].opened_at_us != 0 &&
                (now_rebind - g_slots[s].opened_at_us) >= 8000000ULL) {
                int unbound_slots = 0;
                for (int j = 0; j < VPAD_MAX_SLOTS; j++) {
                    if (g_slots[j].active && !g_slots[j].is_copilot && !g_slots[j].user_identified) unbound_slots++;
                }
                if (unbound_slots == 1 && num_logged_in == 1) {
                    for (int u = 0; u < SCE_USER_SERVICE_MAX_LOGIN_USERS; u++) {
                        SceUserServiceUserId uid = list.userId[u];
                        if (vpad_uid_valid(uid) && !vpad_uid_already_bound(uid, s)) {
                            if (!g_slots[s].party_handset &&
                                g_slots[s].picker_circle_us != 0 && g_slots[s].picker_cross_us == 0) {
                                vpad_park_slot(s, uid);  // its picker was backed out of
                                meta_changed = true;
                                break;
                            }
                            int actual_pslot = u + 1;
                            if (p_sceUserServiceGetUserColor) {
                                int ucol = -1;
                                if (p_sceUserServiceGetUserColor(uid, &ucol) == 0 && ucol >= 0 && ucol < 4) {
                                    actual_pslot = ucol + 1;
                                }
                            }
                            if (vpad_assign_slot_to_user(s, uid, actual_pslot)) {
                                meta_changed = true;
                            }
                            break;
                        }
                    }
                    continue;
                }
            }

            // Overflow Protection: If PS4 already has 4 users signed in (max Orbis OS limit), every one of them
            // already has a live pad of its own, and a 5th+ virtual controller still has no profile after 15 s,
            // attach as Co-Pilot (or evict idle slot). A pad whose owner is still on the profile picker, or
            // that could take a signed-in account nobody is holding, is never folded into someone else.
            int held_users = 0;
            for (int u = 0; u < SCE_USER_SERVICE_MAX_LOGIN_USERS; u++) {
                if (vpad_uid_valid(list.userId[u]) && vpad_uid_already_bound(list.userId[u], s)) held_users++;
            }
            if (num_logged_in >= SCE_USER_SERVICE_MAX_LOGIN_USERS && held_users >= num_logged_in &&
                g_slots[s].opened_at_us != 0 &&
                (now_rebind - g_slots[s].opened_at_us) >= 15000000ULL && g_daemon_config.overflow_mode != 0) {
                if (g_daemon_config.overflow_mode == 1) {
                    int target = vpad_pick_copilot_target(s);
                    if (target >= 0 && vpad_convert_to_copilot(s, target, "4 Users Full", true)) {
                        meta_changed = true;
                        continue;
                    }
                } else if (g_daemon_config.overflow_mode == 2) {
                    int victim = vpad_pick_idle_victim(s, now_rebind, true);
                    if (victim >= 0 && g_slots[victim].user_identified) {
                        daemon_log(LOG_LEVEL_INFO, "Overflow Takeover: converting idle slot %d to Co-Pilot so slot %d can claim profile", victim, s);
                        if (vpad_convert_to_copilot(victim, s, "Takeover Idle", true) || true) {
                            g_slots[s].opened_at_us = now_rebind;
                            vpad_pulse_ps_button_slot(s);
                            meta_changed = true;
                        }
                    }
                }
            }
        }

        for (int i = 0; i < SCE_USER_SERVICE_MAX_LOGIN_USERS; i++) {
            s_prev_login_users[i] = list.userId[i];
        }

        if (meta_changed) {
            bt_driver_write_status();
            bt_driver_refresh_settings();
        }

        if (s_last_login_count == -1) {
            s_last_login_count = num_logged_in;
        } else if (num_logged_in != s_last_login_count) {
            int prev_count = s_last_login_count;
            daemon_log(LOG_LEVEL_INFO, "Logged in user count changed (%d -> %d), updating virtual pad state...",
                       prev_count, num_logged_in);
            s_last_login_count = num_logged_in;
            for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
                if (g_slots[i].active && !g_slots[i].is_copilot && g_slots[i].handle >= 0) {
                    if (g_daemon_config.mode != CONFIG_MODE_AUTO && p_scePadSetConnection) {
                        p_scePadSetConnection(g_slots[i].handle, 1);
                    }
                    if (mode == CONFIG_MODE_AUTO && g_slots[i].party_handset) {
                        // Buzz! handsets follow the account in front, picker-free.
                        if (num_logged_in > 0) vpad_bind_user_slot(i, mode, NULL, NULL, 0);
                    } else if (mode == CONFIG_MODE_AUTO) {
                        if (num_logged_in == 0) {
                            daemon_sys_usleep(100000);
                            vpad_pulse_ps_button_slot(i);
                        }
                    } else {
                        vpad_bind_user_slot(i, mode, NULL, NULL, 0);
                    }
                }
            }
        }
    }
}

static int vpad_ensure_subsystem(void) {
    // 1. Mandatory: libSceMbus must be loaded prior to libScePad
    if (g_hMbus == 0) {
        if (load_prx("libSceMbus.sprx", &g_hMbus) < 0) {
            daemon_log(LOG_LEVEL_WARN, "Failed to load libSceMbus.sprx");
        } else {
            daemon_log(LOG_LEVEL_INFO, "libSceMbus.sprx loaded successfully (handle=0x%X)", g_hMbus);
            daemon_sys_dlsym(g_hMbus, "sceMbusInit", (void**)&p_sceMbusInit);
            daemon_sys_dlsym(g_hMbus, "sceMbusBindDeviceWithUserId", (void**)&p_sceMbusBindDeviceWithUserId);
            daemon_sys_dlsym(g_hMbus, "sceMbusDisconnectDevice", (void**)&p_sceMbusDisconnectDevice);
            daemon_sys_dlsym(g_hMbus, "sceMbusResolveByHandle", (void**)&p_sceMbusResolveByHandle);
            if (p_sceMbusInit) {
                int r = p_sceMbusInit();
                daemon_log(LOG_LEVEL_INFO, "sceMbusInit() = 0x%08X", r);
            }
        }
    }

    // 2. Load libScePad and initialize Pad/Mbus once
    if (g_hPad == 0) {
        if (load_prx("libScePad.sprx", &g_hPad) < 0) {
            daemon_log(LOG_LEVEL_ERROR, "Failed to load libScePad.sprx");
            return -1;
        }
        daemon_log(LOG_LEVEL_INFO, "libScePad.sprx loaded successfully (handle=0x%X)", g_hPad);

        // 3. Resolve Pad Symbols
        daemon_sys_dlsym(g_hPad, "scePadInit", (void**)&p_scePadInit);
        daemon_sys_dlsym(g_hPad, "scePadMbusInit", (void**)&p_scePadMbusInit);
        daemon_sys_dlsym(g_hPad, "scePadSetProcessPrivilege", (void**)&p_scePadSetProcessPrivilege);
        daemon_sys_dlsym(g_hPad, "scePadSetConnection", (void**)&p_scePadSetConnection);
        daemon_sys_dlsym(g_hPad, "scePadVirtualDeviceAddDevice", (void**)&p_scePadVirtualDeviceAddDevice);
        daemon_sys_dlsym(g_hPad, "scePadVirtualDeviceInsertData", (void**)&p_scePadVirtualDeviceInsertData);
        daemon_sys_dlsym(g_hPad, "scePadVirtualDeviceDeleteDevice", (void**)&p_scePadVirtualDeviceDeleteDevice);
        daemon_sys_dlsym(g_hPad, "scePadVirtualDeviceGetRemoteSetting", (void**)&p_scePadVirtualDeviceGetRemoteSetting);
        daemon_sys_dlsym(g_hPad, "scePadGetHandle", (void**)&p_scePadGetHandle);
        daemon_sys_dlsym(g_hPad, "scePadOpen", (void**)&p_scePadOpen);
        daemon_sys_dlsym(g_hPad, "scePadClose", (void**)&p_scePadClose);
        daemon_sys_dlsym(g_hPad, "scePadReadState", (void**)&p_scePadReadState);
        daemon_sys_dlsym(g_hPad, "scePadGetControllerInformation", (void**)&p_scePadGetControllerInformation);
        daemon_sys_dlsym(g_hPad, "scePadGetDeviceId", (void**)&p_scePadGetDeviceId);
        daemon_sys_dlsym(g_hPad, "scePadDisconnectPort", (void**)&p_scePadDisconnectPort);
        daemon_sys_dlsym(g_hPad, "scePadDisconnectDevice", (void**)&p_scePadDisconnectDevice);

        // Fallback: check if sceMbusBindDeviceWithUserId is exported from libScePad
        if (!p_sceMbusBindDeviceWithUserId) {
            daemon_sys_dlsym(g_hPad, "sceMbusBindDeviceWithUserId", (void**)&p_sceMbusBindDeviceWithUserId);
        }

        if (p_scePadInit) {
            int r = p_scePadInit();
            daemon_log(LOG_LEVEL_INFO, "scePadInit() = 0x%08X", r);
            if (r != 0 && (uint32_t)r != 0x80920004U) {
                // Fallback: temporarily elevate only if native credentials were rejected
                daemon_log(LOG_LEVEL_WARN, "scePadInit failed (0x%08X), retrying with temporary credential elevation...", r);
                if (vpad_elevate_creds(0) == 0) {
                    r = p_scePadInit();
                    daemon_log(LOG_LEVEL_INFO, "scePadInit() with elevated creds = 0x%08X", r);
                    vpad_elevate_creds(1);
                }
            }
        }
        if (p_scePadMbusInit) {
            int r = p_scePadMbusInit();
            daemon_log(LOG_LEVEL_INFO, "scePadMbusInit() = 0x%08X", r);
        }
        if (p_scePadSetProcessPrivilege) {
            int r = p_scePadSetProcessPrivilege(1);
            daemon_log(LOG_LEVEL_INFO, "scePadSetProcessPrivilege(1) = 0x%08X", r);
        }
    }

    // Ensure libSceUserService is ALWAYS loaded even in CONFIG_MODE_AUTO so vpad_check_user_rebind works
    init_user_service();

    if (!p_scePadVirtualDeviceAddDevice || !p_scePadVirtualDeviceInsertData) {
        daemon_log(LOG_LEVEL_ERROR, "VirtualDevice APIs not exported by libScePad");
        return -2;
    }

    return 0;
}

int vpad_slot_open_dev(VPadSource source, uint64_t device_key, int *out_slot) {
    return vpad_slot_open_dev_ex(source, device_key, false, out_slot);
}

int vpad_slot_open_dev_ex(VPadSource source, uint64_t device_key, bool party_handset, int *out_slot) {
    if (vpad_ensure_subsystem() != 0) {
        return -1;
    }

    // Check if this physical device already holds a slot
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (g_slots[i].active && g_slots[i].source == source && g_slots[i].device_key == device_key) {
            if (out_slot) *out_slot = i;
            return 0;
        }
    }

    // Find first free slot
    int slot = -1;
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (!g_slots[i].active) {
            slot = i;
            break;
        }
    }

    if (slot < 0) {
        daemon_log(LOG_LEVEL_WARN, "vpad_slot_open: All %d virtual pad slots are occupied", VPAD_MAX_SLOTS);
        return -1;
    }

    /*
     * One Buzz! hub is one controller to the console.
     *
     * The PS4 takes four controllers at a time, its own DualShock 4 included.
     * Giving every handset a pad of its own spent all four on one hub: with a
     * DualShock 4 on, the fourth handset could not get a pad. The handsets all
     * share the account in front anyway, so the first handset that presses
     * something opens the hub's pad and every other handset of that hub rides
     * on it (a Co-Pilot with no kernel device). Each handset still keeps its
     * own slot here -- its own colour bits in the party state file -- so a
     * Buzz! game script still tells the four apart.
     */
    if (party_handset) {
        int host = -1;
        for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
            if (g_slots[i].active && g_slots[i].party_handset && !g_slots[i].is_copilot &&
                g_slots[i].handle >= 0 && g_slots[i].source == source &&
                (g_slots[i].device_key >> 8) == (device_key >> 8)) {
                host = i;
                break;
            }
        }
        if (host >= 0) {
            memset(&g_slots[slot], 0, sizeof(VPadSlotState));
            g_slots[slot].handle = -1;
            g_slots[slot].active = true;
            g_slots[slot].source = source;
            g_slots[slot].device_key = device_key;
            g_slots[slot].bound_user_id = SCE_USER_SERVICE_USER_ID_INVALID;
            g_slots[slot].opened_at_us = daemon_sys_time_us();
            g_slots[slot].last_input_rx_us = g_slots[slot].opened_at_us;
            g_slots[slot].remote_slot_hint = -1;
            g_slots[slot].copilot_target_slot = -1;
            g_slots[slot].party_handset = true;
            vpad_convert_to_copilot(slot, host, "Buzz! hub", false);
            daemon_log(LOG_LEVEL_INFO, "Buzz! handset (key 0x%llX) shares the hub's pad on slot %d -- no extra console controller",
                       (unsigned long long)device_key, host);
            if (out_slot) *out_slot = slot;
            return 0;
        }
    }

    // Settle guards: allow SceLoginMgr time after AddDevice AND allow SceMbus time after DeleteDevice on reconnect
    uint64_t now_open = daemon_sys_time_us();
    if (s_last_close_device_us != 0 && (now_open - s_last_close_device_us) < 400000ULL) {
        return -16; // EBUSY: let Mbus finish DEVICE_REMOVED before reopening profile picker
    }
    if (s_last_add_device_us != 0 && (now_open - s_last_add_device_us) < 1500000ULL) {
        return -16; // EBUSY: defer until SceLoginMgr settles
    }

    // Power off physical DS4 before opening the first virtual pad only when explicitly in MERGE mode.
    // In AUTO mode, the native "Who is using this controller?" user picker handles profile selection
    // and automatically replaces Player 1's DS4 only if the user chooses Player 1's account.
    bool any_prior_active = false;
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (g_slots[i].active) { any_prior_active = true; break; }
    }
    if (!any_prior_active && g_daemon_config.mode == CONFIG_MODE_MERGE && source == VPAD_SOURCE_USB) {
        vpad_poweroff_physical_ds4();
    }

    if (p_sceUserServiceGetLoginUserIdList && !s_prev_login_init) {
        SceUserServiceLoginUserIdList init_list;
        for (int i = 0; i < SCE_USER_SERVICE_MAX_LOGIN_USERS; i++) {
            init_list.userId[i] = SCE_USER_SERVICE_USER_ID_INVALID;
        }
        if (p_sceUserServiceGetLoginUserIdList(&init_list) == 0) {
            for (int i = 0; i < SCE_USER_SERVICE_MAX_LOGIN_USERS; i++) {
                s_prev_login_users[i] = vpad_uid_valid(init_list.userId[i]) ? init_list.userId[i] : SCE_USER_SERVICE_USER_ID_INVALID;
            }
            s_prev_login_init = true;
        }
    }

    ScePadVirtualDeviceParam param;
    memset(&param, 0, sizeof(param));
    param.size = sizeof(param);
    param.type = 1; // Device Type 1 = DualShock 4
    param.flags = 0;

    int vHandle = -1;
    int ret = p_scePadVirtualDeviceAddDevice(&param, &vHandle);
    if (ret < 0 || vHandle < 0) {
        daemon_log(LOG_LEVEL_WARN, "scePadVirtualDeviceAddDevice(type 1) failed for slot %d (0x%08X), retrying with temporary elevation...", slot, ret);
        if (vpad_elevate_creds(0) == 0) {
            ret = p_scePadVirtualDeviceAddDevice(&param, &vHandle);
            vpad_elevate_creds(1);
        }
    }
    if (ret < 0 || vHandle < 0) {
        if (g_daemon_config.overflow_mode == 2) {
            int victim = vpad_pick_idle_victim(slot, daemon_sys_time_us(), false);
            if (victim >= 0) {
                daemon_log(LOG_LEVEL_INFO, "AddDevice failed (0x%08X): closing idle slot %d to free virtual device handle", ret, victim);
                vpad_slot_close(victim);
                daemon_sys_usleep(50000);
                if (vpad_elevate_creds(0) == 0) {
                    ret = p_scePadVirtualDeviceAddDevice(&param, &vHandle);
                    vpad_elevate_creds(1);
                } else {
                    ret = p_scePadVirtualDeviceAddDevice(&param, &vHandle);
                }
            }
        }
    }
    if (ret < 0 || vHandle < 0) {
        if (g_daemon_config.overflow_mode == 1) {
            int target = vpad_pick_copilot_target(slot);
            if (target >= 0) {
                memset(&g_slots[slot], 0, sizeof(VPadSlotState));
                g_slots[slot].handle = -1;
                g_slots[slot].active = true;
                g_slots[slot].source = source;
                g_slots[slot].device_key = device_key;
                g_slots[slot].opened_at_us = daemon_sys_time_us();
                g_slots[slot].last_input_rx_us = g_slots[slot].opened_at_us;
                g_slots[slot].remote_slot_hint = -1;
                g_slots[slot].party_handset = party_handset;
                vpad_convert_to_copilot(slot, target, "4-Pad Cap", true);
                s_last_add_device_us = g_slots[slot].opened_at_us;
                if (out_slot) *out_slot = slot;
                return 0;
            }
        }
        daemon_log(LOG_LEVEL_ERROR, "scePadVirtualDeviceAddDevice(type 1) failed for slot %d: 0x%08X", slot, ret);
        return ret;
    }
    s_last_add_device_us = daemon_sys_time_us();

    memset(&g_slots[slot], 0, sizeof(VPadSlotState));
    g_slots[slot].handle = vHandle;
    g_slots[slot].active = true;
    g_slots[slot].source = source;
    g_slots[slot].device_key = device_key;
    g_slots[slot].bound_user_id = SCE_USER_SERVICE_USER_ID_INVALID;
    g_slots[slot].assigned_slot = slot + 1;
    g_slots[slot].remote_slot_hint = -1;
    g_slots[slot].copilot_target_slot = -1;
    g_slots[slot].party_handset = party_handset;
    g_slots[slot].opened_at_us = daemon_sys_time_us();
    g_slots[slot].last_input_rx_us = g_slots[slot].opened_at_us;
    snprintf(g_slots[slot].assigned_username, sizeof(g_slots[slot].assigned_username), "Selecting Profile...");

    vpad_sync_global_handle();

    daemon_log(LOG_LEVEL_INFO, "Virtual DS4 Slot %d (%s, dev_key=0x%llX) registered with handle=0x%X",
               slot, source == VPAD_SOURCE_BT ? "Bluetooth" : "USB", (unsigned long long)device_key, vHandle);

    if (p_scePadSetConnection) {
        int r = p_scePadSetConnection(vHandle, 1);
        daemon_log(LOG_LEVEL_INFO, "scePadSetConnection(0x%X, 1) = 0x%08X", vHandle, r);
    }

    // In AUTO mode, SceLoginMgr opens "Who is using this controller?" natively on SCE_MBUS_EVENT_DEVICE_ADDED;
    // never emit an automatic PS button pulse here (Issue #101).
    if (g_daemon_config.mode != CONFIG_MODE_AUTO || party_handset) {
        vpad_bind_user_slot(slot, g_daemon_config.mode, NULL, NULL, 0);
    }

    if (out_slot) *out_slot = slot;
    return 0;
}

int vpad_slot_open(VPadSource source, int *out_slot) {
    return vpad_slot_open_dev(source, 0, out_slot);
}

void vpad_slot_close_dev(VPadSource source, uint64_t device_key) {
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (g_slots[i].active && g_slots[i].source == source && g_slots[i].device_key == device_key) {
            vpad_slot_close(i);
            return;
        }
    }
}

void vpad_slot_close(int slot) {
    if (slot < 0 || slot >= VPAD_MAX_SLOTS || !g_slots[slot].active) {
        return;
    }

    bool was_hw = !g_slots[slot].is_copilot;
    int handle = g_slots[slot].handle;
    daemon_log(LOG_LEVEL_INFO, "Closing Virtual Pad Slot %d (handle=0x%X, source=%d, copilot=%d)",
               slot, handle, g_slots[slot].source, g_slots[slot].is_copilot ? 1 : 0);

    if (handle >= 0) {
        if (p_scePadSetConnection) {
            p_scePadSetConnection(handle, 0);
        }
        if (p_sceMbusDisconnectDevice) {
            p_sceMbusDisconnectDevice(handle);
        }
        daemon_sys_usleep(30000);
        if (p_scePadVirtualDeviceDeleteDevice) {
            p_scePadVirtualDeviceDeleteDevice(handle);
        }
        s_last_close_device_us = daemon_sys_time_us();
    }

    memset(&g_slots[slot], 0, sizeof(VPadSlotState));
    g_slots[slot].handle = -1;
    g_slots[slot].copilot_target_slot = -1;
    vpad_sync_global_handle();

    if (was_hw) {
        for (int c = 0; c < VPAD_MAX_SLOTS; c++) {
            if (g_slots[c].active && g_slots[c].is_copilot && g_slots[c].copilot_target_slot == slot) {
                vpad_promote_copilot_slot(c);
            }
        }
    }
}

bool vpad_slot_is_active(int slot) {
    if (slot >= 0 && slot < VPAD_MAX_SLOTS) {
        return g_slots[slot].active;
    }
    return false;
}

int vpad_get_assigned_slot_num(int slot) {
    if (slot >= 0 && slot < VPAD_MAX_SLOTS && g_slots[slot].active) {
        return g_slots[slot].assigned_slot;
    }
    return 1;
}

const char* vpad_get_assigned_user_slot(int slot) {
    if (slot >= 0 && slot < VPAD_MAX_SLOTS && g_slots[slot].active && g_slots[slot].assigned_username[0] != '\0') {
        return g_slots[slot].assigned_username;
    }
    return "None";
}

bool vpad_slot_is_user_confirmed(int slot) {
    if (slot >= 0 && slot < VPAD_MAX_SLOTS && g_slots[slot].active) {
        return g_slots[slot].user_identified;
    }
    return false;
}

int vpad_get_confirmed_slot_count(void) {
    int n = 0;
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (g_slots[i].active && !g_slots[i].is_copilot && g_slots[i].user_identified) {
            n++;
        }
    }
    return n;
}

bool vpad_slot_is_copilot(int slot) {
    if (slot >= 0 && slot < VPAD_MAX_SLOTS && g_slots[slot].active) {
        return g_slots[slot].is_copilot;
    }
    return false;
}

int vpad_slot_get_copilot_target_player(int slot) {
    if (slot >= 0 && slot < VPAD_MAX_SLOTS && g_slots[slot].active) {
        if (g_slots[slot].is_copilot && g_slots[slot].copilot_target_slot >= 0 &&
            g_slots[slot].copilot_target_slot < VPAD_MAX_SLOTS &&
            g_slots[g_slots[slot].copilot_target_slot].active) {
            return g_slots[g_slots[slot].copilot_target_slot].assigned_slot;
        }
        return g_slots[slot].assigned_slot;
    }
    return 1;
}

bool vpad_cycle_copilot_target(int slot) {
    if (slot < 0 || slot >= VPAD_MAX_SLOTS || !g_slots[slot].active || !g_slots[slot].is_copilot) {
        return false;
    }
    int cur = g_slots[slot].copilot_target_slot;
    for (int step = 1; step <= VPAD_MAX_SLOTS; step++) {
        int probe = (cur + step + VPAD_MAX_SLOTS) % VPAD_MAX_SLOTS;
        if (probe != slot && g_slots[probe].active && !g_slots[probe].is_copilot && g_slots[probe].handle >= 0) {
            if (probe == cur) return false;
            return vpad_convert_to_copilot(slot, probe, "Switched", true);
        }
    }
    return false;
}

int vpad_total_active_count(void) {
    int n = 0;
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (g_slots[i].active) n++;
    }
    return n;
}

int vpad_init(void) {
    int slot = -1;
    return vpad_slot_open(VPAD_SOURCE_USB, &slot);
}

/*
 * ------------------------------------------------------------ party state file
 *
 * A public, game-neutral interface for anything that needs each Buzz! handset
 * on its own -- typically a feature script for a PS2 Buzz! game running in the
 * PS4's PS2 emulator. Those games read the handsets over USB, which the
 * emulator does not pass through, so a script has to write handset bits into
 * the game's memory, and the only pad read such a script has, GetPad, answers
 * every index with the same word: one press lands on all four handsets.
 *
 * The daemon already knows which handset pressed what, so it says so directly:
 *
 *   /data/morylepad/buzz.state
 *   MRLBUZZ1 seq=<n> word=<hex> conn=<hex>
 *
 *   word  20 bits, handset h in bits h*5 .. h*5+4, the disc's own bit order
 *         (red, yellow, green, orange, blue) -- the BUZZ_BTN_* order.
 *   conn  bit h set when handset h has a controller behind it.
 *   seq   bumps on every write. Rewritten on every change and every 250 ms, so
 *         a script that sees seq stop moving knows the daemon is gone and lets
 *         go of every button rather than holding the last one down.
 *
 * Who is which handset:
 *   - a Buzz! handset is its own number on the hub (buzzer 3 is handset 3);
 *   - any other pad the daemon drives (DualSense, Xbox, ...) takes the lowest
 *     handset no live buzzer is on, in the order the pads connected. On those,
 *     Cross is red, and the d-pad or the face buttons are the four colours:
 *     Left/Square blue, Right/Circle orange, Up/Triangle green, Down/R1 yellow.
 */
#define PARTY_STATE_PATH      "/data/morylepad/buzz.state"
#define PARTY_HANDSETS        4
#define PARTY_HEARTBEAT_US    250000ULL

static uint32_t s_party_last_word = 0xFFFFFFFFu;
static uint32_t s_party_last_conn = 0xFFFFFFFFu;
static uint32_t s_party_seq = 0;
static uint64_t s_party_last_write_us = 0;

void vpad_slot_set_party_bits(int slot, uint8_t mask) {
    if (slot >= 0 && slot < VPAD_MAX_SLOTS && g_slots[slot].active) {
        g_slots[slot].party_bits = (uint8_t)(mask & 0x1F);
    }
}

static uint8_t vpad_pad_to_party_bits(uint32_t b) {
    uint8_t bits = 0;
    if (b & DS4_BUTTON_CROSS)                              bits |= (1u << 0); // red
    if (b & (DS4_BUTTON_DPAD_DOWN  | DS4_BUTTON_R1))       bits |= (1u << 1); // yellow
    if (b & (DS4_BUTTON_DPAD_UP    | DS4_BUTTON_TRIANGLE)) bits |= (1u << 2); // green
    if (b & (DS4_BUTTON_DPAD_RIGHT | DS4_BUTTON_CIRCLE))   bits |= (1u << 3); // orange
    if (b & (DS4_BUTTON_DPAD_LEFT  | DS4_BUTTON_SQUARE))   bits |= (1u << 4); // blue
    return bits;
}

static void vpad_party_compute(uint32_t *out_word, uint32_t *out_conn) {
    uint32_t word = 0, conn = 0;

    // Buzz! handsets first: each keeps its own number.
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (!g_slots[i].active || !g_slots[i].party_handset) continue;
        int h = (int)(g_slots[i].device_key & 0xFF);
        if (h < 0 || h >= PARTY_HANDSETS || (conn & (1u << h))) continue;
        conn |= (1u << h);
        word |= (uint32_t)(g_slots[i].party_bits & 0x1F) << (h * 5);
    }

    // Every other pad fills the free handsets, lowest first.
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (!g_slots[i].active || g_slots[i].party_handset) continue;
        int h = 0;
        while (h < PARTY_HANDSETS && (conn & (1u << h))) h++;
        if (h >= PARTY_HANDSETS) break;
        conn |= (1u << h);
        if (g_slots[i].has_raw_input) {
            word |= (uint32_t)vpad_pad_to_party_bits(g_slots[i].last_raw_input.buttons) << (h * 5);
        }
    }

    *out_word = word;
    *out_conn = conn;
}

static void vpad_party_write(uint32_t word, uint32_t conn, uint64_t now) {
    s_party_seq++;
    s_party_last_word = word;
    s_party_last_conn = conn;
    s_party_last_write_us = now;

    int fd = daemon_sys_open(PARTY_STATE_PATH, 0x0001 | 0x0200 | 0x0400 /* O_WRONLY|O_CREAT|O_TRUNC */, 0666);
    if (fd < 0) {
        daemon_sys_mkdir("/data", 0777);
        daemon_sys_mkdir("/data/morylepad", 0777);
        fd = daemon_sys_open(PARTY_STATE_PATH, 0x0001 | 0x0200 | 0x0400, 0666);
        if (fd < 0) return;
    }
    char line[64];
    int n = snprintf(line, sizeof(line), "MRLBUZZ1 seq=%u word=%05X conn=%X\n",
                     (unsigned)s_party_seq, (unsigned)(word & 0xFFFFF), (unsigned)(conn & 0xF));
    if (n > 0) daemon_sys_write(fd, line, (size_t)n);
    daemon_sys_close(fd);
}

void vpad_poll_party_state(void) {
    uint32_t word, conn;
    vpad_party_compute(&word, &conn);
    uint64_t now = daemon_sys_time_us();
    if (word != s_party_last_word || conn != s_party_last_conn ||
        (now - s_party_last_write_us) >= PARTY_HEARTBEAT_US) {
        vpad_party_write(word, conn, now);
    }
}

void vpad_shutdown(void) {
    s_shutting_down = true;
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (g_slots[i].active) {
            vpad_slot_close(i);
        }
    }
    // Nothing is held any more: say so before going quiet.
    vpad_party_write(0, 0, daemon_sys_time_us());
    s_shutting_down = false;
    g_vpad_active = false;
    g_vpad_handle = -1;
    vpad_elevate_creds(1);
}

bool vpad_is_active(void) {
    return g_vpad_active;
}

static void vpad_merge_input_frame(OrbisPadData *dst_out, const OrbisPadData *src_in) {
    if (!dst_out || !src_in) return;
    dst_out->buttons |= src_in->buttons;
    if (src_in->analogButtons.l2 > dst_out->analogButtons.l2) {
        dst_out->analogButtons.l2 = src_in->analogButtons.l2;
    }
    if (src_in->analogButtons.r2 > dst_out->analogButtons.r2) {
        dst_out->analogButtons.r2 = src_in->analogButtons.r2;
    }
    if (abs_diff(src_in->leftStick.x, 128) > abs_diff(dst_out->leftStick.x, 128)) {
        dst_out->leftStick.x = src_in->leftStick.x;
    }
    if (abs_diff(src_in->leftStick.y, 128) > abs_diff(dst_out->leftStick.y, 128)) {
        dst_out->leftStick.y = src_in->leftStick.y;
    }
    if (abs_diff(src_in->rightStick.x, 128) > abs_diff(dst_out->rightStick.x, 128)) {
        dst_out->rightStick.x = src_in->rightStick.x;
    }
    if (abs_diff(src_in->rightStick.y, 128) > abs_diff(dst_out->rightStick.y, 128)) {
        dst_out->rightStick.y = src_in->rightStick.y;
    }
    for (uint8_t f = 0; f < src_in->touch.fingers && dst_out->touch.fingers < 2; f++) {
        dst_out->touch.touch[dst_out->touch.fingers++] = src_in->touch.touch[f];
    }
    bool dst_moving = (dst_out->acell.x > 0.05f || dst_out->acell.x < -0.05f ||
                       dst_out->acell.y > 0.05f || dst_out->acell.y < -0.05f ||
                       dst_out->acell.z > 0.05f || dst_out->acell.z < -0.05f);
    bool src_moving = (src_in->acell.x > 0.08f || src_in->acell.x < -0.08f ||
                       src_in->acell.y > 0.08f || src_in->acell.y < -0.08f ||
                       src_in->acell.z > 0.08f || src_in->acell.z < -0.08f);
    if (!dst_moving && src_moving) {
        dst_out->acell = src_in->acell;
        dst_out->vel = src_in->vel;
        dst_out->quat = src_in->quat;
    }
}

int vpad_send_data_slot(int slot, const OrbisPadData *data) {
    if (slot < 0 || slot >= VPAD_MAX_SLOTS || !p_scePadVirtualDeviceInsertData || !data) {
        return -1;
    }
    if (!g_slots[slot].active) {
        return -2;
    }

    uint64_t now = daemon_sys_time_us();

    // Cancelled profile picker (see "cancelled picker"): watch Cross/Circle while the pad has no profile,
    // and while it is parked let only PS through -- PS re-plugs it for a fresh picker.
    OrbisPadData parked_in;
    if (!g_slots[slot].party_handset && !g_slots[slot].is_copilot && !g_slots[slot].user_identified) {
        uint32_t prev = g_slots[slot].has_raw_input ? g_slots[slot].last_raw_input.buttons : 0;
        uint32_t pressed = data->buttons & ~prev;
        if (pressed & DS4_BUTTON_CIRCLE) g_slots[slot].picker_circle_us = now;
        if (pressed & DS4_BUTTON_CROSS)  g_slots[slot].picker_cross_us = now;
    }
    if (g_slots[slot].parked) {
        bool ps = (data->buttons & DS4_BUTTON_PS) != 0;
        bool ps_edge = ps && !g_slots[slot].parked_ps_down;
        g_slots[slot].parked_ps_down = ps;
        if (ps_edge) {
            vpad_replug_for_picker(slot);
        }
        parked_in = *data;
        parked_in.buttons = 0;
        parked_in.leftStick.x = 128;  parked_in.leftStick.y = 128;
        parked_in.rightStick.x = 128; parked_in.rightStick.y = 128;
        parked_in.analogButtons.l2 = 0; parked_in.analogButtons.r2 = 0;
        parked_in.touch.fingers = 0;
        parked_in.acell.x = 0.0f; parked_in.acell.y = 0.0f; parked_in.acell.z = 0.0f;
        if (g_slots[slot].parked) {
            data = &parked_in;   // still parked: drives nobody
        } else {
            g_slots[slot].parked_ps_down = false;
            g_slots[slot].has_raw_input = false;
            data = &parked_in;   // the PS press that re-plugged it is not passed on
        }
    }

    g_slots[slot].last_raw_input = *data;
    g_slots[slot].has_raw_input = true;
    if (data->buttons != 0 || data->analogButtons.l2 > 12 || data->analogButtons.r2 > 12 ||
        data->touch.fingers > 0 ||
        abs_diff(data->leftStick.x, 128) > 14 || abs_diff(data->leftStick.y, 128) > 14 ||
        abs_diff(data->rightStick.x, 128) > 14 || abs_diff(data->rightStick.y, 128) > 14) {
        g_slots[slot].last_input_rx_us = now;
    }

    int dst = slot;
    if (g_slots[slot].is_copilot) {
        int t = g_slots[slot].copilot_target_slot;
        if (t < 0 || t >= VPAD_MAX_SLOTS || !g_slots[t].active || g_slots[t].is_copilot || g_slots[t].handle < 0) {
            if (!vpad_promote_copilot_slot(slot)) {
                return 0;
            }
        }
        dst = g_slots[slot].is_copilot ? g_slots[slot].copilot_target_slot : slot;
    }
    if (dst < 0 || dst >= VPAD_MAX_SLOTS || !g_slots[dst].active || g_slots[dst].is_copilot || g_slots[dst].handle < 0) {
        return -1;
    }

    VPadSlotState *s = &g_slots[dst];
    OrbisPadData merged_in = s->has_raw_input ? s->last_raw_input : *data;
    for (int c = 0; c < VPAD_MAX_SLOTS; c++) {
        if (c != dst && g_slots[c].active && g_slots[c].is_copilot &&
            g_slots[c].copilot_target_slot == dst && g_slots[c].has_raw_input) {
            vpad_merge_input_frame(&merged_in, &g_slots[c].last_raw_input);
        }
    }
    const OrbisPadData *eff_data = &merged_in;

    // Check for active touch or motion inputs (angular velocity in ScePadData offset 0x2C / OpenOrbis 'acell')
    bool has_touch = (eff_data->touch.fingers > 0) || ((eff_data->buttons & DS4_BUTTON_TOUCHPAD) != 0);
    bool has_motion = (eff_data->acell.x > 0.05f || eff_data->acell.x < -0.05f ||
                       eff_data->acell.y > 0.05f || eff_data->acell.y < -0.05f ||
                       eff_data->acell.z > 0.05f || eff_data->acell.z < -0.05f);

    // Determine if pad is in neutral / resting state
    bool is_neutral = (eff_data->buttons == 0 &&
                       !has_touch && !has_motion &&
                       eff_data->analogButtons.l2 <= 4 &&
                       eff_data->analogButtons.r2 <= 4 &&
                       abs_diff(eff_data->leftStick.x, 128) <= 4 &&
                       abs_diff(eff_data->leftStick.y, 128) <= 4 &&
                       abs_diff(eff_data->rightStick.x, 128) <= 4 &&
                       abs_diff(eff_data->rightStick.y, 128) <= 4);

    bool state_changed = false;
    if (!s->has_sent_first) {
        state_changed = true;
    } else if (eff_data->buttons != s->last_sent_data.buttons) {
        state_changed = true;
    } else if (abs_diff(eff_data->leftStick.x, s->last_sent_data.leftStick.x) > 1 ||
               abs_diff(eff_data->leftStick.y, s->last_sent_data.leftStick.y) > 1 ||
               abs_diff(eff_data->rightStick.x, s->last_sent_data.rightStick.x) > 1 ||
               abs_diff(eff_data->rightStick.y, s->last_sent_data.rightStick.y) > 1) {
        state_changed = true;
    } else if (abs_diff(eff_data->analogButtons.l2, s->last_sent_data.analogButtons.l2) > 2 ||
               abs_diff(eff_data->analogButtons.r2, s->last_sent_data.analogButtons.r2) > 2) {
        state_changed = true;
    } else if (eff_data->touch.fingers != s->last_sent_data.touch.fingers ||
               (eff_data->touch.fingers > 0 && (eff_data->touch.touch[0].x != s->last_sent_data.touch.touch[0].x ||
                                                eff_data->touch.touch[0].y != s->last_sent_data.touch.touch[0].y))) {
        state_changed = true;
    } else if (has_motion) {
        state_changed = true;
    }

    // Rate-limiting: throttle neutral idle frames at 60 Hz (~16.6ms) to keep SceMbus alive.
    // Deliver button/touch transitions immediately (0 ms lag), while pacing continuous analog-only updates at 250 Hz (4 ms).
    bool urgent_change = (!s->has_sent_first ||
                          eff_data->buttons != s->last_sent_data.buttons ||
                          eff_data->touch.fingers != s->last_sent_data.touch.fingers ||
                          s->ps_pulse_active);
    if (is_neutral && !state_changed) {
        if ((now - s->last_send_time_us) < 16666ULL) {
            return 0; // Throttled cleanly when idle
        }
    } else if (!urgent_change && (now - s->last_send_time_us) < 4000ULL) {
        return 0; // Pace continuous analog-only updates at 250 Hz
    }

    // Sequential rolling counter (1..255, wrapping to 1) adhering to DualShock 4 hardware spec
    if (++s->packet_counter == 0) {
        s->packet_counter = 1;
    }

    OrbisPadData send_data = *eff_data;
    if (s->ps_pulse_active) {
        if (now < s->ps_pulse_until_us) {
            send_data.buttons |= DS4_BUTTON_PS;
        } else {
            s->ps_pulse_active = false;
            daemon_log(LOG_LEVEL_INFO, "vpad_pulse_ps_button_slot(%d): PS button pulse complete, native user picker launched", dst);
        }
    }
    // ScePadData offset 104 is connectedCount (must be 1 for valid connected state)
    send_data.count = 1;
    if (send_data.timestamp == 0) {
        send_data.timestamp = now;
    }

    // Identity orientation quaternion and downward resting gravity (OpenOrbis vel = linear accel)
    if (send_data.quat.x == 0.0f && send_data.quat.y == 0.0f &&
        send_data.quat.z == 0.0f && send_data.quat.w == 0.0f) {
        send_data.quat.w = 1.0f;
    }
    if (send_data.vel.x == 0.0f && send_data.vel.y == 0.0f && send_data.vel.z == 0.0f) {
        send_data.vel.z = 1.0f;
    }

    // Capacitive Touchpad Emulation for Touchpad Click:
    if ((send_data.buttons & DS4_BUTTON_TOUCHPAD) && send_data.touch.fingers == 0) {
        send_data.touch.fingers = 1;
        send_data.touch.touch[0].finger = 0;
        send_data.touch.touch[0].x = 960;
        send_data.touch.touch[0].y = 470;
    }

    int ret = p_scePadVirtualDeviceInsertData(s->handle, &send_data);
    s->last_send_time_us = now;
    s->last_sent_data = send_data;
    s->has_sent_first = true;
    if (ret == 0) {
        s->insert_failures = 0;
    } else {
        s->insert_failures++;
        if (s->insert_failures >= 10) {
            daemon_log(LOG_LEVEL_WARN, "Virtual Pad Slot %d (h=0x%X) InsertData failed %u times (rc=0x%08X) — resetting virtual pad",
                       dst, s->handle, s->insert_failures, ret);
            vpad_slot_close(dst);
            return (dst == slot) ? -2 : 0;
        }
    }

    int ps_now = (eff_data->buttons & DS4_BUTTON_PS) ? 1 : 0;
    if (ps_now != s->last_ps_state) {
        s->last_ps_state = ps_now;
        if (s->logged_ps_transitions < 10) {
            daemon_log(LOG_LEVEL_INFO, "vpad_send_data_slot(%d): PS Button %s (btn=0x%08X, ret=0x%08X)",
                       dst, ps_now ? "ACTIVE" : "RELEASED", eff_data->buttons, ret);
            s->logged_ps_transitions++;
        }
    }

    if (s->logged_insert_packets < 5 || (ret != 0 && s->logged_insert_packets < 25) ||
        (eff_data->buttons != s->last_logged_buttons && s->logged_insert_packets < 60)) {
        daemon_log(LOG_LEVEL_INFO, "InsertData(slot=%d, h=0x%X, btn=0x%08X, lx=%d, ly=%d) -> 0x%08X",
                   dst, s->handle, eff_data->buttons, eff_data->leftStick.x, eff_data->leftStick.y, ret);
        s->last_logged_buttons = eff_data->buttons;
        s->logged_insert_packets++;
    }

    return ret;
}

int vpad_send_data(const OrbisPadData *data) {
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (g_slots[i].active) {
            return vpad_send_data_slot(i, data);
        }
    }
    return -1;
}

void vpad_set_rumble_callback(vpad_rumble_cb_t cb) {
    g_rumble_cb = cb;
}

void vpad_set_slot_rumble_callback(vpad_slot_rumble_cb_t cb) {
    g_slot_rumble_cb = cb;
}

void vpad_set_vibe_override(bool active, uint8_t lg, uint8_t sm) {
    g_vibe_override_active = active;
    g_vibe_override_lg = lg;
    g_vibe_override_sm = sm;
}

void vpad_poll_rumble(void) {
    uint64_t now_pulse = daemon_sys_time_us();
    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (g_slots[i].active && g_slots[i].ps_pulse_active && now_pulse >= g_slots[i].ps_pulse_until_us) {
            g_slots[i].ps_pulse_active = false;
            daemon_log(LOG_LEVEL_INFO, "vpad_pulse_ps_button_slot(%d): PS button pulse complete, native user picker active", i);
            if (p_scePadVirtualDeviceInsertData && g_slots[i].handle >= 0) {
                OrbisPadData rel = g_slots[i].last_sent_data;
                rel.buttons &= ~DS4_BUTTON_PS;
                rel.count = 1;
                rel.timestamp = now_pulse;
                if (rel.quat.x == 0.0f && rel.quat.y == 0.0f &&
                    rel.quat.z == 0.0f && rel.quat.w == 0.0f) {
                    rel.quat.w = 1.0f;
                }
                if (rel.vel.x == 0.0f && rel.vel.y == 0.0f && rel.vel.z == 0.0f) {
                    rel.vel.z = 1.0f;
                }
                p_scePadVirtualDeviceInsertData(g_slots[i].handle, &rel);
                g_slots[i].last_send_time_us = now_pulse;
                g_slots[i].last_sent_data = rel;
            }
        }
    }

    if (!p_scePadVirtualDeviceGetRemoteSetting) return;

    for (int i = 0; i < VPAD_MAX_SLOTS; i++) {
        if (!g_slots[i].active || g_slots[i].is_copilot || g_slots[i].handle < 0) continue;

        uint8_t setting[128];
        memset(setting, 0, sizeof(setting));
        int ret = p_scePadVirtualDeviceGetRemoteSetting(g_slots[i].handle, setting);
        if (ret == 0) {
            uint8_t lg = setting[3];
            uint8_t sm = setting[4];
            uint8_t cr = setting[5];
            uint8_t cg = setting[6];
            uint8_t cb = setting[7];
            uint64_t now = daemon_sys_time_us();

            // Capture PS4 user color signature once bound in "Who is using this controller?"
            // Check Pink/Purple BEFORE Blue/Red so dim/medium P4 Pink (both R>=3 and B>=3) never misclassifies!
            //
            // Until the pad has a profile the colour is re-read every poll, and a colour only counts once it
            // has held for half a second: a pad that was just switched on glows Player 1 blue first, and
            // the colour of the profile really picked for it only shows up after that.
            if ((cr > 0 || cg > 0 || cb > 0) && !g_slots[i].user_identified) {
                int cand = -1;
                if (cr >= 3 && cb >= 3 && cg < cr && cg < cb && cr <= cb * 3 && cb <= cr * 3) {
                    cand = 3; // Player 4 Pink/Purple (Dim/Bright safe)
                } else if (cb > cr && cb >= cg && cr < 8) {
                    cand = 0; // Player 1 Blue
                } else if (cr > cg && cr > cb && cb < 8) {
                    cand = 1; // Player 2 Red
                } else if (cg > cr && cg > cb) {
                    cand = 2; // Player 3 Green
                }
                if (cand >= 0) {
                    if (g_slots[i].hint_pending != (int8_t)(cand + 1)) {
                        g_slots[i].hint_pending = (int8_t)(cand + 1);
                        g_slots[i].hint_since_us = now;
                        g_slots[i].hint_conflict_logged = false;
                    } else if (g_slots[i].remote_slot_hint != cand &&
                               (now - g_slots[i].hint_since_us) >= 500000ULL) {
                        g_slots[i].remote_slot_hint = (int8_t)cand;
                    }
                }
            }

            // Track raw setting changes from libScePad to guard against stale non-zero rumble
            // left in the GetRemoteSetting buffer when a game is closed or suspended via the PS button.
            if (lg != g_slots[i].last_raw_rumble_lg || sm != g_slots[i].last_raw_rumble_sm) {
                g_slots[i].last_raw_rumble_lg = lg;
                g_slots[i].last_raw_rumble_sm = sm;
                g_slots[i].last_rumble_change_us = now;
            }
            if (g_slots[i].last_ps_state == 1 ||
                ((lg > 0 || sm > 0) && g_slots[i].last_rumble_change_us != 0 &&
                 (now - g_slots[i].last_rumble_change_us >= 4000000ULL))) {
                lg = 0;
                sm = 0;
            }

            if (lg > 0 || sm > 0) {
                g_slots[i].stop_retries_remaining = 0;
            }

            bool rumble_changed = (lg != g_slots[i].last_rumble_lg || sm != g_slots[i].last_rumble_sm);
            bool color_changed = (cr != g_slots[i].last_color_r || cg != g_slots[i].last_color_g || cb != g_slots[i].last_color_b);
            bool keepalive = ((lg > 0 || sm > 0) && (now - g_slots[i].last_rumble_send_us >= 100000ULL));

            // Stop condition (lg=0, sm=0): send immediately so vibration cuts off without latency.
            // When stopping, trigger up to 3 additional repeats spaced by 50ms so a dropped packet
            // or busy transfer never leaves the motors vibrating indefinitely.
            bool should_send = false;
            if (rumble_changed) {
                if (lg == 0 && sm == 0) {
                    should_send = true;
                    g_slots[i].stop_retries_remaining = 3;
                } else if (now - g_slots[i].last_rumble_send_us >= 20000ULL) {
                    should_send = true;
                }
            } else if (lg == 0 && sm == 0 && g_slots[i].stop_retries_remaining > 0) {
                if (now - g_slots[i].last_rumble_send_us >= 50000ULL) {
                    should_send = true;
                    g_slots[i].stop_retries_remaining--;
                }
            } else if (color_changed) {
                if (now - g_slots[i].last_rumble_send_us >= 20000ULL) {
                    should_send = true;
                }
            } else if (keepalive) {
                should_send = true;
            }

            if (should_send) {
                g_slots[i].last_rumble_lg = lg;
                g_slots[i].last_rumble_sm = sm;
                g_slots[i].last_color_r = cr;
                g_slots[i].last_color_g = cg;
                g_slots[i].last_color_b = cb;
                g_slots[i].last_rumble_send_us = now;

                if (g_slots[i].source == VPAD_SOURCE_BT) {
                    if (g_daemon_config.dualsense_bt_mode == 1 && (g_daemon_config.enable_rumble || g_vibe_override_active || (lg == 0 && sm == 0) || color_changed)) {
                        uint8_t out_lg_bt = (g_daemon_config.enable_rumble || g_vibe_override_active) ? (g_vibe_override_active ? g_vibe_override_lg : lg) : 0;
                        uint8_t out_sm_bt = (g_daemon_config.enable_rumble || g_vibe_override_active) ? (g_vibe_override_active ? g_vibe_override_sm : sm) : 0;
                        uint8_t color[3] = {
                            (uint8_t)(cr >= 63 ? 255 : ((int)cr * 255 + 31) / 63),
                            (uint8_t)(cg >= 63 ? 255 : ((int)cg * 255 + 31) / 63),
                            (uint8_t)(cb >= 63 ? 255 : ((int)cb * 255 + 31) / 63)
                        };
                        bt_driver_send_rumble_slot(i, out_lg_bt, out_sm_bt, color);
                        // Also mirror rumble/color to Co-Pilot controllers targeting this slot
                        for (int cp = 0; cp < VPAD_MAX_SLOTS; cp++) {
                            if (g_slots[cp].active && g_slots[cp].is_copilot && g_slots[cp].copilot_target_slot == i) {
                                if (g_slots[cp].source == VPAD_SOURCE_BT) {
                                    bt_driver_send_rumble_slot(cp, out_lg_bt, out_sm_bt, color);
                                } else if (g_slots[cp].source == VPAD_SOURCE_USB && g_slot_rumble_cb) {
                                    g_slot_rumble_cb(cp, out_lg_bt, out_sm_bt, color);
                                }
                            }
                        }
                    }
                } else if (g_slots[i].source == VPAD_SOURCE_USB) {
                    if (g_daemon_config.enable_rumble || g_vibe_override_active || (lg == 0 && sm == 0) || color_changed) {
                        uint8_t out_lg = (g_daemon_config.enable_rumble || g_vibe_override_active) ? (g_vibe_override_active ? g_vibe_override_lg : lg) : 0;
                        uint8_t out_sm = (g_daemon_config.enable_rumble || g_vibe_override_active) ? (g_vibe_override_active ? g_vibe_override_sm : sm) : 0;
                        uint8_t color[3] = {
                            (uint8_t)(cr >= 63 ? 255 : ((int)cr * 255 + 31) / 63),
                            (uint8_t)(cg >= 63 ? 255 : ((int)cg * 255 + 31) / 63),
                            (uint8_t)(cb >= 63 ? 255 : ((int)cb * 255 + 31) / 63)
                        };
                        if (g_slot_rumble_cb) {
                            g_slot_rumble_cb(i, out_lg, out_sm, color);
                            for (int cp = 0; cp < VPAD_MAX_SLOTS; cp++) {
                                if (g_slots[cp].active && g_slots[cp].is_copilot && g_slots[cp].copilot_target_slot == i) {
                                    if (g_slots[cp].source == VPAD_SOURCE_BT) {
                                        bt_driver_send_rumble_slot(cp, out_lg, out_sm, color);
                                    } else {
                                        g_slot_rumble_cb(cp, out_lg, out_sm, color);
                                    }
                                }
                            }
                        } else if (g_rumble_cb) {
                            g_rumble_cb(out_lg, out_sm);
                        } else {
                            usb_driver_send_rumble(out_lg, out_sm);
                        }
                    }
                }
            }
        }
    }
}
