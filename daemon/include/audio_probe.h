/*
 * One-shot diagnostic: find out whether this daemon can open an audio port
 * against a user whose pad is virtual, and whether anything comes out of it.
 *
 * The PS4 routes controller-speaker audio through sceAudioOutOpen() with a
 * port type, bound to a userId. OneFamily registers virtual DualShock 4 pads,
 * so the question is whether the OS will attach an audio sink to one. Nothing
 * in the tree answers it, and every design above it depends on the answer.
 *
 * Off unless audio_probe = 1 is set in onefamily.ini. Runs once per boot, on
 * its own thread, and only logs -- it changes no state and holds no port open.
 */
#ifndef AUDIO_PROBE_H
#define AUDIO_PROBE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Called when a virtual pad slot is bound to a user. Returns immediately: it
 * spawns the probe thread at most once per boot, and does nothing at all when
 * the ini flag is off.
 */
void audio_probe_run(int32_t user_id, int player_slot);

#ifdef __cplusplus
}
#endif

#endif // AUDIO_PROBE_H
