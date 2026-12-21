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

#include "actor_modes.h"
#include "actor_type.h"
#include "funcs.h"
#include "gamestate.h"
#include "globals.h"
#include "model.h"
#include "spyro_block.h"

#define MP_SPYRO_WORDS (0x2A4 / 4)
#define MP_GHOST_DELAY 120 /* frames: ~2 s at 60 Hz */
/* g_anSpyroFlameAnchorPos .. g_anSpyroFlameSlotPrevPos: the flame breath's
   state, sent after the block (src/native/host/mp_net.h MP_FLAME_BYTES). */
#define MP_FLAME_ADDR 0x800786c8
#define MP_FLAME_WORDS (0x138 / 4)
#define MP_FLAME_ACTIVE 0x98 /* g_bSpyroFlameActive, bytes into it */
#define MP_MAX 16

__attribute__((import_module("host"), import_name("mp_ghost_enabled")))
int host_mp_ghost_enabled(void);
__attribute__((import_module("host"), import_name("mp_max_players")))
int host_mp_max_players(void);
__attribute__((import_module("host"), import_name("mp_remote_block")))
int host_mp_remote_block(int slot, void *dst);

__attribute__((import_module("host"), import_name("mp_tag")))
void host_mp_tag(int slot, int x, int y, int depth);

/* This frame's remote players, fetched once before the actors are drawn
   (their Sparx goes in the actor list) and drawn after the local dragon. */
static int s_state[MP_MAX][MP_SPYRO_WORDS + MP_FLAME_WORDS];
static int s_valid[MP_MAX];
static int s_count;
/* A Sparx for each, drawn by the game from a record of our own: never in the
   actor pool, so nothing updates it, nothing collides with it. */
static Actor s_sparx[MP_MAX];
static Actor s_sparx_template;
static int s_have_template;
static unsigned int s_tick;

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
static int s_saved[MP_SPYRO_WORDS + MP_FLAME_WORDS];

static void MpCopyWords(int *dst, const int *src, int n) {
  int i;

  for (i = 0; i < n; i++) {
    dst[i] = src[i];
  }
}

/* Draws one remote dragon from its state block (MP_SPYRO_WORDS words) and,
   when FLAME is not null, its flame breath (MP_FLAME_WORDS words). */
static void DrawRemoteSpyro(const int *block, const int *flame) {
  int *local = (int *)g_anSpyroWorldPos;
  int *lflame = (int *)MP_FLAME_ADDR;

  MpCopyWords(s_saved, local, MP_SPYRO_WORDS);
  MpCopyWords(local, block, MP_SPYRO_WORDS);
  if (flame != 0) {
    MpCopyWords(s_saved + MP_SPYRO_WORDS, lflame, MP_FLAME_WORDS);
    MpCopyWords(lflame, flame, MP_FLAME_WORDS);
  }
  RasterizeSpyroModel();
  /* No drop shadow: DrawSpyroDropShadow draws from this game's own ground
     probe, so it would put the shadow under the local dragon. */
  if (flame != 0) {
    if (((const unsigned char *)flame)[MP_FLAME_ACTIVE] != 0) {
      DrawSpyroFlameTrails();
    }
    MpCopyWords(lflame, s_saved + MP_SPYRO_WORDS, MP_FLAME_WORDS);
  }
  MpCopyWords(local, s_saved, MP_SPYRO_WORDS);
}

/* Remote player SLOT's Sparx, coloured by its health, beside its dragon's
   head with a little bob: its real position is not sent. 0 when it has none. */
static Actor *PoseRemoteSparx(int slot, const int *block) {
  static const unsigned char anims[4] = {0, SPARX_ANIM_GREEN, SPARX_ANIM_BLUE,
                                         SPARX_ANIM_GOLD};
  Actor *a = &s_sparx[slot];
  int health = block[SPY_SPARX_HEALTH];
  int yaw = ((const unsigned char *)block)[SPYB_EULER + 2]; /* 8-bit angle */
  /* 8-bit angles: behind and to one side of the dragon, swaying a little. */
  int sway = g_anSineLut[(s_tick * 2) & 0xff] >> 9;
  int ang = (yaw + 0x50 + sway) & 0xff;
  int bob = g_anSineLut[(s_tick * 5 + slot * 40) & 0xff] >> 6;
  Model *m;
  AnimationHeader *h;
  int frames;

  if (health < SPARX_GREEN || health > SPARX_GOLD || !s_have_template) {
    return 0;
  }
  m = ((Model **)&g_apActorMeshTable)[ACTOR_TYPE_SPARX];
  if (m == 0 || anims[health] >= m->m_NumAnimations) {
    return 0;
  }
  h = m->m_Animations[anims[health]];
  frames = h != 0 && h->m_NumFrames > 0 ? h->m_NumFrames : 1;
  *a = s_sparx_template;
  a->state = 0;
  a->gridNext = 0;
  a->collision = 0;
  a->gridCell = -1;
  a->groundCode = 0;
  a->posX = block[0] + (g_anCosineLut[ang] * 0x140 >> 12);
  a->posY = block[1] + (g_anSineLut[ang] * 0x140 >> 12);
  a->posZ = block[2] + 0x1C0 + bob;
  a->rotX = 0;
  a->rotY = 0;
  a->rotZ = (unsigned char)yaw;
  a->anim = a->nextAnim = anims[health];
  a->frame = (unsigned char)((s_tick / 2) % frames);
  a->nextFrame = (unsigned char)((a->frame + 1) % frames);
  a->frameProgress = 0;
  a->animFlags = 0;
  a->mode = 0;
  RefreshActorDerivedState(a, ACTOR_REFRESH_MATRIX);
  return a;
}

/* Called from ComposeFrameScene before BuildActorDrawList: fetches the remote
   players and adds their Sparx to this frame's main draw list. */
void MpAddRemoteActors(void) {
  void **list = (void **)&g_apMainDrawEntityList;
  int i, n, end;

  s_count = 0;
  if (g_nGamestate != GS_GAMEPLAY) {
    return;
  }
  s_tick++;
  /* The local Sparx gives the draw fields (mesh flags, bias, cull radius)
     a game-spawned one has; kept for when this player has none. */
  if (g_pSparxActor != 0 && g_pSparxActor->type == ACTOR_TYPE_SPARX) {
    s_sparx_template = *g_pSparxActor;
    s_have_template = 1;
  }
  n = host_mp_max_players();
  if (n > MP_MAX) {
    n = MP_MAX;
  }
  /* The list holds 0x100 pointers before the active-actor list. */
  for (end = 0; end < 0xF0 && list[end] != 0; end++) {
  }
  for (i = 0; i < n; i++) {
    Actor *sparx;

    s_valid[i] = host_mp_remote_block(i, s_state[i]);
    if (!s_valid[i]) {
      continue;
    }
    s_count++;
    sparx = PoseRemoteSparx(i, s_state[i]);
    if (sparx != 0 && end < 0xFE) {
      list[end++] = sparx;
      list[end] = 0;
    }
  }
}

/* Called from ComposeFrameScene after the local dragon is drawn. */
void MpDrawRemotePlayers(void) {
  int oldest, i;

  if (s_ghost < 0) {
    s_ghost = host_mp_ghost_enabled();
  }
  if (g_nGamestate != GS_GAMEPLAY) {
    s_filled = 0;
    return;
  }
  for (i = 0; i < MP_MAX && s_count > 0; i++) {
    if (s_valid[i]) {
      DrawRemoteSpyro(s_state[i], s_state[i] + MP_SPYRO_WORDS);
      TagRemoteSpyro(i, s_state[i]);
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
    DrawRemoteSpyro(shifted, 0);
    return;
  }
  DrawRemoteSpyro(s_history[oldest], 0);
}
