/*
 * See audio_probe.h. Opens every audio port type the library will accept for a
 * given user and plays a short tone on each one that opens, logging the result.
 *
 * Only ORBIS_AUDIO_OUT_PORT_TYPE_MAIN = 0 is named in the OpenOrbis headers;
 * the rest of the enum is not public here, so the probe does not guess at a
 * constant for the pad speaker. It walks 0..AUDIO_PROBE_MAX_PORT and reports
 * which open, which reject, and with what error. Whatever the console answers
 * is the ground truth this feature needs.
 */
#include "audio_probe.h"
#include "config.h"
#include "log.h"
#include "daemon_syscalls.h"

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define AUDIO_PROBE_MAX_PORT        7       // walk port types 0..7
#define AUDIO_PROBE_RATE            48000   // Hz
#define AUDIO_PROBE_GRAIN           256     // frames per sceAudioOutOutput call
#define AUDIO_PROBE_TONE_HZ         440
#define AUDIO_PROBE_AMPLITUDE       6000    // of 32767, deliberately not loud
#define AUDIO_PROBE_GRAINS          94      // ~0.5 s at 48 kHz / 256

// sceAudioOutOpen's param_type for signed 16-bit stereo, from
// OpenOrbis <orbis/_types/audio_out.h> (ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO).
#define AUDIO_PROBE_FMT_S16_STEREO  1

typedef int32_t (*sceAudioOutInit_t)(void);
typedef int32_t (*sceAudioOutOpen_t)(int32_t userId, int32_t type, int32_t index,
                                     uint32_t length, uint32_t freq, uint32_t param);
typedef int32_t (*sceAudioOutOutput_t)(int32_t handle, const void *ptr);
typedef int32_t (*sceAudioOutClose_t)(int32_t handle);
typedef int32_t (*sceAudioOutSetVolume_t)(int32_t handle, int32_t flag, int32_t *vol);

static sceAudioOutInit_t      p_sceAudioOutInit = NULL;
static sceAudioOutOpen_t      p_sceAudioOutOpen = NULL;
static sceAudioOutOutput_t    p_sceAudioOutOutput = NULL;
static sceAudioOutClose_t     p_sceAudioOutClose = NULL;
static sceAudioOutSetVolume_t p_sceAudioOutSetVolume = NULL;

static int  s_handle = 0;
static bool s_started = false;

static int32_t s_probe_user_id = 0;
static int     s_probe_slot = 0;

static const char *port_name(int port) {
    // Only port 0 is named in the headers we build against. The others are
    // walked blind on purpose; the log tells us what the console accepts.
    return (port == 0) ? "MAIN (named in headers)" : "unnamed";
}

static int load_audio_out(void) {
    if (p_sceAudioOutOpen) return 0;

    static const char *names[] = {
        "libSceAudioOut.sprx",
        "/system/common/lib/libSceAudioOut.sprx",
        "libSceAudioOut",
    };
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        int h = 0;
        if (daemon_sys_load_prx(names[i], &h) >= 0 && h != 0) {
            s_handle = h;
            daemon_log(LOG_LEVEL_INFO, "audio probe: loaded %s (handle=0x%X)", names[i], h);
            break;
        }
    }
    if (s_handle == 0) {
        daemon_log(LOG_LEVEL_WARN, "audio probe: libSceAudioOut could not be loaded");
        return -1;
    }

    daemon_sys_dlsym(s_handle, "sceAudioOutInit",      (void **)&p_sceAudioOutInit);
    daemon_sys_dlsym(s_handle, "sceAudioOutOpen",      (void **)&p_sceAudioOutOpen);
    daemon_sys_dlsym(s_handle, "sceAudioOutOutput",    (void **)&p_sceAudioOutOutput);
    daemon_sys_dlsym(s_handle, "sceAudioOutClose",     (void **)&p_sceAudioOutClose);
    daemon_sys_dlsym(s_handle, "sceAudioOutSetVolume", (void **)&p_sceAudioOutSetVolume);

    daemon_log(LOG_LEVEL_INFO, "audio probe: init=%p open=%p output=%p close=%p setvol=%p",
               (void *)p_sceAudioOutInit, (void *)p_sceAudioOutOpen,
               (void *)p_sceAudioOutOutput, (void *)p_sceAudioOutClose,
               (void *)p_sceAudioOutSetVolume);

    if (!p_sceAudioOutOpen || !p_sceAudioOutOutput || !p_sceAudioOutClose) {
        daemon_log(LOG_LEVEL_WARN, "audio probe: required symbols missing, giving up");
        return -1;
    }
    return 0;
}

/*
 * Integer triangle wave, so the probe pulls in no math library. One grain of
 * AUDIO_PROBE_GRAIN stereo frames, phase carried across calls by *phase.
 */
static void fill_grain(int16_t *buf, uint32_t *phase) {
    const uint32_t period = AUDIO_PROBE_RATE / AUDIO_PROBE_TONE_HZ;  // 109 frames
    const uint32_t half = period / 2;
    for (int i = 0; i < AUDIO_PROBE_GRAIN; i++) {
        uint32_t p = *phase % period;
        int32_t v;
        if (p < half) {
            v = (int32_t)((2 * AUDIO_PROBE_AMPLITUDE * (int32_t)p) / (int32_t)half) - AUDIO_PROBE_AMPLITUDE;
        } else {
            uint32_t q = p - half;
            v = AUDIO_PROBE_AMPLITUDE - (int32_t)((2 * AUDIO_PROBE_AMPLITUDE * (int32_t)q) / (int32_t)half);
        }
        buf[i * 2]     = (int16_t)v;
        buf[i * 2 + 1] = (int16_t)v;
        (*phase)++;
    }
}

static void probe_one_port(int port, int32_t user_id) {
    int32_t h = p_sceAudioOutOpen(user_id, port, 0, AUDIO_PROBE_GRAIN,
                                  AUDIO_PROBE_RATE, AUDIO_PROBE_FMT_S16_STEREO);
    if (h <= 0) {
        daemon_log(LOG_LEVEL_INFO, "audio probe: port %d (%s) open failed, 0x%08X",
                   port, port_name(port), (unsigned)h);
        return;
    }

    daemon_log(LOG_LEVEL_INFO, "audio probe: port %d (%s) OPENED, handle=%d -- playing %d Hz for ~0.5 s",
               port, port_name(port), h, AUDIO_PROBE_TONE_HZ);

    if (p_sceAudioOutSetVolume) {
        int32_t vol[8];
        for (int i = 0; i < 8; i++) vol[i] = 32768;   // SCE_AUDIO_VOLUME_0dB
        int32_t rv = p_sceAudioOutSetVolume(h, 0xFF, vol);
        daemon_log(LOG_LEVEL_INFO, "audio probe: port %d setVolume = 0x%08X", port, (unsigned)rv);
    }

    int16_t buf[AUDIO_PROBE_GRAIN * 2];
    uint32_t phase = 0;
    int32_t last = 0;
    int sent = 0;
    for (int g = 0; g < AUDIO_PROBE_GRAINS; g++) {
        fill_grain(buf, &phase);
        last = p_sceAudioOutOutput(h, buf);
        if (last < 0) break;
        sent++;
    }
    daemon_log(LOG_LEVEL_INFO, "audio probe: port %d wrote %d/%d grains, last output = 0x%08X",
               port, sent, AUDIO_PROBE_GRAINS, (unsigned)last);

    // Drain: a final NULL output is how the port is flushed before closing.
    p_sceAudioOutOutput(h, NULL);
    int32_t rc = p_sceAudioOutClose(h);
    daemon_log(LOG_LEVEL_INFO, "audio probe: port %d closed, 0x%08X", port, (unsigned)rc);
}

static void *probe_thread(void *arg) {
    (void)arg;
    int32_t user_id = s_probe_user_id;

    daemon_log(LOG_LEVEL_INFO, "=== audio probe: start (uid=0x%08X, player %d) ===",
               (unsigned)user_id, s_probe_slot);

    if (load_audio_out() != 0) {
        daemon_log(LOG_LEVEL_INFO, "=== audio probe: end (library unavailable) ===");
        return NULL;
    }

    if (p_sceAudioOutInit) {
        int32_t r = p_sceAudioOutInit();
        daemon_log(LOG_LEVEL_INFO, "audio probe: sceAudioOutInit() = 0x%08X", (unsigned)r);
    }

    for (int port = 0; port <= AUDIO_PROBE_MAX_PORT; port++) {
        probe_one_port(port, user_id);
        daemon_sys_usleep(50000);
    }

    daemon_log(LOG_LEVEL_INFO, "=== audio probe: end -- a port that OPENED and wrote all "
                               "grains is a live route; listen for the tone to find where it came out ===");
    return NULL;
}

void audio_probe_run(int32_t user_id, int player_slot) {
    if (!g_daemon_config.audio_probe) return;
    if (s_started) return;
    if (user_id == 0 || user_id == -1) return;

    s_started = true;
    s_probe_user_id = user_id;
    s_probe_slot = player_slot;

    void *thread = NULL;
    int rc = daemon_kernel_thread_create(&thread, probe_thread, NULL, "ofam_audio_probe");
    if (rc != 0) {
        daemon_log(LOG_LEVEL_WARN, "audio probe: thread create failed (%d), running inline", rc);
        probe_thread(NULL);
    }
}
