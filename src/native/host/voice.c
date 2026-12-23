/* src/native/host/voice.c — proximity voice chat (voice.h).
 *
 * Out: the microphone is opened when it is turned on and closed when it is
 * turned off, so "off" means nothing is recorded. It gives 16 kHz mono, cut in
 * 20 ms frames; the frames in which someone speaks (gate_open) are coded as
 * IMA ADPCM, 4 bits a sample (64 kbit/s), and sent. Each packet carries the
 * decoder's state at its start, so a lost one spoils nothing but itself.
 *
 *   payload: seq u32, predictor s16, step index u8, first u8, 160 bytes of codes
 *
 * (first: 1 on the first packet after a silence)
 *
 * In: every speaker has a ring of packets by sequence number and an SDL stream
 * on a playback device of the voices' own (the game's is paused while it is in
 * the background; the voices are not). Playing starts once `depth` packets are
 * in, which rides out the network's jitter; the depth grows when packets come
 * too late for it, and shrinks back when they stop doing so. A lost packet is
 * a 20 ms silence, faded so it does not click. Loudness and pan follow the
 * speaker's dragon (mp_voice_gains), smoothly over each frame.
 *
 * The microphone's gain and the voices' volume can both push a voice past full
 * scale: a compressor after each (squeeze) turns the peaks down instead of
 * letting them clip. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "mp_net.h"
#include "native_host.h"
#include "voice.h"

enum {
  RATE = 16000,
  FRAME_MS = VOICE_FRAME * 1000 / RATE,
  FRAME_IN_BYTES = VOICE_FRAME * 2,  /* mono S16, from the microphone */
  FRAME_OUT_BYTES = VOICE_FRAME * 4, /* stereo S16, to the speakers */
  MIC_BACKLOG = 25,  /* frames: more waiting than this (a load) is dropped */
  PREROLL = 3,       /* frames sent from before the gate opened */
  HANGOVER = 25,     /* frames it stays open after the last loud one */
  RING = 64,         /* packets held per speaker */
  LEAD = 3,          /* frames kept queued on the device */
  DEPTH_MIN = 4,     /* packets in hand before a voice starts */
  DEPTH_MAX = 12,
  CATCH_UP = 6,      /* packets over the depth before it skips ahead */
  DEPTH_DECAY_MS = 15000,
  LATE_MS = 300,     /* a pause shorter than this was the network's */
  SPEAKING_MS = 300,
  RAMP = 48,         /* samples (3 ms) to fade in after a gap */
  FADE = 160,        /* samples (10 ms) to fade out into one */
};

/* --- IMA ADPCM ------------------------------------------------------------ */

typedef struct Adpcm {
  int pred, index;
} Adpcm;

static const short steps[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,
    19,    21,    23,    25,    28,    31,    34,    37,    41,    45,
    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,
    337,   371,   408,   449,   494,   544,   598,   658,   724,   796,
    876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,
    5894,  6484,  7132,  7845,  8630,  9493,  10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};

static int clamp(int v, int lo, int hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

/* Applies one 4-bit code; the coder tracks the decoder through it too. */
static int adpcm_step(Adpcm *s, int code) {
  static const signed char moves[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
  int step = steps[s->index], d = step >> 3;

  if (code & 4) {
    d += step;
  }
  if (code & 2) {
    d += step >> 1;
  }
  if (code & 1) {
    d += step >> 2;
  }
  s->pred = clamp(code & 8 ? s->pred - d : s->pred + d, -32768, 32767);
  s->index = clamp(s->index + moves[code & 7], 0, 88);
  return s->pred;
}

static int adpcm_code(Adpcm *s, int sample) {
  int step = steps[s->index], d = sample - s->pred, code = 0;

  if (d < 0) {
    code = 8;
    d = -d;
  }
  if (d >= step) {
    code |= 4;
    d -= step;
  }
  if (d >= step >> 1) {
    code |= 2;
    d -= step >> 1;
  }
  if (d >= step >> 2) {
    code |= 1;
  }
  adpcm_step(s, code);
  return code;
}

/* --- loudness -------------------------------------------------------------- */

enum { LOOKAHEAD = 32 }; /* samples (2 ms): the delay this adds */
#define CEILING 0.95f    /* of full scale */

typedef struct Squeeze {
  float delay[LOOKAHEAD];
  int at;
  float peak, gain; /* gain 0: not started */
} Squeeze;

/* Amplifies PCM by GAIN and compresses it: a peak that would pass THRESHOLD (of
   full scale) passes it by only 1/RATIO of the excess, in decibels, and none
   passes CEILING, whatever the settings. The gain
   goes down within the look-ahead, so it is already there when the peak is
   played, and comes back over about 150 ms. */
static void squeeze(Squeeze *s, short *pcm, int n, float gain, float threshold,
                    float ratio) {
  const float attack = 0.12f, release = 0.99958f;

  if (s->gain == 0) {
    s->gain = 1;
  }
  for (int i = 0; i < n; i++) {
    float in = (float)pcm[i] / 32768 * gain, level = fabsf(in), want = 1, out;

    s->peak = level > s->peak * release ? level : s->peak * release;
    if (s->peak > threshold) {
      want = powf(s->peak / threshold, 1 / ratio - 1);
    }
    if (s->peak * want > CEILING) {
      want = CEILING / s->peak;
    }
    s->gain += (want - s->gain) * (want < s->gain ? attack : 0.01f);
    out = s->delay[s->at] * s->gain;
    s->delay[s->at] = in;
    s->at = (s->at + 1) % LOOKAHEAD;
    pcm[i] = (short)clamp((int)lrintf(out * 32767), -32768, 32767);
  }
}

/* --- state ----------------------------------------------------------------- */

static int enabled;
static float volume;
static const char *mic_name; /* NULL: the default one */
static float mic_gain, mic_threshold, mic_ratio;
static unsigned char keys[VOICE_KEYS];

static SDL_AudioStream *mic;
static int mic_state;
static Adpcm coder;
static Squeeze mic_squeeze;
static uint32_t out_seq;
static float noise_floor; /* the microphone's level when nobody talks */
static int gate;          /* frames the gate stays open for */
static short preroll[PREROLL][VOICE_FRAME];
static int preroll_n;
static unsigned long sent;

typedef struct Speaker {
  SDL_AudioStream *out;
  struct {
    int have;
    unsigned char data[VOICE_BYTES];
  } ring[RING]; /* by sequence number */
  int started;  /* `next` is meaningful */
  uint32_t next, newest;
  int playing;
  int faded; /* the voice has been brought down to silence */
  int dry;   /* it stopped for want of packets, and none has come since */
  int depth;
  uint64_t last_ms, depth_ms, deepened_ms;
  short tail; /* the last sample played, before the gains */
  float gain_l, gain_r;
  Squeeze squeeze;
  unsigned long received, lost, late, skipped, dropouts;
} Speaker;

static Speaker speakers[MP_MAX_PLAYERS];
static SDL_AudioDeviceID device; /* the voices' playback device */
static int device_failed;

static int audio_ready(void) {
  return SDL_WasInit(SDL_INIT_AUDIO) || SDL_InitSubSystem(SDL_INIT_AUDIO);
}

/* --- the microphone -------------------------------------------------------- */

/* The recording device whose name contains multiplayer.voice_mic. */
static SDL_AudioDeviceID find_mic(void) {
  SDL_AudioDeviceID found = SDL_AUDIO_DEVICE_DEFAULT_RECORDING;
  SDL_AudioDeviceID *ids;
  int n = 0;

  if (mic_name == NULL || mic_name[0] == '\0') {
    return found;
  }
  ids = SDL_GetAudioRecordingDevices(&n);
  for (int i = 0; ids != NULL && i < n; i++) {
    const char *name = SDL_GetAudioDeviceName(ids[i]);

    if (name != NULL && SDL_strcasestr(name, mic_name) != NULL) {
      found = ids[i];
      break;
    }
  }
  if (found == SDL_AUDIO_DEVICE_DEFAULT_RECORDING) {
    printf("mp: voice: no microphone named \"%s\", using the default; "
           "there are:\n",
           mic_name);
    for (int i = 0; ids != NULL && i < n; i++) {
      const char *name = SDL_GetAudioDeviceName(ids[i]);

      printf("mp: voice:   %s\n", name != NULL ? name : "?");
    }
  }
  SDL_free(ids);
  return found;
}

static void mic_close(int state) {
  if (mic != NULL) {
    SDL_DestroyAudioStream(mic); /* and its device */
    mic = NULL;
  }
  gate = 0;
  preroll_n = 0;
  mic_state = state;
}

static void mic_open(void) {
  SDL_AudioSpec spec = {SDL_AUDIO_S16, 1, RATE};
  const char *name;

  if (audio_ready()) {
    mic = SDL_OpenAudioDeviceStream(find_mic(), &spec, NULL, NULL);
  }
  if (mic == NULL || !SDL_ResumeAudioStreamDevice(mic)) {
    printf("mp: voice: no microphone: %s\n", SDL_GetError());
    mic_close(VOICE_MIC_UNAVAILABLE);
    return;
  }
  memset(&coder, 0, sizeof(coder));
  memset(&mic_squeeze, 0, sizeof(mic_squeeze));
  noise_floor = 0;
  mic_state = VOICE_MIC_ON;
  name = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(mic));
  printf("mp: voice: microphone on (%s)\n", name != NULL ? name : "default");
}

/* With nobody else in the game there is nobody to talk to: the key does
   nothing, and a microphone left on is closed (see voice_frame). */
static void mic_toggle(void) {
  if (!mp_others()) {
    return;
  }
  if (mic_state == VOICE_MIC_ON) {
    mic_close(VOICE_MIC_OFF);
    printf("mp: voice: microphone off\n");
  } else {
    mic_open();
  }
}

static void send_frame(const short *pcm, int first) {
  unsigned char data[VOICE_BYTES];
  int16_t pred = (int16_t)coder.pred;

  memcpy(data, &out_seq, 4);
  memcpy(data + 4, &pred, 2);
  data[6] = (unsigned char)coder.index;
  data[7] = (unsigned char)first;
  for (int i = 0; i < VOICE_FRAME / 2; i++) {
    int lo = adpcm_code(&coder, pcm[2 * i]);

    data[8 + i] = (unsigned char)(lo | adpcm_code(&coder, pcm[2 * i + 1]) << 4);
  }
  out_seq++;
  sent++;
  mp_voice_out(data, VOICE_BYTES);
}

/* Whether the frame is loud enough to be speech: well over the room's noise,
   which is followed down quickly and up slowly, so talking does not raise it.
   It stays open for a moment, over the pauses between words. */
static int gate_open(const short *pcm) {
  float sum = 0, level, limit;

  for (int i = 0; i < VOICE_FRAME; i++) {
    float v = (float)pcm[i] / 32768;

    sum += v * v;
  }
  level = sqrtf(sum / VOICE_FRAME);
  noise_floor += (level - noise_floor) * (level < noise_floor ? 0.2f : 0.002f);
  if (noise_floor > 0.006f) {
    noise_floor = 0.006f;
  }
  /* A microphone that needs amplifying is quiet for speech too. */
  limit = 0.004f / (mic_gain > 1 ? mic_gain : 1);
  if (limit < noise_floor * 3) {
    limit = noise_floor * 3;
  }
  if (level >= limit) {
    gate = HANGOVER;
  } else if (gate > 0) {
    gate--;
  }
  return gate > 0;
}

static void mic_frame(void) {
  short pcm[VOICE_FRAME];

  if (mic == NULL) {
    return;
  }
  if (SDL_GetAudioStreamDevice(mic) == 0) {
    printf("mp: voice: the microphone is gone\n");
    mic_close(VOICE_MIC_UNAVAILABLE);
    return;
  }
  if (SDL_GetAudioStreamAvailable(mic) > MIC_BACKLOG * FRAME_IN_BYTES) {
    SDL_ClearAudioStream(mic);
  }
  while (SDL_GetAudioStreamAvailable(mic) >= FRAME_IN_BYTES &&
         SDL_GetAudioStreamData(mic, pcm, FRAME_IN_BYTES) == FRAME_IN_BYTES) {
    int was_open = gate > 0, open = gate_open(pcm);

    squeeze(&mic_squeeze, pcm, VOICE_FRAME, mic_gain, mic_threshold,
            mic_ratio);
    if (open) {
      for (int i = 0; i < preroll_n; i++) {
        send_frame(preroll[i], i == 0);
      }
      send_frame(pcm, !was_open && preroll_n == 0);
      preroll_n = 0;
      continue;
    }
    if (preroll_n == PREROLL) {
      memmove(preroll[0], preroll[1], sizeof(preroll[0]) * (PREROLL - 1));
      preroll_n--;
    }
    memcpy(preroll[preroll_n++], pcm, sizeof(pcm));
  }
}

/* --- the other players' voices --------------------------------------------- */

static int open_speaker(Speaker *s) {
  SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, RATE};

  if (s->out != NULL) {
    return 1;
  }
  if (device_failed) {
    return 0;
  }
  if (device == 0 && audio_ready()) {
    device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, NULL);
  }
  if (device == 0) {
    printf("mp: voice: no playback: %s\n", SDL_GetError());
    device_failed = 1;
    return 0;
  }
  s->out = SDL_CreateAudioStream(&spec, NULL);
  if (s->out != NULL && !SDL_BindAudioStream(device, s->out)) {
    SDL_DestroyAudioStream(s->out);
    s->out = NULL;
  }
  if (s->out == NULL) {
    printf("mp: voice: no playback: %s\n", SDL_GetError());
    device_failed = 1;
  }
  return s->out != NULL;
}

static void restart(Speaker *s, uint32_t seq) {
  for (int i = 0; i < RING; i++) {
    s->ring[i].have = 0;
  }
  s->started = 1;
  s->playing = 0;
  s->next = s->newest = seq;
}

/* Holds one packet more, from the next start on: once per stretch of trouble,
   so a single hiccup does not run it up. */
static void deepen(Speaker *s, uint64_t now) {
  if (s->depth < DEPTH_MAX && now - s->deepened_ms >= LATE_MS) {
    s->depth++;
    s->deepened_ms = now;
  }
  s->depth_ms = now;
}

void voice_receive(int slot, const unsigned char *data) {
  Speaker *s;
  uint32_t seq;
  int32_t ahead;
  uint64_t now = SDL_GetTicks();

  if (!enabled || slot < 0 || slot >= MP_MAX_PLAYERS || data[6] > 88) {
    return;
  }
  s = &speakers[slot];
  memcpy(&seq, data, 4);
  ahead = (int32_t)(seq - s->next);
  if (s->depth == 0) {
    s->depth = DEPTH_MIN;
  }
  if (!s->started || ahead >= RING || ahead < -4 * RING) {
    restart(s, seq);
  } else if (ahead < 0) {
    if (s->playing || (int32_t)(s->newest - seq) >= RING) {
      s->late++; /* its moment has passed */
      deepen(s, now);
      return;
    }
    s->next = seq; /* the start of a burst, out of order */
  } else if (s->dry && !data[7] && now - s->last_ms < LATE_MS) {
    /* It ran dry in the middle of a sentence: hold more from now on. */
    s->dropouts++;
    deepen(s, now);
  }
  s->dry = 0;
  if ((int32_t)(seq - s->newest) > 0) {
    s->newest = seq;
  }
  s->ring[seq % RING].have = 1;
  memcpy(s->ring[seq % RING].data, data, VOICE_BYTES);
  s->last_ms = now;
  s->received++;
}

void voice_forget(int slot) {
  if (slot < 0 || slot >= MP_MAX_PLAYERS) {
    return;
  }
  if (speakers[slot].received > 0) {
    const Speaker *s = &speakers[slot];

    printf("mp: voice: player %d: %lu packets, %lu lost, %lu late, "
           "%lu skipped, %lu dropouts\n",
           slot + 1, s->received, s->lost, s->late, s->skipped, s->dropouts);
  }
  if (speakers[slot].out != NULL) {
    SDL_DestroyAudioStream(speakers[slot].out);
  }
  memset(&speakers[slot], 0, sizeof(speakers[slot]));
}

/* Packets in the ring from `next` on. */
static int banked(const Speaker *s) {
  int n = 0;

  for (uint32_t q = s->next; (int32_t)(s->newest - q) >= 0; q++) {
    n += s->ring[q % RING].have;
  }
  return n;
}

/* Queues a frame (changing PCM), its gains moving to where the dragon is now. */
static void play(Speaker *s, int slot, short *pcm) {
  short out[VOICE_FRAME * 2];
  float l = 0, r = 0, dl, dr;

  mp_voice_gains(slot, &l, &r);
  s->tail = pcm[VOICE_FRAME - 1];
  squeeze(&s->squeeze, pcm, VOICE_FRAME, volume, 0.8f, 20);
  dl = (l - s->gain_l) / VOICE_FRAME;
  dr = (r - s->gain_r) / VOICE_FRAME;
  for (int i = 0; i < VOICE_FRAME; i++) {
    s->gain_l += dl;
    s->gain_r += dr;
    out[2 * i] = (short)clamp((int)((float)pcm[i] * s->gain_l), -32768, 32767);
    out[2 * i + 1] =
        (short)clamp((int)((float)pcm[i] * s->gain_r), -32768, 32767);
  }
  SDL_PutAudioStreamData(s->out, out, sizeof(out));
}

/* The packet `next`, which is in the ring. */
static void play_next(Speaker *s, int slot) {
  const unsigned char *data = s->ring[s->next % RING].data;
  short pcm[VOICE_FRAME];
  int16_t pred;
  Adpcm a;

  memcpy(&pred, data + 4, 2);
  a.pred = pred;
  a.index = data[6];
  for (int i = 0; i < VOICE_FRAME; i++) {
    pcm[i] = (short)adpcm_step(&a, i & 1 ? data[8 + i / 2] >> 4
                                         : data[8 + i / 2] & 15);
  }
  if (s->faded) {
    for (int i = 0; i < RAMP; i++) {
      pcm[i] = (short)(pcm[i] * i / RAMP);
    }
    s->faded = 0;
  }
  s->ring[s->next % RING].have = 0;
  s->next++;
  play(s, slot, pcm);
}

static void play_gap(Speaker *s, int slot) {
  short pcm[VOICE_FRAME] = {0};

  for (int i = 0; i < FADE; i++) {
    pcm[i] = (short)(s->tail * (FADE - i) / FADE);
  }
  s->faded = 1;
  play(s, slot, pcm);
}

static void speaker_frame(Speaker *s, int slot, uint64_t now) {
  int have, queued;

  if (!s->started) {
    return;
  }
  if (s->depth > DEPTH_MIN && now - s->depth_ms > DEPTH_DECAY_MS) {
    s->depth--;
    s->depth_ms = now;
  }
  have = banked(s);
  if (!s->playing) {
    /* A burst shorter than the depth starts once no more is coming. */
    if (have == 0 || (have < s->depth &&
                      now - s->last_ms < (uint64_t)(s->depth * FRAME_MS)) ||
        !open_speaker(s)) {
      return;
    }
    while (!s->ring[s->next % RING].have) {
      s->next++;
    }
    s->playing = 1;
    s->faded = 1; /* ramp in */
    s->gain_l = s->gain_r = 0;
    mp_voice_gains(slot, &s->gain_l, &s->gain_r);
    memset(&s->squeeze, 0, sizeof(s->squeeze));
  }
  /* More than the depth in hand (a stall that ended, or a microphone whose
     clock is ahead of these speakers'): skip to it, or the delay stays. */
  if (have > s->depth + CATCH_UP) {
    while (have > s->depth) {
      have -= s->ring[s->next % RING].have;
      s->ring[s->next % RING].have = 0;
      s->next++;
      s->skipped++;
    }
    s->faded = 1;
  }
  while ((queued = SDL_GetAudioStreamQueued(s->out)) < LEAD * FRAME_OUT_BYTES) {
    if (s->ring[s->next % RING].have && (int32_t)(s->newest - s->next) >= 0) {
      play_next(s, slot);
    } else if (queued >= FRAME_OUT_BYTES) {
      break; /* it may still come */
    } else if ((int32_t)(s->newest - s->next) > 0) {
      s->next++;
      s->lost++;
      play_gap(s, slot);
    } else if (!s->faded) {
      play_gap(s, slot); /* the end of what there is */
    } else {
      SDL_FlushAudioStream(s->out);
      s->playing = 0;
      s->dry = 1;
      break;
    }
  }
}

/* --- the rest of the host -------------------------------------------------- */

void voice_init(int on, double vol, const char *mic_wanted,
                double gain_wanted, double threshold_db, double ratio,
                const unsigned char k[VOICE_KEYS]) {
  enabled = on && mp_active();
  volume = (float)vol;
  mic_name = mic_wanted;
  mic_gain = (float)gain_wanted;
  mic_threshold = (float)pow(10, threshold_db / 20);
  mic_ratio = (float)ratio;
  memcpy(keys, k, sizeof(keys));
}

void voice_key(int scancode) {
  for (int i = 0; enabled && i < VOICE_KEYS && keys[i] != 0; i++) {
    if (keys[i] == scancode) {
      mic_toggle();
      return;
    }
  }
}

int voice_key_code(void) { return enabled && mp_others() ? keys[0] : 0; }

int voice_mic(void) { return mic_state; }

int voice_speaking(int slot) {
  float l, r;

  if (slot < 0) {
    return gate > 0;
  }
  return slot < MP_MAX_PLAYERS && speakers[slot].received > 0 &&
         SDL_GetTicks() - speakers[slot].last_ms < SPEAKING_MS &&
         mp_voice_gains(slot, &l, &r);
}

/* SPYROMP_TEST_VOICE=ON[:OFF]: the VSyncs to press the key at. With
   SDL_AUDIO_DRIVER=disk, SDL reads the microphone from the file
   SDL_AUDIO_DISK_INPUT_FILE and writes the speakers to
   SDL_AUDIO_DISK_OUTPUT_FILE. While it is set (0 presses nothing), what each
   speaker sounds like here is logged every 30 VSyncs. */
static void test_keys(void) {
  static int read, log, at[2];

  if (!read) {
    const char *v = getenv("SPYROMP_TEST_VOICE");

    read = 1;
    if (v != NULL) {
      sscanf(v, "%d:%d", &at[0], &at[1]);
      log = 1;
    }
  }
  if (log && native_frames_run() % 30 == 0) {
    static MpTag tags[MP_MAX_PLAYERS];
    int n = mp_tags(tags, MP_MAX_PLAYERS);

    for (int i = 0; i < MP_MAX_PLAYERS; i++) {
      float l, r;
      int x = -1;

      if (speakers[i].received == 0) {
        continue;
      }
      for (int k = 0; k < n; k++) {
        x = tags[k].slot == i ? tags[k].x : x;
      }
      mp_voice_gains(i, &l, &r);
      printf("mp: test: frame %d t %llu voice %d: L %.2f R %.2f, %lu packets, "
             "depth %d, tag x %d\n",
             native_frames_run(), (unsigned long long)SDL_GetTicks(), i + 1, l,
             r, speakers[i].received, speakers[i].depth, x);
    }
  }
  for (int i = 0; i < 2; i++) {
    if (at[i] > 0 && native_frames_run() >= at[i]) {
      at[i] = 0;
      mic_toggle();
    }
  }
}

void voice_frame(void) {
  uint64_t now = SDL_GetTicks();

  if (!enabled) {
    return;
  }
  test_keys();
  if (mic_state != VOICE_MIC_OFF && !mp_others()) {
    if (mic_state == VOICE_MIC_ON) {
      printf("mp: voice: microphone off, nobody else is in the game\n");
    }
    mic_close(VOICE_MIC_OFF);
  }
  mic_frame();
  for (int i = 0; i < MP_MAX_PLAYERS; i++) {
    speaker_frame(&speakers[i], i, now);
  }
}

void voice_close(void) {
  if (!enabled) {
    return;
  }
  if (sent > 0) {
    printf("mp: voice: %lu packets sent\n", sent);
  }
  mic_close(VOICE_MIC_OFF);
  for (int i = 0; i < MP_MAX_PLAYERS; i++) {
    voice_forget(i);
  }
  if (device != 0) {
    SDL_CloseAudioDevice(device);
    device = 0;
  }
  enabled = 0;
}
