/* src/native/host/voice.h — proximity voice chat (not in the original game).
 *
 * A key (multiplayer.voice_key, V) turns the microphone on and off; what it
 * hears goes to the players near this one, whose games play it from where the
 * speaker's dragon is. voice.c captures, codes, buffers and plays;
 * mp_net.c carries the packets and knows who is near whom. */

#ifndef SPYROMP_VOICE_H
#define SPYROMP_VOICE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
  VOICE_KEYS = 4,
  VOICE_FRAME = 320,                    /* samples in a packet: 20 ms */
  VOICE_BYTES = 4 + 4 + VOICE_FRAME / 2 /* a packet's payload */
};

enum { VOICE_MIC_OFF, VOICE_MIC_ON, VOICE_MIC_UNAVAILABLE };

/* KEYS: SDL scancodes, 0-padded. MIC: part of the microphone's name, NULL for
   the system's default; MIC_GAIN amplifies it, and
   its peaks over THRESHOLD_DB are compressed by RATIO. No-op (and so is everything else) when !ENABLED. */
void voice_init(int enabled, double volume, const char *mic,
                double mic_gain, double threshold_db, double ratio,
                const unsigned char keys[VOICE_KEYS]);
/* Once per VSync, from mp_frame. */
void voice_frame(void);
void voice_close(void);

/* A key went down: toggles the microphone if it is the voice key, and somebody
   else is in the game. */
void voice_key(int scancode);
/* The first voice key, a scancode; 0 when voice chat is off or has none, or
   when nobody else is in the game. */
int voice_key_code(void);
int voice_mic(void); /* VOICE_MIC_* */

/* A packet's payload (VOICE_BYTES) from player SLOT; the player left. */
void voice_receive(int slot, const unsigned char *data);
void voice_forget(int slot);
/* Whether player SLOT is heard talking now (SLOT < 0: this player). */
int voice_speaking(int slot);

#ifdef __cplusplus
}
#endif

#endif
