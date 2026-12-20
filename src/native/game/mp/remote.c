/* src/native/game/mp/remote.c — multiplayer: drawing other players' dragons.
 *
 * The game has exactly one dragon: a 0x2A4-byte state block at 0x80078a58
 * (g_anSpyroWorldPos), read by the hand-written renderers at that fixed
 * address. A remote player is drawn by "state swap": its block is copied
 * over the local one, the game's own RasterizeSpyroModel / DrawSpyroDropShadow
 * run, and the local block is put back, all inside ComposeFrameScene.
 *
 * The states come from the network (src/native/host/mp_net.c): every remote
 * player in gameplay in this level. A test mode needs no network
 * (SPYROMP_GHOST on the host):
 *   1  a "ghost" replaying the local block from MP_GHOST_DELAY frames ago;
 *   2  this frame's block shifted sideways (a quick visual check).
 */

#include "funcs.h"
#include "globals.h"

#define MP_SPYRO_WORDS (0x2A4 / 4)
#define MP_GHOST_DELAY 120 /* frames: ~2 s at 60 Hz */

__attribute__((import_module("host"), import_name("mp_ghost_enabled")))
int host_mp_ghost_enabled(void);
__attribute__((import_module("host"), import_name("mp_max_players")))
int host_mp_max_players(void);
__attribute__((import_module("host"), import_name("mp_remote_block")))
int host_mp_remote_block(int slot, void *dst);

__attribute__((import_module("host"), import_name("mp_tag")))
void host_mp_tag(int slot, int x, int y, int depth);

static int s_remote[MP_SPYRO_WORDS];

/* Where remote player SLOT's name goes: the point above its dragon's head,
   projected with this frame's camera (framebuffer pixels, GTE depth). */
static void TagRemoteSpyro(int slot, const int *block) {
  int above[3], screen[3];

  above[0] = block[0];
  above[1] = block[1];
  above[2] = block[2] + 0x2C0;
  ProjectWorldPointGTE(screen, above, 1);
  host_mp_tag(slot, screen[0], screen[1], screen[2]);
}

static int s_ghost = -1; /* SPYROMP_GHOST mode; -1 = not asked yet */
static int s_history[MP_GHOST_DELAY][MP_SPYRO_WORDS];
static int s_head;
static int s_filled;
static int s_saved[MP_SPYRO_WORDS];

static void MpCopyWords(int *dst, const int *src, int n) {
  int i;

  for (i = 0; i < n; i++) {
    dst[i] = src[i];
  }
}

/* Draws one remote dragon from its state block (MP_SPYRO_WORDS words). */
static void DrawRemoteSpyro(const int *block) {
  int *local = (int *)g_anSpyroWorldPos;

  MpCopyWords(s_saved, local, MP_SPYRO_WORDS);
  MpCopyWords(local, block, MP_SPYRO_WORDS);
  RasterizeSpyroModel();
  DrawSpyroDropShadow();
  MpCopyWords(local, s_saved, MP_SPYRO_WORDS);
}

/* Called from ComposeFrameScene after the local dragon is drawn. */
void MpDrawRemotePlayers(void) {
  int oldest;

  if (s_ghost < 0) {
    s_ghost = host_mp_ghost_enabled();
  }
  if (g_nGamestate != GS_GAMEPLAY) {
    s_filled = 0;
    return;
  }
  {
    int i, n = host_mp_max_players();

    for (i = 0; i < n; i++) {
      if (host_mp_remote_block(i, s_remote)) {
        DrawRemoteSpyro(s_remote);
        TagRemoteSpyro(i, s_remote);
      }
    }
  }
  if (!s_ghost) {
    return;
  }
  /* Record this frame's local block, then draw the one MP_GHOST_DELAY
     frames old once the history is full. */
  MpCopyWords(s_history[s_head], (const int *)g_anSpyroWorldPos, MP_SPYRO_WORDS);
  s_head = (s_head + 1) % MP_GHOST_DELAY;
  if (s_filled < MP_GHOST_DELAY) {
    s_filled++;
    return;
  }
  oldest = s_head; /* the slot written MP_GHOST_DELAY frames ago */
  if (s_ghost == 2) {
    /* Test mode: this frame's dragon, 0x600 units to the side. */
    static int shifted[MP_SPYRO_WORDS];
    MpCopyWords(shifted, (const int *)g_anSpyroWorldPos, MP_SPYRO_WORDS);
    shifted[0] += 0x600;
    DrawRemoteSpyro(shifted);
    return;
  }
  DrawRemoteSpyro(s_history[oldest]);
}
