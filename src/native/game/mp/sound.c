/* sound.c — the other players' dragons are heard where they are.

   Every sound the local dragon makes (an owner inside the Spyro block) goes to
   the others as an event; a stop of its voices too. Each remote player has an
   owner record of its own here, kept at its dragon's position, and its events
   play on it with SFX_MODE_3D: the game's mixer then pans them by the camera's
   bearing and fades them with distance, every frame, as it does an enemy's. */

#include "actor_type.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"
#include "spyro_state.h"

__attribute__((import_module("host"), import_name("mp_sound_out")))
void host_mp_sound_out(unsigned int ev);
__attribute__((import_module("host"), import_name("mp_sound_in")))
int host_mp_sound_in(int slot, unsigned int *out, int max);
__attribute__((import_module("host"), import_name("mp_remote_block")))
int host_mp_remote_block(int slot, void *dst);
__attribute__((import_module("host"), import_name("mp_max_players")))
int host_mp_max_players(void);

#define MP_MAX 16
#define MP_SPYRO_ADDR 0x80078a58u
#define MP_SPYRO_BYTES 0x2A4
#define MP_SPY_STATE ((0x80078ad0 - 0x80078a58) / 4) /* g_nSpyroState */
#define MP_REMOTE_WORDS ((0x2A4 + 0x138) / 4) /* host_mp_remote_block */
/* Event kinds (the event is kind << 16 | sample id). */
#define SND_PLAY 0
#define SND_STOP_ALL 1
#define SND_STOP_LOOPING 2
/* How far a remote dragon is heard: twice an enemy's default reach. */
#define MP_SOUND_RANGE SOUND_RANGE(SOUND_RANGE_DEFAULT * 2)

static Actor s_voice[MP_MAX];   /* each remote player's sound owner */
static int s_sounding[MP_MAX];  /* it may own voices */
static int s_playing_remote;    /* PlaySoundEffect calls of ours: not sent */
static int s_block[MP_REMOTE_WORDS];

static int IsLocalSpyro(const Actor *owner) {
  unsigned int a = (unsigned int)owner;

  return a >= MP_SPYRO_ADDR && a < MP_SPYRO_ADDR + MP_SPYRO_BYTES;
}

/* Called at the top of PlaySoundEffect. */
void MpOnSound(unsigned int sampleId, Actor *owner, unsigned int mode) {
  (void)mode;
  if (s_playing_remote || owner == 0 || !IsLocalSpyro(owner) ||
      g_nGamestate != GS_GAMEPLAY || sampleId > 0xFFFF) {
    return;
  }
  host_mp_sound_out((SND_PLAY << 16) | sampleId);
}

/* Called at the top of StopSoundVoicesByOwner. */
void MpOnStopSound(Actor *owner, int mode) {
  if (s_playing_remote || owner == 0 || !IsLocalSpyro(owner)) {
    return;
  }
  host_mp_sound_out(
      (unsigned int)(mode == VOICE_STOP_ALL ? SND_STOP_ALL : SND_STOP_LOOPING)
      << 16);
}

static int HasLoop(int state) {
  return state == SPYRO_ST_CHARGE || state == SPYRO_ST_GLIDE ||
         state == SPYRO_ST_FLY || state == SPYRO_ST_SUPERCHARGE;
}

static void Silence(int slot) {
  if (s_sounding[slot]) {
    s_playing_remote = 1;
    StopSoundVoicesByOwner(&s_voice[slot], VOICE_STOP_ALL);
    s_playing_remote = 0;
    s_sounding[slot] = 0;
  }
}

/* Called each gameplay frame after the local dragon's tick: moves each remote
   player's owner to its dragon and plays what it sent. */
void MpTickRemoteSounds(void) {
  unsigned int ev[16];
  int i, k, n, max = host_mp_max_players();

  if (max > MP_MAX) {
    max = MP_MAX;
  }
  for (i = 0; i < max; i++) {
    Actor *v = &s_voice[i];

    n = host_mp_sound_in(i, ev, 16);
    if (host_mp_remote_block(i, s_block) != 1) {
      Silence(i); /* gone, elsewhere, paused or not in gameplay */
      continue;
    }
    v->posX = s_block[0];
    v->posY = s_block[1];
    v->posZ = s_block[2];
    v->soundRange = MP_SOUND_RANGE;
    s_playing_remote = 1;
    for (k = 0; k < n; k++) {
      unsigned int kind = ev[k] >> 16, sample = ev[k] & 0xFFFF;

      if (kind == SND_PLAY) {
        /* With a place for its row, as only then a looping sample is marked
           as one: the stop below looks for that mark. */
        PlaySoundEffect(sample, v, SFX_MODE_3D, &v->voiceRow);
        s_sounding[i] = 1;
      } else if (s_sounding[i]) {
        StopSoundVoicesByOwner(
            v, kind == SND_STOP_ALL ? VOICE_STOP_ALL : VOICE_STOP_LOOPING);
      }
    }
    /* A stop that never came (this game was in a menu or a scene for too
       long, or the sounds were cut all at once there): only these states
       have a looping sound (ChangeSpyroState). */
    if (s_sounding[i] && !HasLoop(s_block[MP_SPY_STATE])) {
      StopSoundVoicesByOwner(v, VOICE_STOP_LOOPING);
    }
    s_playing_remote = 0;
  }
}
